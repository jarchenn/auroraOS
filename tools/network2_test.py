#!/usr/bin/env python3
"""1.5 acceptance tests: networking expansion (QEMU; see docs/testing.md).

    python tools/network2_test.py [--only NAME...] [--runs 5]

Every scenario boots a fresh guest (the test build, or the release build for
the throughput runs) from an image made by tools/hwimage.py with an
`autorun` shell script; the guest's output reaches the serial log, where
the checks read it. Host-side servers are bound to the loopback addresses
(127.0.0.1 / ::1), which QEMU's user networking (slirp) presents to the
guest as 10.0.2.2 / fec0::2. Nothing on the host's network is touched.

  ipv6-http-fetch    IPv6-only network (slirp ipv6=on,ipv4=off): SLAAC from
                     the router advertisement, ICMPv6 echo, an AAAA lookup
                     against a host DNS server, HTTP fetches (by name and
                     by [literal]) from a host server bound to ::, bodies
                     compared by CRC; DHCP must not have produced an address
  listen-accept      a guest TCP server (tcpserv, dual-stack socket) reached
                     from the host through hostfwd: three connections, data
                     echoed byte-identically, the guest's own byte counts
  packet-filter      pf.conf rules loaded with pfctl: inbound port blocked /
                     passed, outbound connect blocked (EPERM) / passed, and
                     the stateful default-block set (outbound connections
                     work through the state table, inbound ones do not)
  frag-reassembly    real fragments: UDP datagrams of 2000-30000 bytes from
                     the host, fragmented by slirp, reassembled by the guest
                     (CRC checked both ways); crafted fragments: a fake
                     link (QEMU -netdev dgram) injects IPv4 and IPv6
                     fragments: in order, reversed, duplicated, overlapping
                     (different and equal bytes), oversized, misaligned,
                     conflicting ends, completion of a poisoned datagram,
                     atomic IPv6 fragments; exactly the valid datagrams
                     must arrive, and the counters must show each drop
  tcp-sack-wscale    a scripted TCP peer on the fake link: window scaling and
                     SACK negotiated, SACK blocks for a hole the peer leaves,
                     a withheld ACK answered by SACK duplicate ACKs makes
                     the guest retransmit before any timeout, never more
                     than the scaled window outstanding, stream identical
  ssh-session        Dropbear's dbclient (ported) logs in to a host SSH
                     server (paramiko in a pinned venv, loopback only) and
                     runs commands; their output is checked
  tcp-throughput     4 MiB each way, measured exactly like
                     tools/perf_test.py (the 1.0g baseline): release build,
                     -smp 1, `bench tcp` / `bench tcprecv`, TSC-timed;
                     N fresh boots on virtio-net and on e1000e; median and
                     spread against the baseline in STATUS.md
  fuzz-replay        tools/net_fuzz.py ci: the 1.5 parser fuzz targets
                     replay their seeds and regression corpus

Results: build/test-results/network2.json.
"""
import argparse
import hashlib
import http.server
import json
import os
import random
import re
import socket
import socketserver
import statistics
import struct
import subprocess
import sys
import threading
import time
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.stdout.reconfigure(errors="replace")
import aurora_env as env  # noqa: E402
import hwimage  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402

OUT = env.RESULTS  # AURORA_TEST_RESULTS (side-by-side runs)
WORK = env.RESULTS / "network2-work"
results = []

# 1.0g baseline (STATUS.md, tools/perf_test.py, 5 runs, -smp 1, virtio-net)
BASELINE_SEND_KIB_S = 554
BASELINE_RECV_KIB_S = 504


class Failure(Exception):
    pass


def check(cond, msg):
    if not cond:
        raise Failure(msg)


# ---- guests --------------------------------------------------------------------------

def boot(name, script, network=True, extra=None, variant="test", nic=None, memory="256M"):
    img = hwimage.build(WORK / f"{name}.img", variant=variant, autorun_script=script)
    old = os.environ.get("AURORA_TEST_NIC")
    if nic:
        os.environ["AURORA_TEST_NIC"] = nic
    try:
        g = Guest(img, name=f"net2-{name}", keep_dir=OUT / f"net2-{name}", network=network, extra=extra,
                  memory=memory)
        g.start()
    finally:
        if nic:
            if old is None:
                os.environ.pop("AURORA_TEST_NIC", None)
            else:
                os.environ["AURORA_TEST_NIC"] = old
    return g


def serial_lines(g, prefix):
    return [l for l in g.serial().splitlines() if l.startswith(prefix)]


def free_port(family=socket.AF_INET, kind=socket.SOCK_STREAM):
    s = socket.socket(family, kind)
    s.bind(("::1" if family == socket.AF_INET6 else "127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


# ---- host-side servers -------------------------------------------------------------

BODY = bytes((i * 131 + (i >> 9)) & 0xFF for i in range(50000))


class Http6Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    address_family = socket.AF_INET6
    daemon_threads = True


class Http6(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    clients = []

    def log_message(self, *a):
        pass

    def do_GET(self):
        Http6.clients.append((self.client_address[0], self.path, self.headers.get("Host")))
        body = BODY if self.path == "/data.bin" else b"hello over IPv6\n"
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)


class Dns6:
    """A tiny DNS server on [::1]: AAAA for NAME -> ADDR, nothing else."""

    def __init__(self, name, addr6):
        self.name, self.addr = name.lower(), socket.inet_pton(socket.AF_INET6, addr6)
        self.sock = socket.socket(socket.AF_INET6, socket.SOCK_DGRAM)
        self.sock.bind(("::1", 0))
        self.port = self.sock.getsockname()[1]
        self.queries = []
        threading.Thread(target=self._run, daemon=True).start()

    def _run(self):
        while True:
            try:
                q, peer = self.sock.recvfrom(1500)
            except OSError:
                return
            if len(q) < 12:
                continue
            off, labels = 12, []
            while off < len(q) and q[off]:
                labels.append(q[off + 1:off + 1 + q[off]].decode(errors="replace"))
                off += 1 + q[off]
            qtype = struct.unpack(">H", q[off + 1:off + 3])[0]
            qname = ".".join(labels).lower()
            self.queries.append((qname, qtype))
            question = q[12:off + 5]
            found = qname == self.name and qtype == 28
            hdr = q[:2] + struct.pack(">HHHHH", 0x8180 if qname == self.name else 0x8183, 1, 1 if found else 0, 0, 0)
            ans = b""
            if found:
                ans = b"\xc0\x0c" + struct.pack(">HHIH", 28, 1, 60, 16) + self.addr
            self.sock.sendto(hdr + question + ans, peer)

    def close(self):
        self.sock.close()


class Gate:
    """Host side of user/bin/netgate: a guest step connects and names
    itself; the test answers when the host side of the step is done."""

    def __init__(self):
        self.srv = socket.create_server(("127.0.0.1", 0))
        self.port = self.srv.getsockname()[1]
        self.conns = {}
        self.cv = threading.Condition()
        threading.Thread(target=self._run, daemon=True).start()

    def _run(self):
        while True:
            try:
                c, _ = self.srv.accept()
            except OSError:
                return
            c.settimeout(30)
            data = b""
            try:
                while b"\n" not in data:
                    d = c.recv(256)
                    if not d:
                        break
                    data += d
            except OSError:
                c.close()
                continue
            with self.cv:
                self.conns[data.decode(errors="replace").strip()] = c
                self.cv.notify_all()

    def wait(self, g, name, timeout=180):
        deadline = time.time() + timeout
        with self.cv:
            while name not in self.conns:
                if not g.alive():
                    raise Failure(f"guest exited before gate {name}\n" + g.serial()[-2500:])
                if "AURORA_PANIC" in g.serial():
                    raise Failure("guest panicked:\n" + g.serial()[-3000:])
                left = deadline - time.time()
                if left <= 0:
                    raise Failure(f"guest never reached gate {name}\n" + g.serial()[-2500:])
                self.cv.wait(min(left, 0.5))

    def release(self, name, text="go"):
        c = self.conns.pop(name)
        try:
            c.sendall(text.encode() + b"\n")
        finally:
            c.close()

    def close(self):
        self.srv.close()


def echo_roundtrip(port, payload, timeout=20.0):
    """Sends payload to a guest echo server through hostfwd, half-closes,
    and returns what came back (b'' if nothing arrived in time)."""
    s = socket.create_connection(("127.0.0.1", port), timeout=timeout)
    got = bytearray()
    try:
        s.settimeout(timeout)
        sender = threading.Thread(target=lambda: (s.sendall(payload), s.shutdown(socket.SHUT_WR)), daemon=True)
        sender.start()
        while True:
            try:
                d = s.recv(65536)
            except socket.timeout:
                break
            except OSError:
                break
            if not d:
                break
            got += d
        sender.join(5)
    finally:
        s.close()
    return bytes(got)


def no_echo(port, wait_s):
    """True if a connection through hostfwd gets no data back within wait_s
    (slirp accepts the host side itself, so 'blocked' means silence)."""
    s = socket.create_connection(("127.0.0.1", port), timeout=10)
    try:
        s.sendall(b"is anyone there?\n")
        s.settimeout(wait_s)
        try:
            d = s.recv(100)
            return d == b""  # a close without data also means nothing was served
        except socket.timeout:
            return True
        except OSError:
            return True
    finally:
        s.close()


# ---- scenarios ----------------------------------------------------------------------

def sc_ipv6_http_fetch():
    Http6.clients = []
    httpd = Http6Server(("::", 0), Http6)
    hport = httpd.server_address[1]
    threading.Thread(target=httpd.serve_forever, daemon=True).start()
    dns = Dns6("v6only.aurora.test", "fec0::2")
    script = f"""echo N2_BEGIN
netwait -6 60
ifconfig -s
ping -6 fec0::2 2
nslookup -6 v6only.aurora.test '[fec0::2]:{dns.port}'
nslookup v6only.aurora.test '[fec0::2]:{dns.port}'
export 'AURORA_NAMESERVER=[fec0::2]:{dns.port}'
fetch -v http://v6only.aurora.test:{hport}/data.bin /home/d6.bin
fetch -v 'http://[fec0::2]:{hport}/hello.txt'
echo N2_DONE
"""
    g = boot("ipv6-fetch", script, network="ipv6=on,ipv4=off")
    try:
        g.wait_for(r"^N2_DONE", timeout=240, since=0)
        text = g.serial()
    finally:
        g.stop()
        httpd.shutdown()
        dns.close()
    m = re.search(r"^netwait: inet6 (\S+)", text, re.M)
    check(m, "no global IPv6 address (SLAAC)\n" + text[-2500:])
    check(re.search(r"inet: not configured", text), "an IPv4 address appeared on an IPv4-off network")
    addrs = re.findall(r"^\s+inet6 (\S+)/(\d+) (\S*)", text, re.M)
    kinds = {k for _, _, k in addrs}
    check({"link-local", "slaac", "temporary"} <= kinds, f"addresses: {addrs}")
    check(re.search(r"^reply from fec0::2: seq=", text, re.M), "no ICMPv6 echo reply from fec0::2")
    check(re.search(r"^v6only\.aurora\.test has IPv6 address fec0::2\s", text, re.M), "AAAA lookup failed")
    check(re.search(r"^nslookup: v6only\.aurora\.test: name not found", text, re.M), "A lookup should find nothing")
    check(("v6only.aurora.test", 28) in dns.queries and ("v6only.aurora.test", 1) in dns.queries,
          f"DNS queries seen: {dns.queries}")
    fetches = re.findall(r"^fetch: connected to (\S+) from (\S+)", text, re.M)
    check(len(fetches) == 2, f"fetch connections: {fetches}\n" + text[-2000:])
    bodies = re.findall(r"^fetch: (\d+) body bytes in \d+ ms, crc32 ([0-9a-f]{8})", text, re.M)
    want = f"{zlib.crc32(BODY):08x}"
    check(bodies and bodies[0] == (str(len(BODY)), want), f"data.bin: {bodies}, want {len(BODY)} {want}")
    check(len(bodies) == 2 and bodies[1] == ("16", f"{zlib.crc32(b'hello over IPv6' + bytes([10])):08x}"),
          f"hello.txt: {bodies}")
    check(re.search(r"^fetch: saved to /home/d6.bin", text, re.M), "body not saved to /home")
    temp = [a for a, _, k in addrs if k == "temporary"]
    # slirp proxies the connection, so the host server sees ::1; the guest
    # reports its own end. RFC 8981: outgoing connections use the
    # temporary address.
    srcs = {re.sub(r"^\[(.*)\]:\d+$", r"\1", src) for _, src in fetches}
    check(temp and srcs == {temp[0]}, f"source addresses {srcs}, temporary {temp}")
    check(len(Http6.clients) == 2 and Http6.clients[0][1] == "/data.bin", f"server requests {Http6.clients}")
    check(Http6.clients[0][2] == f"v6only.aurora.test:{hport}" and Http6.clients[1][2] == f"[fec0::2]:{hport}",
          f"Host headers {Http6.clients}")
    return (f"SLAAC {m.group(1)}; addresses {', '.join(sorted(kinds))}; ICMPv6 echo; AAAA via host DNS (A: none); "
            f"{len(BODY)}-byte body crc {want} by name and 16 bytes by [literal], from the temporary address "
            f"{temp[0]}")


def sc_listen_accept():
    p1, p2 = free_port(), free_port()
    gate = Gate()
    script = f"""netwait 60
tcpserv -n 3 7001 &
tcpserv -4 -n 1 7002 &
netgate 10.0.2.2 {gate.port} servers-up
echo N2_DONE
"""
    fwd = f"hostfwd=tcp:127.0.0.1:{p1}-:7001,hostfwd=tcp:127.0.0.1:{p2}-:7002"
    g = boot("listen-accept", script, network=fwd)
    rnd = random.Random(1505)
    sizes = [1, 100000, 300000]
    blobs = [bytes(rnd.getrandbits(8) for _ in range(n)) for n in sizes]
    try:
        g.wait_for(r"tcpserv: listening on \[::\] port 7001 \(dual-stack\)", timeout=120, since=0)
        g.wait_for(r"tcpserv: listening on 0\.0\.0\.0 port 7002", timeout=30, since=0)
        gate.wait(g, "servers-up")
        t0 = time.time()
        backs = [echo_roundtrip(p1, b) for b in blobs]
        dt = time.time() - t0
        back4 = echo_roundtrip(p2, blobs[1])
        gate.release("servers-up")
        g.wait_for(r"^N2_DONE", timeout=60, since=0)
        g.wait_for(r"tcpserv: closed .*7002|tcpserv: closed 10\.0\.2\.2", timeout=30, since=0)
        text = g.serial()
    finally:
        g.stop()
        gate.close()
    for b, back in zip(blobs, backs):
        check(back == b, f"echo of {len(b)} bytes came back as {len(back)} bytes (identical={back == b})")
    check(back4 == blobs[1], f"IPv4-only server echo: {len(back4)} bytes")
    acc = re.findall(r"^tcpserv: accepted (\S+)", text, re.M)
    closed = re.findall(r"^tcpserv: closed (\S+) bytes=(\d+) crc=([0-9a-f]{8})", text, re.M)
    check(len(acc) == 4, f"accepted lines: {acc}")
    check(sum(1 for a in acc if a.startswith("[::ffff:10.0.2.2]")) == 3, f"dual-stack peers should be v4-mapped: {acc}")
    check(sum(1 for a in acc if a.startswith("10.0.2.2:")) == 1, f"v4 socket peer: {acc}")
    want = {(str(len(b)), f"{zlib.crc32(b):08x}") for b in blobs + [blobs[1]]}
    got = {(n, c) for _, n, c in closed}
    check(got == want, f"guest byte counts/CRCs {got} != {want}")
    return (f"3 connections to a dual-stack listener (peers {acc[0].rsplit(':', 1)[0]}), 1 to an IPv4 one; "
            f"{sum(sizes) + sizes[1]} bytes echoed byte-identically ({sum(sizes) * 2 / 1024 / dt:.0f} KiB/s both ways "
            f"through slirp); guest CRCs match")


class HttpPlain(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def do_GET(self):
        body = b"pf test body\n"
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)


def sc_packet_filter():
    gate = Gate()
    h1 = http.server.ThreadingHTTPServer(("127.0.0.1", 0), HttpPlain)
    h2 = http.server.ThreadingHTTPServer(("127.0.0.1", 0), HttpPlain)
    for h in (h1, h2):
        threading.Thread(target=h.serve_forever, daemon=True).start()
    hp1, hp2 = h1.server_address[1], h2.server_address[1]
    ports = {k: free_port() for k in ("a", "b", "c", "d")}
    G = f"netgate 10.0.2.2 {gate.port}"
    script = f"""netwait 60
tcpserv -n 1 7001 &
tcpserv -n 1 7002 &
pfctl -n -f /system/etc/pf.conf
echo 'block in proto tcp to any port 7002' > /home/r1.conf
pfctl -f /home/r1.conf -e
pfctl -s rules
{G} phase-a
echo 'block out proto tcp to 10.0.2.2 port {hp1}' > /home/r2.conf
pfctl -f /home/r2.conf
fetch http://10.0.2.2:{hp1}/
fetch http://10.0.2.2:{hp2}/
echo 'set default block' > /home/r3.conf
echo 'pass out all keep state' >> /home/r3.conf
tcpserv -n 1 7003 &
pfctl -f /home/r3.conf -s rules
fetch http://10.0.2.2:{hp1}/
pfctl -s states
{G} phase-c
pfctl -s info
pfctl -d
{G} phase-d
pfctl -s info
echo N2_DONE
"""
    fwd = ",".join(f"hostfwd=tcp:127.0.0.1:{ports[k]}-:{p}" for k, p in (("a", 7001), ("b", 7002), ("c", 7003)))
    g = boot("packet-filter", script, network=fwd)
    try:
        gate.wait(g, "phase-a")
        ok_a = echo_roundtrip(ports["a"], b"passed by pf\n", timeout=20) == b"passed by pf\n"
        blocked_b = no_echo(ports["b"], 8)
        gate.release("phase-a")
        gate.wait(g, "phase-c")
        blocked_c = no_echo(ports["c"], 8)
        gate.release("phase-c")
        gate.wait(g, "phase-d")
        # A new connection after `pfctl -d`; slirp may still be retrying the
        # blocked one, so accept either serving the echo.
        ok_d = echo_roundtrip(ports["c"], b"pf disabled\n", timeout=30) == b"pf disabled\n"
        gate.release("phase-d")
        g.wait_for(r"^N2_DONE", timeout=60, since=0)
        text = g.serial()
    finally:
        g.stop()
        gate.close()
        h1.shutdown()
        h2.shutdown()
    check(re.search(r"^pfctl: /system/etc/pf\.conf: \d+ rules, default block \(not loaded\)", text, re.M),
          "the shipped pf.conf does not parse")
    check(re.search(r"^@0 block in proto tcp from any to any port 7002", text, re.M), "rule listing")
    check(ok_a, "phase a: the passed port did not echo")
    check(blocked_b, "phase a: the blocked port answered")
    acc = re.findall(r"^tcpserv: accepted", text, re.M)
    check(re.search(rf"^fetch: connect 10\.0\.2\.2:{hp1}: (Not owner|Operation not permitted)", text, re.M),
          "phase b: the blocked outbound connect did not fail with EPERM")
    bodies = re.findall(r"^fetch: 13 body bytes", text, re.M)
    check(len(bodies) == 2, f"phase b/c: expected 2 successful fetches, got {len(bodies)}")
    check(re.search(r"^tcp out \S+ -> 10\.0\.2\.2:\d+ packets=\d+", text, re.M), "phase c: no TCP state listed")
    check(blocked_c, "phase c: default block let an inbound connection through")
    check(ok_d, "phase d: after pfctl -d the server did not answer")
    infos = re.findall(r"^states \d+  passed (\d+)  blocked (\d+)  state-hits (\d+)", text, re.M)
    check(infos and int(infos[0][1]) > 0 and int(infos[0][2]) > 0, f"pf counters {infos}")
    return (f"inbound port blocked/passed; outbound connect EPERM/allowed; default-block set: outbound fetch through "
            f"state, inbound refused; disabled again: served. counters passed/blocked/state-hits {infos[0]}")


def csum16(data):
    if len(data) % 2:
        data += b"\0"
    s = sum(struct.unpack(f"!{len(data) // 2}H", data))
    while s >> 16:
        s = (s & 0xFFFF) + (s >> 16)
    return (~s) & 0xFFFF


GUEST_MAC = bytes.fromhex("525400123456")
PEER_MAC = bytes.fromhex("020000000001")
GUEST_LL = socket.inet_pton(socket.AF_INET6, "fe80::5054:ff:fe12:3456")
PEER_LL = socket.inet_pton(socket.AF_INET6, "fe80::1")
V4_SRC, V4_DST = socket.inet_aton("10.9.9.9"), socket.inet_aton("10.0.2.15")


def payload_for(n):
    return bytes(((i * 7) ^ (n >> 3) ^ (i >> 5)) & 0xFF for i in range(n))


def udp4(sport, dport, data):
    ln = 8 + len(data)
    ph = V4_SRC + V4_DST + struct.pack("!BBH", 0, 17, ln)
    c = csum16(ph + struct.pack("!HHHH", sport, dport, ln, 0) + data) or 0xFFFF
    return struct.pack("!HHHH", sport, dport, ln, c) + data


def udp6(src, dst, sport, dport, data):
    ln = 8 + len(data)
    ph = src + dst + struct.pack("!IxxxB", ln, 17)
    c = csum16(ph + struct.pack("!HHHH", sport, dport, ln, 0) + data) or 0xFFFF
    return struct.pack("!HHHH", sport, dport, ln, c) + data


def frame4(ident, off, more, piece, proto=17):
    tot = 20 + len(piece)
    fl = (0x2000 if more else 0) | (off // 8)
    h = struct.pack("!BBHHHBBH4s4s", 0x45, 0, tot, ident, fl, 64, proto, 0, V4_SRC, V4_DST)
    h = h[:10] + struct.pack("!H", csum16(h)) + h[12:]
    return GUEST_MAC + PEER_MAC + b"\x08\x00" + h + piece


def frame6(ident, off, more, piece, nh=17):
    fh = struct.pack("!BBHI", nh, 0, (off // 8) << 3 | (1 if more else 0), ident)
    h = struct.pack("!IHBB", 0x60000000, len(fh) + len(piece), 44, 64) + PEER_LL + GUEST_LL
    return GUEST_MAC + PEER_MAC + b"\x86\xdd" + h + fh + piece


def frame6_plain(udp):
    h = struct.pack("!IHBB", 0x60000000, len(udp), 17, 64) + PEER_LL + GUEST_LL
    return GUEST_MAC + PEER_MAC + b"\x86\xdd" + h + udp


def crafted_cases():
    """[(name, expect_delivered, payload_len, [frames])] and the expected
    reassembly counters. Payload lengths identify the datagrams."""
    cases = []
    ident = 0x4100

    def v4(name, n, plan, expect):
        nonlocal ident
        ident += 1
        d = udp4(40000, 7200, payload_for(n))
        frames = []
        for p in plan:
            off, end, more = p[0], p[1], p[2]
            piece = d[off:end] if len(p) < 4 else p[3]
            frames.append(frame4(ident, off, more, piece))
        cases.append((name, expect, n, frames))

    def v6(name, n, plan, expect):
        nonlocal ident
        ident += 1
        d = udp6(PEER_LL, GUEST_LL, 40000, 7200, payload_for(n))
        frames = []
        for p in plan:
            off, end, more = p[0], p[1], p[2]
            piece = d[off:end] if len(p) < 4 else p[3]
            frames.append(frame6(ident, off, more, piece))
        cases.append((name, expect, n, frames))

    v4("v4-in-order", 3000, [(0, 1480, 1), (1480, 2960, 1), (2960, 3008, 0)], True)
    v4("v4-reversed", 3104, [(2960, 3112, 0), (1480, 2960, 1), (0, 1480, 1)], True)
    v4("v4-duplicate", 3208, [(0, 1480, 1), (1480, 2960, 1), (1480, 2960, 1), (2960, 3216, 0)], True)
    bad = bytearray(udp4(40000, 7200, payload_for(3312))[1472:2960])
    bad[0:8] = b"TEARDROP"
    v4("v4-overlap-different", 3312, [(0, 1480, 1), (1472, 2960, 1, bytes(bad)), (2960, 3320, 0)], False)
    v4("v4-overlap-same-bytes", 3408, [(0, 1480, 1), (1400, 2960, 1), (2960, 3416, 0)], False)
    v4("v4-ping-of-death", 3504, [(0, 1480, 1), (65528, 65544, 0, b"X" * 16)], False)
    v4("v4-misaligned-then-good", 3608, [(0, 1477, 1), (1480, 2960, 1), (2960, 3616, 0), (0, 1480, 1)], True)
    v4("v4-conflicting-ends", 3704, [(0, 1480, 1), (2960, 3712, 0), (1480, 2960, 0)], False)
    v6("v6-in-order", 3000, [(0, 1448, 1), (1448, 2896, 1), (2896, 3008, 0)], True)
    v6("v6-reversed", 3104, [(2896, 3112, 0), (1448, 2896, 1), (0, 1448, 1)], True)
    bad6 = bytearray(udp6(PEER_LL, GUEST_LL, 40000, 7200, payload_for(3312))[1440:2896])
    bad6[0:8] = b"OVERLAP6"
    v6("v6-overlap", 3312, [(0, 1448, 1), (1440, 2896, 1, bytes(bad6)), (2896, 3320, 0)], False)
    v6("v6-too-big", 3504, [(0, 1448, 1), (65520, 65536, 0, b"Y" * 16)], False)
    # atomic fragment (RFC 6946): offset 0, M = 0
    ident += 1
    cases.append(("v6-atomic", True, 704, [frame6(ident, 0, False, udp6(PEER_LL, GUEST_LL, 40000, 7200,
                                                                       payload_for(704)))]))
    counters = {"reassembled": 6, "overlaps": 3, "duplicates": 1, "too-big": 2, "bad": 2, "poisoned": 3}
    return cases, counters


class FakeLink:
    """The other end of a QEMU -netdev dgram link: sends crafted frames and
    answers neighbor solicitations for fe80::1 (so the guest's replies can
    be delivered)."""

    def __init__(self):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("127.0.0.1", 0))
        self.port = self.sock.getsockname()[1]
        self.qemu_port = free_port(kind=socket.SOCK_DGRAM)
        self.replies = []
        self.ns_answered = 0
        threading.Thread(target=self._run, daemon=True).start()

    def send(self, frame):
        self.sock.sendto(frame, ("127.0.0.1", self.qemu_port))

    def _run(self):
        while True:
            try:
                f, _ = self.sock.recvfrom(4096)
            except OSError:
                return
            if len(f) < 54 or f[12:14] != b"\x86\xdd":
                continue
            nh, src, dst = f[20], f[22:38], f[38:54]
            body = f[54:]
            if nh == 58 and body and body[0] == 135 and body[8:24] == PEER_LL:
                na = bytearray(struct.pack("!BBHI", 136, 0, 0, 0x60000000) + PEER_LL + b"\x02\x01" + PEER_MAC)
                ph = PEER_LL + src + struct.pack("!IxxxB", len(na), 58)
                na[2:4] = struct.pack("!H", csum16(ph + bytes(na)))
                h = struct.pack("!IHBB", 0x60000000, len(na), 58, 255) + PEER_LL + src
                self.send(GUEST_MAC + PEER_MAC + b"\x86\xdd" + h + bytes(na))
                self.ns_answered += 1
            elif nh == 17 and dst == PEER_LL and len(body) > 8:
                self.replies.append(body[8:].decode(errors="replace"))

    def close(self):
        self.sock.close()


class TcpPeer(FakeLink):
    """A scripted TCP peer at [fe80::1] on the fake link: builds segments
    with chosen options and windows and records every segment the guest
    sends, so the test can check window scaling, SACK and loss recovery
    exactly."""

    def __init__(self):
        self.segs = []
        self.cv = threading.Condition()
        super().__init__()

    def _run(self):
        while True:
            try:
                f, _ = self.sock.recvfrom(4096)
            except OSError:
                return
            if len(f) >= 54 + 20 and f[12:14] == b"\x86\xdd" and f[20] == 6 and f[38:54] == PEER_LL:
                with self.cv:
                    self.segs.append(parse_tcp(f[54:]))
                    self.cv.notify_all()
                continue
            if len(f) >= 54 and f[12:14] == b"\x86\xdd" and f[20] == 58 and f[54] == 135 and f[62:78] == PEER_LL:
                src = f[22:38]
                na = bytearray(struct.pack("!BBHI", 136, 0, 0, 0x60000000) + PEER_LL + b"\x02\x01" + PEER_MAC)
                ph = PEER_LL + src + struct.pack("!IxxxB", len(na), 58)
                na[2:4] = struct.pack("!H", csum16(ph + bytes(na)))
                h = struct.pack("!IHBB", 0x60000000, len(na), 58, 255) + PEER_LL + src
                self.send(GUEST_MAC + PEER_MAC + b"\x86\xdd" + h + bytes(na))
                self.ns_answered += 1

    def tcp(self, seq, ack, flags, window, data=b"", opts=b""):
        hl = 20 + len(opts)
        h = struct.pack("!HHIIBBHHH", 40001, 7001, seq & 0xFFFFFFFF, ack & 0xFFFFFFFF, (hl // 4) << 4, flags,
                        window, 0, 0) + opts
        ph = PEER_LL + GUEST_LL + struct.pack("!IxxxB", len(h) + len(data), 6)
        c = csum16(ph + h + data)
        seg = h[:16] + struct.pack("!H", c) + h[18:] + data
        ip = struct.pack("!IHBB", 0x60000000, len(seg), 6, 64) + PEER_LL + GUEST_LL
        self.send(GUEST_MAC + PEER_MAC + b"\x86\xdd" + ip + seg)

    def wait(self, pred, timeout, what, g):
        deadline = time.time() + timeout
        with self.cv:
            while True:
                for s in self.segs:
                    if not s.get("used") and pred(s):
                        s["used"] = True
                        return s
                if time.time() > deadline or not g.alive():
                    raise Failure(f"no guest segment: {what}; seen {[(x['flags'], x['seq'], x['ack'], len(x['data'])) for x in self.segs[-12:]]}")
                self.cv.wait(0.2)


def parse_tcp(b):
    seq, ack = struct.unpack("!II", b[4:12])
    hl = (b[12] >> 4) * 4
    o = {"seq": seq, "ack": ack, "flags": b[13], "win": struct.unpack("!H", b[14:16])[0], "data": b[hl:],
         "sack": [], "ws": None, "sack_ok": False, "mss": None}
    i, opts = 0, b[20:hl]
    while i < len(opts):
        k = opts[i]
        if k == 0:
            break
        if k == 1:
            i += 1
            continue
        ln = opts[i + 1]
        if ln < 2:
            break
        v = opts[i + 2:i + ln]
        if k == 2:
            o["mss"] = struct.unpack("!H", v)[0]
        elif k == 3:
            o["ws"] = v[0]
        elif k == 4:
            o["sack_ok"] = True
        elif k == 5:
            o["sack"] = [struct.unpack("!II", v[j:j + 8]) for j in range(0, len(v), 8)]
        i += ln
    return o


def sack_opt(blocks):
    return b"\x01\x01" + struct.pack("!BB", 5, 2 + 8 * len(blocks)) + b"".join(struct.pack("!II", l & 0xFFFFFFFF,
                                                                                            r & 0xFFFFFFFF)
                                                                               for l, r in blocks)


def sc_tcp_sack_wscale():
    """Window scaling, SACK (receive and send side) and SACK-driven fast
    retransmission, against a scripted peer on the fake link."""
    peer = TcpPeer()
    script = """tcpserv -n 1 7001
echo N2_DONE
"""
    extra = ["-netdev", f"dgram,id=n1,local.type=inet,local.host=127.0.0.1,local.port={peer.qemu_port},"
             f"remote.type=inet,remote.host=127.0.0.1,remote.port={peer.port}",
             "-device", "virtio-net-pci,netdev=n1,mac=52:54:00:12:34:56"]
    g = boot("tcp-sack", script, network=None, extra=extra)
    P = 1000  # our ISN
    WS, WIN = 7, 100  # we advertise 100 << 7 = 12800 bytes
    data = bytes(random.Random(15).getrandbits(8) for _ in range(20160))  # 14 segments of 1440
    MSS = 1440
    notes = {}
    try:
        g.wait_for(r"net6: valid fe80::5054:ff:fe12:3456", timeout=120, since=0)
        g.wait_for(r"tcpserv: listening on \[::\] port 7001", timeout=60, since=0)
        syn_opts = struct.pack("!BBH", 2, 4, MSS) + b"\x01\x03\x03" + bytes([WS]) + b"\x01\x01\x04\x02"
        peer.tcp(P, 0, 0x02, WIN, opts=syn_opts)
        sa = peer.wait(lambda s: s["flags"] & 0x12 == 0x12, 30, "SYN-ACK", g)
        check(sa["ack"] == P + 1, f"SYN-ACK acks {sa['ack']}")
        check(sa["ws"] is not None and sa["sack_ok"], f"SYN-ACK options ws={sa['ws']} sack_ok={sa['sack_ok']}")
        notes["synack"] = f"mss {sa['mss']} ws {sa['ws']} sack_ok"
        G = sa["seq"] + 1
        gws = sa["ws"]
        peer.tcp(P + 1, G, 0x10, WIN)
        # The guest echoes as it reads. Every data segment it sends goes
        # into `got` (offsets from G); `cum` is the contiguous prefix.
        got = {}
        state = {"cum": 0, "next": 0}

        def take_data():
            """Collects new guest data segments; returns the new ones."""
            new = []
            with peer.cv:
                while state["next"] < len(peer.segs):
                    s_ = peer.segs[state["next"]]
                    state["next"] += 1
                    if s_["data"]:
                        off_ = (s_["seq"] - G) & 0xFFFFFFFF
                        new.append((off_, s_["data"]))
            for off_, d_ in new:
                got[off_] = d_
            while state["cum"] in got:
                state["cum"] += len(got[state["cum"]])
            return new

        def ack_echo():
            take_data()
            peer.tcp(P + 1 + sent[0], G + state["cum"], 0x10, WIN)

        sent = [0]
        # 1. receive side: a hole at segment 1 must be reported in SACK blocks
        segs = [(P + 1 + i * MSS, data[i * MSS:(i + 1) * MSS]) for i in range(len(data) // MSS)]
        first_half = segs[:7]
        peer.tcp(first_half[0][0], G, 0x18, WIN, first_half[0][1])
        for s_, d_ in first_half[2:]:
            peer.tcp(s_, G, 0x18, WIN, d_)
        hole_l, hole_r = first_half[1][0], first_half[2][0]
        end7 = first_half[-1][0] + MSS
        ack = peer.wait(lambda x: x["ack"] == hole_l and any(l == hole_r and r == end7 for l, r in x["sack"]), 60,
                        "duplicate ACK with a SACK block for the out-of-order data", g)
        notes["rx_sack"] = f"ACK at {hole_l - P - 1} with SACK {[(l - P - 1, r - P - 1) for l, r in ack['sack']]}"
        peer.tcp(first_half[1][0], G, 0x18, WIN, first_half[1][1])
        peer.wait(lambda x: x["ack"] == end7, 60, "cumulative ACK after the hole is filled", g)
        sent[0] = end7 - P - 1
        ack_echo()  # acknowledge whatever echo came back so far
        # 2. send side: designate the next guest segment at `cum` as lost:
        # acknowledge only up to it and SACK what follows.
        base = state["cum"]
        for s_, d_ in segs[7:]:
            peer.tcp(s_, G + base, 0x18, WIN, d_)
        sent[0] = len(data)
        lost = None
        retrans = None
        dupacks = 0
        max_out = 0
        deadline = time.time() + 240
        while time.time() < deadline and state["cum"] < len(data):
            with peer.cv:
                peer.cv.wait(0.3)
            for off_, d_ in take_data():
                if off_ < base:
                    continue  # data the guest already had acknowledged, resent
                if lost is None and off_ == base:
                    lost = (off_, off_ + len(d_))
                    del got[off_]  # pretend it never arrived
                    state["cum"] = base
                    continue
                if lost and off_ == lost[0] and retrans is None and dupacks:
                    retrans = dupacks
                    # take_data() stored the whole batch first; when the
                    # resend came in the same batch as segments before it,
                    # their duplicate-ACK branch below popped it again and
                    # the peer never acknowledged it: the guest's RTO fired
                    # and `timeouts` was 1 (failed 2 of 4 runs at -smp 1
                    # under load). The resend is here: keep it.
                    got[off_] = d_
                if lost and retrans is None:
                    got.pop(lost[0], None)
                    state["cum"] = base
                    blocks = []
                    for o in sorted(k for k in got if k >= lost[1]):
                        if blocks and blocks[-1][1] == o:
                            blocks[-1][1] = o + len(got[o])
                        else:
                            blocks.append([o, o + len(got[o])])
                    blocks = sorted(blocks, key=lambda bl: -bl[1])[:3]
                    max_out = max(max_out, max(o + len(got[o]) for o in got) - lost[0])
                    check(max_out <= (WIN << WS), f"guest sent past the scaled window: {max_out} > {WIN << WS}")
                    peer.tcp(P + 1 + len(data), G + lost[0], 0x10, WIN,
                             opts=sack_opt([(G + l, G + r) for l, r in blocks]))
                    dupacks += 1
                else:
                    while state["cum"] in got:
                        state["cum"] += len(got[state["cum"]])
                    peer.tcp(P + 1 + len(data), G + state["cum"], 0x10, WIN)
        check(lost is not None, "the guest sent no data to lose")
        check(retrans is not None, f"no retransmission of the lost segment after {dupacks} SACK duplicate ACKs")
        stream = b""
        while len(stream) in got:
            stream += got[len(stream)]
        check(stream == data, f"echoed stream differs ({len(stream)} of {len(data)} bytes)")
        notes["recovery"] = f"the held segment was resent after {retrans} SACK duplicate ACKs"
        notes["window"] = f"at most {max_out} bytes outstanding past the hole (window {WIN} << {WS} = {WIN << WS})"
        # 3. close
        peer.tcp(P + 1 + len(data), G + len(data), 0x11, WIN)
        fin = peer.wait(lambda s: s["flags"] & 0x01, 60, "guest FIN", g)
        peer.tcp(P + 2 + len(data), fin["seq"] + len(fin["data"]) + 1, 0x10, WIN)
        g.wait_for(r"^N2_DONE", timeout=60, since=0)
        text = g.serial()
    finally:
        g.stop()
        peer.close()
    m = re.search(r"tcpserv: tcpinfo \S+ mss=(\d+) snd_wscale=(\d+) rcv_wscale=(\d+) sack=(\d+) retransmits=(\d+) "
                  r"fast_retransmits=(\d+) sack_retransmits=(\d+) timeouts=(\d+) ooo=(\d+)", text)
    check(m, "no tcpinfo line from tcpserv")
    mss, snd_ws, rcv_ws, sack, rex, fast, srex, tmo, ooo = map(int, m.groups())
    check(snd_ws == WS and rcv_ws == gws and sack == 1, f"negotiated snd_ws {snd_ws} rcv_ws {rcv_ws} sack {sack}")
    check(fast >= 1 and tmo == 0, f"fast retransmits {fast}, timeouts {tmo}: recovery was not SACK/dupack driven")
    check(ooo >= 1, f"out-of-order segments counted: {ooo}")
    check(re.search(rf"tcpserv: closed \S+ bytes={len(data)} crc={zlib.crc32(data):08x}", text), "guest byte count/CRC")
    return (f"SYN-ACK {notes['synack']}; {notes['rx_sack']}; {notes['recovery']}; {notes['window']}; guest counters: "
            f"retransmits {rex}, fast {fast}, sack-driven {srex}, timeouts {tmo}, out-of-order {ooo}")


def sc_frag_reassembly():
    # Part 1: real fragments made by slirp (host -> guest UDP through hostfwd)
    hu = free_port(kind=socket.SOCK_DGRAM)
    sizes = [2000, 4000, 9000, 30000]
    script = f"""netwait 60
udpserv -n {len(sizes)} 7100
ifconfig -s
echo N2_DONE
"""
    g = boot("frag-slirp", script, network=f"hostfwd=udp:127.0.0.1:{hu}-:7100")
    replies = []
    try:
        g.wait_for(r"udpserv: listening on \[::\]:7100", timeout=120, since=0)
        u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        u.settimeout(30)
        for n in sizes:
            u.sendto(payload_for(n), ("127.0.0.1", hu))
            replies.append(u.recvfrom(256)[0].decode())
        u.close()
        g.wait_for(r"^N2_DONE", timeout=60, since=0)
        text = g.serial()
    finally:
        g.stop()
    want = [f"len={n} crc={zlib.crc32(payload_for(n)):08x}" for n in sizes]
    check(replies == want, f"replies {replies} != {want}")
    m = re.search(r"reassembly fragments (\d+) reassembled (\d+) overlaps (\d+)", text)
    check(m and int(m.group(2)) == len(sizes), f"slirp part: reassembly counters {m.group(0) if m else None}")
    part1 = f"slirp-fragmented UDP {sizes} bytes reassembled ({m.group(1)} fragments), CRCs match both ways"

    # Part 2: crafted fragments over a fake link
    link = FakeLink()
    cases, counters = crafted_cases()
    extra = ["-netdev", f"dgram,id=n1,local.type=inet,local.host=127.0.0.1,local.port={link.qemu_port},"
             f"remote.type=inet,remote.host=127.0.0.1,remote.port={link.port}",
             "-device", "virtio-net-pci,netdev=n1,mac=52:54:00:12:34:56"]
    script2 = """udpserv -e THE-END 7200
ifconfig -s
echo N2_DONE
"""
    g = boot("frag-crafted", script2, network=None, extra=extra)
    try:
        g.wait_for(r"net6: valid fe80::5054:ff:fe12:3456", timeout=120, since=0)
        g.wait_for(r"udpserv: listening on \[::\]:7200", timeout=60, since=0)
        for _, _, _, frames in cases:
            for f in frames:
                link.send(f)
                time.sleep(0.02)
        link.send(frame6_plain(udp6(PEER_LL, GUEST_LL, 40000, 7200, b"THE-END")))
        g.wait_for(r"^N2_DONE", timeout=120, since=0)
        text = g.serial()
    finally:
        g.stop()
        link.close()
    got = re.findall(r"^udpserv: from \[(\S+)\]:\d+ len=(\d+) crc=([0-9a-f]{8})", text, re.M)
    got_lens = [int(n) for _, n, _ in got if n != "7"]
    exp_lens = sorted(n for _, e, n, _ in cases if e)
    check(sorted(got_lens) == exp_lens, f"delivered {sorted(got_lens)}, expected {exp_lens}")
    for src, n, c in got:
        if n == "7":
            continue
        check(c == f"{zlib.crc32(payload_for(int(n))):08x}", f"datagram of {n} bytes has crc {c}")
        fam = "v4" if src.startswith("::ffff:") else "v6"
        names = [nm for nm, e, ln, _ in cases if e and ln == int(n) and nm.startswith(fam)]
        check(names, f"{n} bytes arrived over {fam}: unexpected")
    m = re.search(r"reassembly fragments (\d+) reassembled (\d+) overlaps (\d+) duplicates (\d+) poisoned (\d+) "
                  r"too-big (\d+) bad (\d+)", text)
    check(m, "no reassembly counters")
    have = dict(zip(["fragments", "reassembled", "overlaps", "duplicates", "poisoned", "too-big", "bad"],
                    map(int, m.groups())))
    for k, v in counters.items():
        check(have[k] == v, f"counter {k} = {have[k]}, expected {v} (all: {have})")
    return (f"{part1}; crafted: {len(cases)} datagrams, the {len(exp_lens)} valid ones delivered with correct CRCs, "
            f"counters {have}; guest replies seen on the link: {len(link.replies)}, NS answered {link.ns_answered}")


SSH_VENV = env.BUILD / "ssh-venv"


def ssh_venv_python():
    """build/ssh-venv with paramiko from tools/ssh_test_requirements.txt
    (exact versions, --require-hashes)."""
    py = SSH_VENV / ("Scripts/python.exe" if env.IS_WINDOWS else "bin/python")
    stamp = SSH_VENV / "requirements.sha256"
    req = env.ROOT / "tools" / "ssh_test_requirements.txt"
    digest = hashlib.sha256(req.read_bytes()).hexdigest()
    if py.exists() and stamp.exists() and stamp.read_text() == digest:
        return py
    subprocess.run([sys.executable, "-m", "venv", "--clear", str(SSH_VENV)], check=True, capture_output=True)
    r = subprocess.run([str(py), "-m", "pip", "install", "--disable-pip-version-check", "--require-hashes",
                        "--no-deps", "--only-binary=:all:", "-r", str(req)], capture_output=True, text=True)
    if r.returncode:
        raise Failure("pip install of the SSH test server failed:\n" + r.stdout[-1500:] + r.stderr[-1500:])
    stamp.write_text(digest)
    return py


class SshServer:
    def __init__(self, user, password, pubkey_path):
        py = ssh_venv_python()
        self.events = []
        self.proc = subprocess.Popen([str(py), "-I", str(env.ROOT / "tools" / "ssh_test_server.py"), "--user", user,
                                      "--password", password, "--pubkey", str(pubkey_path),
                                      "--hostkey-type", "ed25519"],
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        line = self.proc.stdout.readline()
        if not line:
            raise Failure("SSH server did not start: " + self.proc.stderr.read()[-2000:])
        first = json.loads(line)
        self.port, self.fp = first["port"], first.get("hostkey_fp")
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        for line in self.proc.stdout:
            try:
                self.events.append(json.loads(line))
            except ValueError:
                pass

    def close(self):
        self.proc.kill()  # our own child process
        self.proc.wait(10)


def sc_ssh_session():
    user = "aurora"
    password = "pw-" + hashlib.sha256(os.urandom(16)).hexdigest()[:20]
    WORK.mkdir(parents=True, exist_ok=True)
    pub = WORK / "ssh_authorized.pub"
    if pub.exists():
        pub.unlink()
    srv = SshServer(user, password, pub)
    gate = Gate()
    blob = bytes(random.Random(22).getrandbits(8) for _ in range(150000))
    h = http.server.ThreadingHTTPServer(("127.0.0.1", 0), type("B", (http.server.BaseHTTPRequestHandler,), {
        "protocol_version": "HTTP/1.1", "log_message": lambda *a: None,
        "do_GET": lambda self: (self.send_response(200), self.send_header("Content-Length", str(len(blob[:60000]))),
                                self.send_header("Connection", "close"), self.end_headers(),
                                self.wfile.write(blob[:60000]))}))
    threading.Thread(target=h.serve_forever, daemon=True).start()
    hp = h.server_address[1]
    host = f"-p {srv.port} {user}@10.0.2.2"
    script = f"""netwait 60
dbselftest
export DROPBEAR_PASSWORD={password}
echo SSH_STEP1
dbclient -y {host} 'echo aurora-ssh-ok && hostname'
echo SSH_STEP1_STATUS $?
fetch http://10.0.2.2:{hp}/blob /home/blob.bin
echo SSH_STEP2
dbclient {host} aurora-sha256 < /home/blob.bin
echo SSH_STEP2_STATUS $?
dropbearkey -t ed25519 -f /home/id_ed25519
netgate 10.0.2.2 {gate.port} pubkey
unset DROPBEAR_PASSWORD
echo SSH_STEP3
dbclient -i /home/id_ed25519 {host} 'echo pubkey-login-ok'
echo SSH_STEP3_STATUS $?
echo N2_DONE
"""
    g = boot("ssh", script, network=True)
    try:
        gate.wait(g, "pubkey", timeout=400)
        m = re.search(r"^(ssh-ed25519 [A-Za-z0-9+/=]+)", g.serial(), re.M)
        check(m, "dropbearkey printed no public key\n" + g.serial()[-2000:])
        pub.write_text(m.group(1) + " aurora\n")
        gate.release("pubkey")
        g.wait_for(r"^N2_DONE", timeout=400, since=0)
        text = g.serial()
    finally:
        g.stop()
        gate.close()
        h.shutdown()
        srv.close()
    def section(a, b):
        i, j = text.find(a.strip()), text.find(b)
        return text[i:j] if i >= 0 and j > i else ""
    check(re.search(r"^dbselftest: all passed", text, re.M), "Dropbear crypto self-test:\n" +
          "\n".join(l for l in text.splitlines() if l.startswith("dbselftest")))
    s1 = section("SSH_STEP1\n", "SSH_STEP1_STATUS")
    check("aurora-ssh-ok" in s1, "command output missing:\n" + s1[-1500:] + text[-1500:])
    check(socket.gethostname().lower() in s1.lower(), f"hostname {socket.gethostname()} not in output:\n{s1[-800:]}")
    check(re.search(r"^SSH_STEP1_STATUS 0", text, re.M), "dbclient exit status (password login)")
    want = f"{hashlib.sha256(blob[:60000]).hexdigest()} 60000"
    check(want in section("SSH_STEP2\n", "SSH_STEP2_STATUS"), f"stdin through the channel: want {want}")
    check(re.search(r"^SSH_STEP3_STATUS 0", text, re.M) and "pubkey-login-ok" in section("SSH_STEP3", "SSH_STEP3_STATUS"),
          "public-key login failed:\n" + section("SSH_STEP3", "N2_DONE")[-1500:])
    auths = [(e["method"], e["ok"]) for e in srv.events if e.get("event") == "auth"]
    check(("password", True) in auths and ("publickey", True) in auths, f"server auth events {auths}")
    kex = [e for e in srv.events if e.get("event") == "kex"]
    execs = [e["command"] for e in srv.events if e.get("event") == "exec"]
    return (f"crypto known-answer tests pass; dbclient (Dropbear 2026.94) -> paramiko server on the host: password login ran "
            f"'echo aurora-ssh-ok && hostname' (host {socket.gethostname()}); 60000 bytes of stdin hashed on the "
            f"host match; ed25519 key from dropbearkey logged in; cipher {kex[0]['cipher'] if kex else '?'}, "
            f"mac {kex[0]['mac'] if kex else '?'}, client {kex[0]['client'] if kex else '?'}; commands {execs}")


THROUGHPUT_SCRIPT = """echo PERF_BEGIN
bench settle net
bench tscmark begin
bench tcp 10.0.2.2 {sink} {nbytes}
bench tcprecv 10.0.2.2 {source} {nbytes}
sleep 6
bench tscmark end
echo PERF_DONE
"""


def throughput_run(nic, i, servers):
    """One fresh boot measuring like tools/perf_test.py: the TSC rate is
    measured against the host clock between two marks; the transfers are
    timed with the TSC inside the guest."""
    import perf_test
    sink, source = servers.ports
    g = boot(f"tput-{nic}-{i}", THROUGHPUT_SCRIPT.format(sink=sink, source=source, nbytes=perf_test.TCP_BYTES),
             variant="release", nic=nic, network=True)
    try:
        # bench settle may wait up to 120 guest-seconds, which TCG at -smp 4
        # on a loaded host stretches past 300 host-seconds
        _, t0 = perf_test.wait_serial(g, r"name=tscmark_begin tsc=\d+ guest_ms=\d+\s", 600)
        m, t1 = perf_test.wait_serial(g, r"name=tscmark_end tsc=\d+ guest_ms=\d+\s", 600)
        perf_test.wait_serial(g, r"^PERF_DONE", 60, since=m.end())
        text = g.serial()
    finally:
        g.stop()
    b = {}
    for line in text.splitlines():
        if line.startswith("AURORA_BENCH "):
            d = perf_test.kv(line)
            b[d.pop("name")] = d
    errs = [l for l in text.splitlines() if l.startswith("bench:")]
    check(not errs and "tcp_send" in b and "tcp_recv" in b, f"bench errors {errs} results {list(b)}")
    hz = (int(b["tscmark_end"]["tsc"]) - int(b["tscmark_begin"]["tsc"])) / (t1 - t0)
    kib_s = lambda r: int(r["bytes"]) / 1024 / (int(r["cyc"]) / hz)  # noqa: E731
    check(int(b["tcp_send"]["bytes"]) == perf_test.TCP_BYTES and int(b["tcp_recv"]["bytes"]) == perf_test.TCP_BYTES,
          f"short transfer {b['tcp_send']} {b['tcp_recv']}")
    data = bytes((k * 7 + (k >> 8)) & 0xFF for k in range(65536))
    want = 0
    for off in range(0, perf_test.TCP_BYTES, 65536):
        want = zlib.crc32(data[:min(65536, perf_test.TCP_BYTES - off)], want)
    got_crc = b["tcp_recv"].get("crc")
    check(got_crc is None or int(got_crc, 16) == want, f"received data crc {got_crc} != {want:08x}")
    return {"send": kib_s(b["tcp_send"]), "recv": kib_s(b["tcp_recv"]), "tsc_ghz": hz / 1e9}


def summary(vals):
    med = statistics.median(vals)
    return {"median": round(med, 1), "min": round(min(vals), 1), "max": round(max(vals), 1),
            "spread_pct": round((max(vals) - min(vals)) / med * 100, 1), "values": [round(v, 1) for v in vals]}


def sc_tcp_throughput():
    import perf_test
    rel = env.BUILD / "release" / "kernel.elf"
    check(rel.exists(), "release build missing: python tools/build.py build --variant release")
    servers = perf_test.Servers()
    load = perf_test.HostLoad()
    out = {}
    try:
        for nic in ("virtio-net-pci", "e1000e"):
            runs = []
            for i in range(RUNS):
                r = throughput_run(nic, i, servers)
                runs.append(r)
                print(f"  {nic} run {i}: send {r['send']:.0f} KiB/s, recv {r['recv']:.0f} KiB/s", flush=True)
            out[nic] = {"send_kib_s": summary([r["send"] for r in runs]), "recv_kib_s": summary([r["recv"] for r in runs])}
    finally:
        servers.close()
        load.stop()
    out["host_cpu_load_pct"] = load.summary()
    (OUT / "network2-throughput.json").write_text(json.dumps(out, indent=1))
    v = out["virtio-net-pci"]
    for nic in ("virtio-net-pci", "e1000e"):
        check(out[nic]["send_kib_s"]["median"] > BASELINE_SEND_KIB_S and
              out[nic]["recv_kib_s"]["median"] > BASELINE_RECV_KIB_S,
              f"{nic}: median send {out[nic]['send_kib_s']['median']} recv {out[nic]['recv_kib_s']['median']} "
              f"KiB/s not above the baseline {BASELINE_SEND_KIB_S}/{BASELINE_RECV_KIB_S}")
    e = out["e1000e"]
    return (f"virtio-net send {v['send_kib_s']['median']} KiB/s ({v['send_kib_s']['min']}-{v['send_kib_s']['max']}), "
            f"recv {v['recv_kib_s']['median']} ({v['recv_kib_s']['min']}-{v['recv_kib_s']['max']}); "
            f"e1000e send {e['send_kib_s']['median']} ({e['send_kib_s']['min']}-{e['send_kib_s']['max']}), "
            f"recv {e['recv_kib_s']['median']} ({e['recv_kib_s']['min']}-{e['recv_kib_s']['max']}); "
            f"baseline {BASELINE_SEND_KIB_S}/{BASELINE_RECV_KIB_S}; {RUNS} boots each; host load {out['host_cpu_load_pct']}")


def sc_fuzz_replay():
    r = subprocess.run([sys.executable, str(env.ROOT / "tools" / "net_fuzz.py"), "ci"], capture_output=True, text=True,
                       timeout=1800)
    lines = [l.strip() for l in r.stdout.splitlines() if l.strip()]
    check(r.returncode == 0, "net_fuzz.py ci failed:\n" + "\n".join(lines[-30:]) + r.stderr[-1500:])
    targets = [l for l in lines if ": pass (" in l]
    return f"{lines[0]}; " + "; ".join(t.split(" (")[0] + " " + t.split("(")[1].rstrip(")") for t in targets)


SCENARIOS = {
    "ipv6-http-fetch": sc_ipv6_http_fetch,
    "listen-accept": sc_listen_accept,
    "packet-filter": sc_packet_filter,
    "frag-reassembly": sc_frag_reassembly,
    "tcp-sack-wscale": sc_tcp_sack_wscale,
    "ssh-session": sc_ssh_session,
    "tcp-throughput": sc_tcp_throughput,
    "fuzz-replay": sc_fuzz_replay,
}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--only", nargs="*")
    ap.add_argument("--runs", type=int, default=5)
    a = ap.parse_args()
    global RUNS
    RUNS = a.runs
    OUT.mkdir(parents=True, exist_ok=True)
    WORK.mkdir(parents=True, exist_ok=True)
    for name, fn in SCENARIOS.items():
        if a.only and name not in a.only:
            continue
        t0 = time.time()
        try:
            detail = fn()
            res = "pass"
        except (Failure, GuestError, OSError, subprocess.SubprocessError) as e:
            detail = f"{type(e).__name__}: {e}"
            res = "fail"
        results.append({"name": name, "result": res, "detail": detail, "seconds": round(time.time() - t0, 1)})
        print(f"{'PASS' if res == 'pass' else 'FAIL'}  {name}: {detail}", flush=True)
    (OUT / "network2.json").write_text(json.dumps(results, indent=2))
    ok = sum(r["result"] == "pass" for r in results)
    print(f"network2: {ok}/{len(results)} passed")
    sys.exit(0 if ok == len(results) else 1)


RUNS = 5
if __name__ == "__main__":
    main()
