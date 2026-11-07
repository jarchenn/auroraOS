#!/usr/bin/env python3
"""0.9g TLS acceptance tests.

Generates a throwaway CA and four server certificates with openssl, runs a
local HTTPS server for each (valid, expired, self-signed, wrong-hostname)
and a plain HTTP server that hands the guest the test CA bundle. The guest
fetches the CA, then runs its HTTPS client against each server and must:
  - accept the valid certificate (chain + hostname OK),
  - reject the expired, self-signed and wrong-hostname certificates.
Finally it tries a public HTTPS fetch (if the network allows it) and reports
the actual result.

Servers listen on 127.0.0.1; the guest reaches the host as 10.0.2.2 through
slirp, so the certificates carry an IP SAN of 10.0.2.2 and the guest uses
https://10.0.2.2:PORT/ (its resolver accepts IP literals).
"""
import http.server
import json
import re
import ssl
import subprocess
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import aurora_env as env  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402

IMG = env.BUILD / "test" / "aurora.img"
OUT = env.BUILD / "test-results"
HOST_IP = "10.0.2.2"
TEST_NAME = "aurora-tls.test"


def _find_openssl():
    import shutil
    for c in ("openssl", r"C:\Program Files\Git\usr\bin\openssl.exe",
              r"C:\Program Files\Git\ucrt64\bin\openssl.exe", r"C:\Program Files\Git\mingw64\bin\openssl.exe"):
        p = shutil.which(c) or (c if Path(c).exists() else None)
        if p:
            return p
    return "openssl"


OPENSSL = _find_openssl()


def openssl(args, **kw):
    r = subprocess.run([OPENSSL] + args, capture_output=True, text=True, **kw)
    if r.returncode != 0:
        raise RuntimeError(f"openssl {' '.join(args)} failed:\n{r.stdout}{r.stderr}")
    return r


def gen_certs(d: Path):
    """Creates the CA and four leaf certs under d. Returns the CA pem path."""
    d.mkdir(parents=True, exist_ok=True)
    ca_key, ca_crt = d / "ca.key", d / "ca.pem"
    openssl(["req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", str(ca_key), "-out", str(ca_crt),
             "-days", "3650", "-subj", "/CN=Aurora Test CA", "-sha256",
             "-addext", "basicConstraints=critical,CA:TRUE",
             "-addext", "keyUsage=critical,keyCertSign,cRLSign"])

    # BearSSL matches the server name against DNS SANs only, so the test
    # certificates carry a DNS name and the guest dials 10.0.2.2 with
    # `https --connect` while checking that name.
    def leaf(name, san_dns, days, start_offset_days=0, self_signed=False):
        key, crt, csr = d / f"{name}.key", d / f"{name}.pem", d / f"{name}.csr"
        ext = d / f"{name}.ext"
        ext.write_text(f"subjectAltName=DNS:{san_dns}\nbasicConstraints=CA:FALSE\n")
        openssl(["req", "-newkey", "rsa:2048", "-nodes", "-keyout", str(key), "-out", str(csr),
                 "-subj", f"/CN={name}", "-sha256"])
        sign = ["x509", "-req", "-in", str(csr), "-out", str(crt), "-days", str(days),
                "-extfile", str(ext), "-sha256"]
        if self_signed:
            sign += ["-signkey", str(key)]
        else:
            sign += ["-CA", str(ca_crt), "-CAkey", str(ca_key), "-CAcreateserial"]
        if start_offset_days:
            # Backdate so the cert is already expired.
            sign += ["-not_before", _asn1(start_offset_days), "-not_after", _asn1(start_offset_days + days)]
        openssl(sign)
        return key, crt

    certs = {
        "valid": leaf("valid", TEST_NAME, 825),
        "expired": leaf("expired", TEST_NAME, 10, start_offset_days=-400),
        "selfsigned": leaf("selfsigned", TEST_NAME, 825, self_signed=True),
        "wronghost": leaf("wronghost", "other-host.test", 825),
    }
    return ca_crt, certs


def _asn1(days_from_now):
    t = time.gmtime(time.time() + days_from_now * 86400)
    return time.strftime("%Y%m%d%H%M%SZ", t)


def serve_https(key, crt, chain=None):
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    ctx.maximum_version = ssl.TLSVersion.TLSv1_2  # BearSSL 0.6 is TLS 1.2
    ctx.load_cert_chain(str(chain or crt), str(key))

    class H(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            body = b"aurora-tls-ok\n"
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *a):
            pass

    httpd = http.server.HTTPServer(("127.0.0.1", 0), H)
    httpd.socket = ctx.wrap_socket(httpd.socket, server_side=True)
    threading.Thread(target=httpd.serve_forever, daemon=True).start()
    return httpd.server_address[1], httpd


def serve_ca_http(ca_pem: Path):
    data = ca_pem.read_bytes()

    class H(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            self.send_response(200)
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, *a):
            pass

    httpd = http.server.HTTPServer(("127.0.0.1", 0), H)
    threading.Thread(target=httpd.serve_forever, daemon=True).start()
    return httpd.server_address[1], httpd


def run(g, cmd, expect, timeout=40):
    since = g.mark()
    g.type_text(cmd + "\n")
    g.wait_for(r"@@TERM aurora:\S*\$ " + re.escape(cmd) + r"\s*$", timeout=timeout, since=since)
    m = g.wait_for(expect, timeout=timeout, since=since)
    started = re.search(r"@@PROC_START pid=(\d+) ", g.serial()[since:])
    if started:
        g.wait_for(rf"@@PROC_EXIT pid={started.group(1)} ", timeout=timeout, since=since)
    return m


def main():
    if not IMG.exists():
        sys.exit("error: build/test/aurora.img missing")
    OUT.mkdir(parents=True, exist_ok=True)
    tmp = OUT / "tls"
    try:
        ca_pem, certs = gen_certs(tmp)
    except (RuntimeError, FileNotFoundError) as e:
        print(f"SKIP tls: openssl unavailable or failed ({str(e).splitlines()[0]})")
        (OUT / "tls.json").write_text(json.dumps([{"test": "tls", "result": "skip"}]))
        return 0
    ca_port, ca_httpd = serve_ca_http(ca_pem)
    # Full chains (leaf + CA) so a server presents its issuer too.
    for name in ("valid", "expired", "wronghost"):
        k, c = certs[name]
        full = c.parent / f"{name}.fullchain.pem"
        full.write_bytes(c.read_bytes() + ca_pem.read_bytes())
        certs[name] = (k, full)
    servers = {}
    httpds = [ca_httpd]
    for name, (k, c) in certs.items():
        port, httpd = serve_https(k, c)
        servers[name] = port
        httpds.append(httpd)

    results = []

    def record(name, ok, detail):
        results.append({"test": name, "result": "pass" if ok else "fail", "detail": detail})
        print(f"{'PASS' if ok else 'FAIL'}  {name}: {detail}")

    g = Guest(IMG, name="tls", network=True, no_reboot=False, keep_dir=OUT / "tls")
    try:
        g.start()
        g.wait_for(r"AURORA_DESKTOP_READY", timeout=180)
        # Dismiss Welcome only once it is focused (see network_test.py).
        g.wait_for(r"@@FOCUS id=\d+ app=Welcome", timeout=60)
        g.key("ret")
        g.wait_for(r"@@WIN_CLOSE id=\d+", timeout=15)
        time.sleep(0.3)
        s = g.mark()
        g.key("ctrl", "1")
        g.wait_for(r"@@WIN_OPEN id=\d+ app=Terminal", timeout=20, since=s)
        time.sleep(0.5)
        g.wait_for(r"@@NET_UP ip=10\.0\.2\.15", timeout=40, since=0)

        # Fetch the test CA bundle over plain HTTP into /home.
        run(g, f"fetch http://{HOST_IP}:{ca_port}/ca.pem /home/testca.pem",
            r"@@TERM .*(200|saved|bytes)", timeout=40)

        def one(name, port, want):
            """want: "ok" or the expected rejection reason."""
            cmd = f"https https://{TEST_NAME}:{port}/ --cafile /home/testca.pem --connect {HOST_IP}"
            # The command line is longer than the terminal is wide, so the
            # echo wraps: wait for the result marker instead of the echo.
            since = g.mark()
            g.type_text(cmd + "\n")
            m = g.wait_for(r"@@HTTPS result=\S+[^\n]*", timeout=60, since=since)
            g.wait_for(r"@@PROC_EXIT pid=\d+ name=https ", timeout=20, since=since)
            line = m.group(0)
            got = "ok" if "result=ok" in line else (re.search(r"reason=(\S+)", line) or [None, "?"])[1]
            record(f"tls-{name}", got == want, f"{'accepted' if got == 'ok' else 'rejected: ' + got} "
                   f"(expected {want}; {line.replace('@@HTTPS ', '')})")

        # Each local server differs from the valid one in exactly one property,
        # and must be rejected for exactly that reason.
        one("valid", servers["valid"], "ok")
        one("expired", servers["expired"], "expired")
        one("selfsigned", servers["selfsigned"], "not-trusted")
        one("wronghost", servers["wronghost"], "bad-server-name")

        # Public HTTPS fetch, if the network allows it. Report the actual result.
        since = g.mark()
        g.type_text("fetch https://example.com/ /home/pub.html\n")
        try:
            m = g.wait_for(r"@@HTTPS result=(\S+)[^\n]*", timeout=50, since=since)
            detail = m.group(0).replace("@@HTTPS ", "")
            ok = "result=ok" in m.group(0)
            results.append({"test": "tls-public-fetch", "result": "pass" if ok else "info", "detail": detail})
            print(f"{'PASS' if ok else 'INFO'}  tls-public-fetch: {detail}")
        except GuestError as e:
            results.append({"test": "tls-public-fetch", "result": "info", "detail": f"no public network: {str(e).splitlines()[0]}"})
            print(f"INFO  tls-public-fetch: public HTTPS not reachable ({str(e).splitlines()[0]})")
        # A real, trusted chain presented for the wrong name must also fail:
        # dial example.com's address but check the name www.wrong-name.test.
        try:
            import socket
            pub_ip = socket.gethostbyname("example.com")
            since = g.mark()
            g.type_text(f"https https://wrong-name.test/ --connect {pub_ip}\n")
            m = g.wait_for(r"@@HTTPS result=\S+[^\n]*", timeout=50, since=since)
            # Informational: a CDN may refuse an unknown SNI with an alert
            # before any certificate is sent, so this cannot prove the
            # client-side name check (tls-wronghost does); it must not succeed.
            rejected = "result=ok" not in m.group(0)
            results.append({"test": "tls-public-wrong-name", "result": "info" if rejected else "fail",
                            "detail": m.group(0).replace("@@HTTPS ", "")})
            print(f"{'INFO' if rejected else 'FAIL'}  tls-public-wrong-name: {m.group(0).replace('@@HTTPS ', '')}")
        except (OSError, GuestError) as e:
            results.append({"test": "tls-public-wrong-name", "result": "info", "detail": str(e).splitlines()[0]})
            print(f"INFO  tls-public-wrong-name: not reachable ({str(e).splitlines()[0]})")
    finally:
        g.stop()
        for h in httpds:
            h.shutdown()
    (OUT / "tls.json").write_text(json.dumps(results, indent=2))
    failed = [r for r in results if r["result"] == "fail"]
    print(f"tls: {sum(1 for r in results if r['result'] == 'pass')}/{len([r for r in results if r['result'] in ('pass','fail')])} validated cases passed")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
