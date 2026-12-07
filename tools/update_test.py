#!/usr/bin/env python3
"""2.3: signed system updates, end to end in QEMU (OVMF, NVMe, user networking).

  update-a-to-b       install A, write user files; A checks the signed feed over
                      HTTPS, downloads B, installs it; B boots on trial, reaches
                      the desktop, is confirmed; /home identical (host PFS reader)
  tampered            on B: a changed image byte, a changed feed, a wrong key,
                      a downgrade, a replayed old feed, an expired feed and a
                      truncated download are all refused, the ESP is unchanged;
                      the truncated download then resumes (HTTP Range)
  rollback            B installs C, a kernel that panics at boot; with no input
                      the machine starts C twice, rolls back on the third start
                      and boots B, which reports the rollback (update status,
                      Settings); a later feed offering C again is refused
  interrupted         power cut during the download (A: restarts after the
                      boot) and during the install (after the kernel step, after
                      the commit, and a timed cut): always a bootable entry,
                      /home intact, a re-run finishes

Versions: A = build/test (release REL_A, from VERSION); B = build/update-b (+upd-b, release
REL_A + 1); C = build/update-c (+upd-panic, release REL_A + 2, AURORA_TEST_BOOT_PANIC).

The feed server is a local HTTPS server (Python ssl, TLS 1.2) with a
certificate for updates.aurora.test issued by the test CA the test image
trusts (tests/update/test-ca.pem; its key is derived by
tools/update_keys.py). The guest reaches it as 10.0.2.2 through QEMU's user
networking (`update check --connect 10.0.2.2`, the name is still checked).
Feeds are signed with `ssh-keygen -Y sign` using the public test key written
to build/update-test/ (D-2.3-4); the "wrong key" is a fresh ssh-keygen key in
the same directory. The release key (~/.aurora) is never read.

AURORA_TEST_SMP=N for N CPUs. Results: build/test-results/update.json
"""
import hashlib
import http.server
import json
import os
import re
import shutil
import socketserver
import ssl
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
import update_keys  # noqa: E402
import upgrade_test as upg  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402
from tls_test import OPENSSL  # noqa: E402

SMP = os.environ.get("AURORA_TEST_SMP", "1")
OUT = env.RESULTS
WORK = env.BUILD / f"update-work-smp{SMP}"
KEYS = env.BUILD / "update-test"
VERSION = upg.VERSION
# A's release number, as tools/build.py derives it from VERSION (the
# pre-release suffix dropped); B and C are the next two
REL_A = (lambda m: int(m[0]) * 10000 + int(m[1]) * 100 + int(m[2]))(VERSION.split("+")[0].split("-")[0].split(".")[:3])
REL_B, REL_C = REL_A + 1, REL_A + 2
A_DIR = env.BUILD / "test"
CANDIDATES = {  # name: (build dir, version tag, release, extra env)
    "b": (env.BUILD / "update-b", "+upd-b", REL_B, {}),
    "c": (env.BUILD / "update-c", "+upd-panic", REL_C, {"AURORA_TEST_BOOT_PANIC": "1"}),
}
HOST = "updates.aurora.test"
results = []
check = upg.check
upg.WORK = WORK  # install_a and live sticks go to our work directory


def scenario(fn):
    def wrapped():
        t0 = time.time()
        name = fn.__name__.replace("_", "-")
        try:
            detail = fn()
            results.append({"name": name, "ok": True, "detail": detail, "seconds": round(time.time() - t0, 1)})
            print(f"PASS  {name}: {detail}", flush=True)
        except Exception as e:  # noqa: BLE001
            results.append({"name": name, "ok": False, "detail": str(e)[:4000], "seconds": round(time.time() - t0, 1)})
            print(f"FAIL  {name}: {str(e)[:4000]}", flush=True)
    wrapped.__name__ = fn.__name__
    return wrapped


# ---- keys, certificates, builds ---------------------------------------------------

def never_release_key(path):
    real = (Path.home() / ".aurora").resolve()
    check(real not in Path(path).resolve().parents, f"{path} is under ~/.aurora: tests never use the release key")


def setup_keys():
    signing = update_keys.write(KEYS)
    never_release_key(signing)
    wrong = KEYS / "wrong-key"
    if not wrong.exists():
        subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "wrong key (test)", "-f", str(wrong)],
                       check=True)
    # leaf certificate for the feed server, issued by the test CA
    leaf_key, leaf, csr, ext = KEYS / "server.key", KEYS / "server.pem", KEYS / "server.csr", KEYS / "server.ext"
    ext.write_text(f"subjectAltName=DNS:{HOST}\nbasicConstraints=CA:FALSE\n")
    run_openssl(["req", "-newkey", "rsa:2048", "-nodes", "-keyout", str(leaf_key), "-out", str(csr),
                 "-subj", f"/CN={HOST}", "-sha256"])
    run_openssl(["x509", "-req", "-in", str(csr), "-out", str(leaf), "-days", "30", "-sha256", "-extfile", str(ext),
                 "-CA", str(update_keys.TEST_CA_PEM), "-CAkey", str(KEYS / "test-ca.key"), "-set_serial",
                 str(int(time.time()))])
    chain = KEYS / "server-chain.pem"
    chain.write_bytes(leaf.read_bytes() + update_keys.TEST_CA_PEM.read_bytes())
    return signing, wrong, leaf_key, chain


def run_openssl(args):
    r = subprocess.run([OPENSSL] + args, capture_output=True, text=True)
    check(r.returncode == 0, f"openssl {' '.join(args[:2])} failed: {r.stderr[-800:]}")


def ssh_sign(key, data: bytes) -> bytes:
    never_release_key(key)
    tmp = KEYS / f"tosign-{os.getpid()}"
    tmp.write_bytes(data)
    sig = Path(str(tmp) + ".sig")
    if sig.exists():
        sig.unlink()
    r = subprocess.run(["ssh-keygen", "-Y", "sign", "-q", "-f", str(key), "-n", "aurora-update-feed", str(tmp)],
                       capture_output=True, text=True)
    check(r.returncode == 0, f"ssh-keygen -Y sign failed: {r.stderr}")
    out = sig.read_bytes()
    tmp.unlink()
    sig.unlink()
    return out


def build_candidate(name):
    bdir, tag, release, extra = CANDIDATES[name]
    e = dict(os.environ, AURORA_BUILD_DIR=str(bdir), AURORA_VERSION_TAG=tag, AURORA_UPDATE_RELEASE=str(release),
             **extra)
    r = subprocess.run([sys.executable, str(env.ROOT / "tools" / "build.py"), "build", "--variant", "test"], env=e,
                       capture_output=True, text=True)
    check(r.returncode == 0, f"building candidate {name} failed:\n{r.stdout[-2000:]}\n{r.stderr[-2000:]}")
    return bdir / "test"


def image_files(vdir):
    return {"kernel": (vdir / "kernel.elf").read_bytes(), "initramfs": (vdir / "initramfs.img").read_bytes(),
            "loader": (env.ROOT / "third_party/limine-12.9.3/BOOTX64.EFI").read_bytes()}


# ---- the feed server --------------------------------------------------------------

class FeedServer:
    """HTTPS on 127.0.0.1 (the guest's 10.0.2.2). `routes` maps a path to
    bytes; `truncate` maps a path to a byte count after which the connection
    is dropped (the full Content-Length is still announced)."""

    def __init__(self, key, chain):
        self.routes, self.truncate, self.log = {}, {}, []
        srv = self

        class H(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def do_GET(self):
                body = srv.routes.get(self.path)
                rng = self.headers.get("Range")
                srv.log.append((self.path, rng))
                if body is None:
                    self.send_response(404)
                    self.send_header("Content-Length", "0")
                    self.send_header("Connection", "close")
                    self.end_headers()
                    return
                start = 0
                m = re.match(r"bytes=(\d+)-$", rng or "")
                if m and int(m.group(1)) < len(body):
                    start = int(m.group(1))
                    self.send_response(206)
                    self.send_header("Content-Range", f"bytes {start}-{len(body) - 1}/{len(body)}")
                else:
                    self.send_response(200)
                self.send_header("Content-Length", str(len(body) - start))
                self.send_header("Connection", "close")
                self.end_headers()
                cut = srv.truncate.get(self.path)
                data = body[start:] if cut is None else body[start:max(start, cut)]
                try:
                    for i in range(0, len(data), 65536):
                        self.wfile.write(data[i:i + 65536])
                    if cut is not None:
                        self.wfile.flush()
                        self.connection.shutdown(2)  # drop it: no TLS close_notify
                except OSError:
                    pass

            def log_message(self, *a):
                pass

        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.minimum_version = ctx.maximum_version = ssl.TLSVersion.TLSv1_2  # BearSSL 0.6
        ctx.load_cert_chain(str(chain), str(key))

        class S(socketserver.ThreadingMixIn, http.server.HTTPServer):
            daemon_threads = True

        self.httpd = S(("127.0.0.1", 0), H)
        self.httpd.socket = ctx.wrap_socket(self.httpd.socket, server_side=True)
        self.port = self.httpd.server_address[1]
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()

    def url(self, path):
        return f"https://{HOST}:{self.port}{path}"

    def publish(self, name, files):
        """Serves a candidate's files under /files/<name>/."""
        for f, data in files.items():
            self.routes[f"/files/{name}/{f}"] = data


def make_feed(srv, name, files, serial, release, version, issued=None, expires=None):
    now = int(time.time())
    issued = now - 3600 if issued is None else issued
    expires = now + 7 * 86400 if expires is None else expires
    lines = ["aurora-update-feed 1", "channel stable", f"serial {serial}", f"issued {issued}", f"expires {expires}",
             f"release {release}", f"version {version}"]
    for f in ("kernel", "initramfs", "loader"):
        d = files[f]
        lines.append(f"file {f} {len(d)} {hashlib.sha256(d).hexdigest()} {srv.url(f'/files/{name}/{f}')}")
    return ("\n".join(lines) + "\n").encode()


def offer(srv, feed, sig):
    srv.routes["/stable/feed"] = feed
    srv.routes["/stable/feed.sig"] = sig


# ---- guests -------------------------------------------------------------------------

def disk_guest(stick, target, name, no_reboot=True):
    return Guest(stick, boot_disk=False, keep_dir=OUT / f"upd-{name}", name=name, network=True, no_reboot=no_reboot,
                 extra=upg.USB + upg.nvme_args(target, bootindex=0))


def run_status(g, cmd, timeout=300):
    """Runs a command in the Terminal; returns (exit status, serial text of the run)."""
    since = g.mark()
    upg.run_cmd(g, cmd, timeout=60)
    m = g.wait_for(r"@@TERM \[\S+ \(pid \d+\) exited with status (\d+)\]", timeout=timeout, since=since)
    return int(m.group(1)), g.serial()[since:]


def expect(g, cmd, pattern, status=None, timeout=300):
    st, text = run_status(g, cmd, timeout)
    m = re.search(pattern, text)
    check(m, f"`{cmd}`: no {pattern!r} in its output:\n{text[-2500:]}")
    if status is not None:
        check(st == status, f"`{cmd}` exited {st}, expected {status}:\n{text[-1500:]}")
    return m


def check_cmd(srv):
    return f"update check --feed {srv.url('/stable/feed')} --connect 10.0.2.2"


def boot_desktop(g, version, since=0):
    m = g.wait_for(r"Aurora OS (\S+) \(test build", timeout=300, since=since)
    check(m.group(1) == version, f"booted {m.group(1)}, expected {version}")
    g.wait_for(r"@@HOME dev=nvme0p2 formatted=0", timeout=300, since=since)
    upg.open_terminal(g)


def esp_state(img):
    fs, text, entries = upg.boot_conf(img)
    files = {n: hashlib.sha256(fs.read("/boot/aurora/" + n) or b"").hexdigest()[:16] for n in fs.listdir("/boot/aurora")}
    default = re.search(r"^default_entry: (\d)$", text, re.M).group(1)
    return entries, default, files


BS_FMT = "<8sII QQ IIIIIIIIII 40s40s"


def bootstate(img):
    """The boot-state record (kernel/fs/bootstate.h), newest valid copy."""
    with open(img, "rb") as f:
        f.seek(40 * 512)
        raw = f.read(1024)
    best = None
    for sec in (raw[:512], raw[512:]):
        if sec[:8] != b"AURBST01":
            continue
        crc = struct.unpack_from("<I", sec, 12)[0]
        if zlib.crc32(sec[:12] + b"\0\0\0\0" + sec[16:]) != crc:
            continue
        v = struct.unpack_from(BS_FMT, sec)
        keys = ["seq", "feed_serial", "state", "trial_gen", "good_gen", "failures", "trial_release", "good_release",
                "floor_release", "failed_release", "rollbacks", "notice"]
        rec = dict(zip(keys, v[3:15]))
        rec["trial_version"] = v[15].split(b"\0")[0].decode()
        rec["good_version"] = v[16].split(b"\0")[0].decode()
        if best is None or rec["seq"] > best["seq"]:
            best = rec
    return best


def user_files(img):
    """Everything in /home but the system's own state (.aurora, .system):
    the user files the acceptance test hashes."""
    snap, _, _ = upg.pfs_snapshot(img)
    keep = {p: v for p, v in snap.items() if not p.split("/")[0].startswith(".")}
    digest = hashlib.sha256(repr(sorted((p, v[0], v[1], v[2], v[3], hashlib.sha256(v[5]).hexdigest())
                                        for p, v in keep.items())).encode()).hexdigest()
    return keep, digest


# ---- shared state between scenarios -----------------------------------------------

S = {}


def prepare():
    if S:
        return S
    OUT.mkdir(parents=True, exist_ok=True)
    WORK.mkdir(parents=True, exist_ok=True)
    signing, wrong, leaf_key, chain = setup_keys()
    S["signing"], S["wrong"] = signing, wrong
    # a check that the test key really is the one the image trusts
    trusted = (A_DIR / "initramfs.img")  # built by `make update`; checked by the guest too
    check(trusted.exists(), "build/test is missing (make update builds it)")
    S["vdir"] = {"a": A_DIR}
    for n in CANDIDATES:
        S["vdir"][n] = build_candidate(n)
    S["files"] = {n: image_files(v) for n, v in S["vdir"].items()}
    srv = FeedServer(leaf_key, chain)
    for n, f in S["files"].items():
        srv.publish(n, f)
    S["srv"] = srv
    S["stick"] = hwimage.build(WORK / "live-A.img", vdir=A_DIR, autorun_script="echo autorun-start\n")
    base = WORK / "base-A.img"
    upg.install_a(base, f"upd{SMP}")
    S["base"] = base
    S["serial"] = 10
    return S


def next_serial():
    S["serial"] += 1
    return S["serial"]


# ---- scenarios -------------------------------------------------------------------

@scenario
def update_a_to_b():
    s = prepare()
    srv = s["srv"]
    target = WORK / "a-to-b.img"
    shutil.copyfile(s["base"], target)
    _, home_before = user_files(target)
    feed = make_feed(srv, "b", s["files"]["b"], next_serial(), REL_B, VERSION + "+upd-b")
    offer(srv, feed, ssh_sign(s["signing"], feed))
    g = disk_guest(s["stick"], target, "a-to-b-A")
    with g:
        boot_desktop(g, VERSION)
        expect(g, "update status", r"@@UPDATE status state=none booted=1 ", 0)
        expect(g, check_cmd(srv), rf"@@UPDATE check=available version=\S+\+upd-b release={REL_B}", 0)
        t0 = time.time()
        expect(g, "update download", r"@@UPDATE download=ok", 0, timeout=1200)
        dl = time.time() - t0
        expect(g, "update install", r"@@UPDATE install=ok gen=2 prev_gen=1", 0, timeout=600)
        upg.no_lockdep(g)
        upg.poweroff(g)
    entries, default, files = esp_state(target)
    check([e["gen"] for e in entries] == ["2", "1"] and default == "1", f"menu after install: {entries} default {default}")
    fs = upg.Fat32(target)
    check(fs.read(entries[0]["kernel"]) == s["files"]["b"]["kernel"], "the installed kernel is not B's")
    check(fs.read(entries[0]["initramfs"]) == s["files"]["b"]["initramfs"], "the installed initramfs is not B's")
    bs = bootstate(target)
    check(bs and bs["state"] == 2 and bs["trial_gen"] == 2 and bs["good_gen"] == 1, f"boot state after install: {bs}")
    _, home_mid = user_files(target)
    check(home_mid == home_before, "the install changed user files in /home")
    g = disk_guest(s["stick"], target, "a-to-b-B")
    with g:
        g.wait_for(r"@@BOOTCOUNT trial=1 gen=2 start=1", timeout=300, since=0)
        boot_desktop(g, VERSION + "+upd-b")
        g.wait_for(r"@@BOOTCOUNT ok=1 gen=2", timeout=60, since=0)
        expect(g, "update status", rf"@@UPDATE status state=good booted=2 .* floor={REL_B}", 0)
        expect(g, check_cmd(srv), r"@@UPDATE check=uptodate", 0)
        upg.run_cmd(g, "cat /home/user-a.txt", r"@@TERM second line")
        upg.no_lockdep(g)
        upg.poweroff(g)
    keep, home_after = user_files(target)
    check(home_after == home_before, "user files in /home changed across the update")
    upg.check_user_files(upg.pfs_snapshot(target)[0], "after the update")
    bs = bootstate(target)
    check(bs["state"] == 1 and bs["good_gen"] == 2 and bs["floor_release"] == REL_B, f"boot state after B: {bs}")
    shutil.copyfile(target, WORK / "after-b.img")
    return (f"A (gen 1) checked feed serial {S['serial']}, downloaded B ({sum(map(len, s['files']['b'].values()))} B in "
            f"{dl:.0f} s over TLS), installed gen 2; B booted on trial, reached the desktop, confirmed (floor {REL_B}); "
            f"{len(keep)} user files in /home, sha256 {home_after[:16]} before and after")


@scenario
def tampered():
    s = prepare()
    srv = s["srv"]
    start = WORK / "after-b.img"
    check(start.exists(), "needs update-a-to-b")
    target = WORK / "tampered.img"
    shutil.copyfile(start, target)
    esp0 = esp_state(target)
    lines = []
    g = disk_guest(s["stick"], target, "tampered-B")
    with g:
        boot_desktop(g, VERSION + "+upd-b")
        # 1. one byte of the kernel changed on the server; the feed is genuine
        bad = dict(s["files"]["c"])
        k = bytearray(bad["kernel"])
        k[len(k) // 2] ^= 0x01
        srv.routes["/files/c-bad/kernel"] = bytes(k)
        srv.routes["/files/c-bad/initramfs"] = bad["initramfs"]
        srv.routes["/files/c-bad/loader"] = bad["loader"]
        good = make_feed(srv, "c", s["files"]["c"], next_serial(), REL_C, VERSION + "+upd-panic")
        feed = good.replace(b"/files/c/", b"/files/c-bad/")
        offer(srv, feed, ssh_sign(s["signing"], feed))
        expect(g, check_cmd(srv), r"@@UPDATE check=available", 0)
        expect(g, "update download", r"@@UPDATE download=hash-mismatch name=kernel", 1, timeout=1200)
        expect(g, "update install", r"@@UPDATE install=refused reason=not-downloaded", 1)
        lines.append("image byte: download hash mismatch, install refused")
        # 2. the feed changed after signing
        feed = make_feed(srv, "c", s["files"]["c"], next_serial(), REL_C, VERSION + "+upd-panic")
        sig = ssh_sign(s["signing"], feed)
        offer(srv, feed.replace(b"release %d" % REL_C, b"release %d" % (REL_C + 1)), sig)
        expect(g, check_cmd(srv), r"@@UPDATE check=bad-signature", 1)
        lines.append("feed byte: bad signature")
        # 3. signed with another key
        offer(srv, feed, ssh_sign(s["wrong"], feed))
        expect(g, check_cmd(srv), r"@@UPDATE check=wrong-key", 1)
        lines.append("wrong key: refused")
        # 4. downgrade: a fresh, genuine feed offering A
        feed = make_feed(srv, "a", s["files"]["a"], next_serial(), REL_A, VERSION)
        offer(srv, feed, ssh_sign(s["signing"], feed))
        expect(g, check_cmd(srv), r"@@UPDATE check=downgrade", 1)
        lines.append(f"downgrade to {REL_A}: refused")
        # 5. replay: a genuine but older feed (serial below the one recorded)
        feed = make_feed(srv, "c", s["files"]["c"], 5, REL_C, VERSION + "+upd-panic")
        offer(srv, feed, ssh_sign(s["signing"], feed))
        expect(g, check_cmd(srv), r"@@UPDATE check=replay serial=5", 1)
        lines.append("replayed serial 5: refused")
        # 6. expired
        now = int(time.time())
        feed = make_feed(srv, "c", s["files"]["c"], next_serial(), REL_C, VERSION + "+upd-panic", issued=now - 9 * 86400,
                         expires=now - 2 * 86400)
        offer(srv, feed, ssh_sign(s["signing"], feed))
        expect(g, check_cmd(srv), r"@@UPDATE check=expired", 1)
        lines.append("expired: refused")
        esp1 = esp_state(target)  # the guest has not written the ESP (read through the image file)
        check(esp1 == esp0, "a refused update changed the ESP")
        # 7. truncated download: the server drops the connection mid-file
        feed = make_feed(srv, "c", s["files"]["c"], next_serial(), REL_C, VERSION + "+upd-panic")
        offer(srv, feed, ssh_sign(s["signing"], feed))
        cut = len(s["files"]["c"]["initramfs"]) // 3
        srv.truncate["/files/c/initramfs"] = cut
        expect(g, check_cmd(srv), rf"@@UPDATE check=available version=\S+\+upd-panic release={REL_C}", 0)
        m = expect(g, "update download", r"@@UPDATE download=incomplete name=initramfs bytes=(\d+)", 1, timeout=1200)
        check(int(m.group(1)) <= cut, f"more than the server sent: {m.group(0)}")
        expect(g, "update install", r"@@UPDATE install=refused reason=not-downloaded name=initramfs", 1)
        del srv.truncate["/files/c/initramfs"]
        n0 = len(srv.log)
        expect(g, "update download", r"resuming at byte (\d+)", 0, timeout=1200)
        check(any(p == "/files/c/initramfs" and r and r.startswith("bytes=") for p, r in srv.log[n0:]),
              f"the resumed request had no Range header: {srv.log[n0:]}")
        lines.append(f"truncated at {m.group(1)} B: incomplete, install refused, resumed with Range, verified")
        upg.no_lockdep(g)
        upg.poweroff(g)
    check(esp_state(target) == esp0, "the refused updates changed the ESP")
    shutil.copyfile(target, WORK / "c-downloaded.img")  # for reference; /tmp is gone after the power-off
    return "; ".join(lines) + "; ESP unchanged throughout"


@scenario
def rollback():
    s = prepare()
    srv = s["srv"]
    start = WORK / "after-b.img"
    check(start.exists(), "needs update-a-to-b")
    target = WORK / "rollback.img"
    shutil.copyfile(start, target)
    _, home_before = user_files(target)
    feed = make_feed(srv, "c", s["files"]["c"], next_serial(), REL_C, VERSION + "+upd-panic")
    offer(srv, feed, ssh_sign(s["signing"], feed))
    g = disk_guest(s["stick"], target, "rollback-B")
    with g:
        boot_desktop(g, VERSION + "+upd-b")
        expect(g, check_cmd(srv), r"@@UPDATE check=available version=\S+\+upd-panic", 0)
        expect(g, "update download", r"@@UPDATE download=ok", 0, timeout=1200)
        expect(g, "update install", r"@@UPDATE install=ok gen=3 prev_gen=2", 0, timeout=600)
        upg.poweroff(g)
    entries, default, _ = esp_state(target)
    check([e["gen"] for e in entries] == ["3", "2"] and default == "1", f"menu: {entries} {default}")
    # one machine, no input: it must find its own way back
    g = disk_guest(s["stick"], target, "rollback-auto", no_reboot=False)
    # C's panics are expected (and B's boot replays them as pstore lines):
    # panics are counted below instead of failing the waits
    wait = g.wait_for
    g.wait_for = lambda *a, **k: wait(*a, **dict(k, fail_on_panic=False))
    with g:
        g.wait_for(r"@@BOOTCOUNT rollback=1 from=3 to=2", timeout=1200, since=0, fail_on_panic=False)
        since = g.mark()
        g.wait_for(r"Aurora OS (\S+)\+upd-b \(test build", timeout=400, since=since, fail_on_panic=False)
        g.wait_for(rf"@@BOOTCOUNT rolled_back=1 failed_release={REL_C} gen=2", timeout=300, since=since)
        g.wait_for(r"@@UPDATE_NOTICE shown=1", timeout=300, since=since)
        g.wait_for(rf"@@SETTINGS_UPDATE_NOTICE failed_release={REL_C}", timeout=120, since=since)
        # the next boot replays the panic record as "pstore| ..." lines: not counted
        log = "\n".join(l for l in g.serial().splitlines() if "pstore|" not in l)
        panics = log.count("deliberate boot panic")
        after = log[log.find("@@BOOTCOUNT rollback=1"):]
        check("AURORA_PANIC" not in after, "a panic after the rollback:\n" + after[after.find("AURORA_PANIC") - 200:][:2000])
        c_starts = len(re.findall(r"Aurora OS \S+\+upd-panic \(test build", log))
        time.sleep(3)  # the window is drawn; let the compositor show it
        g.screendump(OUT / f"update-rollback-notice-smp{SMP}.png")
        upg.open_terminal(g)
        expect(g, "update status", r"@@UPDATE status state=rolled-back booted=2 trial=3 good=2 failures=2 rollbacks=1 "
                                   rf"failed_release={REL_C}", 0)
        expect(g, check_cmd(srv), r"@@UPDATE check=rolled-back", 1)
        upg.run_cmd(g, "cat /home/user-a.txt", r"@@TERM second line")
        upg.no_lockdep(g)
        upg.poweroff(g)
    check(panics == 2 and c_starts == 3, f"expected 2 panics and 3 starts of C, saw {panics} and {c_starts}")
    entries, default, _ = esp_state(target)
    check(default == "2" and entries[1]["gen"] == "2", f"menu after the rollback: {entries} default {default}")
    bs = bootstate(target)
    check(bs["state"] == 3 and bs["failed_release"] == REL_C and bs["notice"] == 0, f"boot state: {bs}")
    _, home_after = user_files(target)
    check(home_after == home_before, "user files changed across the failed update and the rollback")
    return (f"C (gen 3) installed on B; with no input C started {c_starts} times ({panics} panics, each followed by an "
            f"automatic restart), the third start switched the menu to entry 2 and reset; B booted, showed the "
            f"notice (Settings, update status), refused the feed offering C again; /home unchanged")


@scenario
def interrupted():
    s = prepare()
    srv = s["srv"]
    out = []
    files_b = s["files"]["b"]
    # 1. power cut in the middle of the download
    target = WORK / "cut-download.img"
    shutil.copyfile(s["base"], target)
    _, home0 = user_files(target)
    esp0 = esp_state(target)
    feed = make_feed(srv, "b", files_b, next_serial(), REL_B, VERSION + "+upd-b")
    offer(srv, feed, ssh_sign(s["signing"], feed))
    g = disk_guest(s["stick"], target, "cut-dl")
    with g:
        boot_desktop(g, VERSION)
        expect(g, check_cmd(srv), r"@@UPDATE check=available", 0)
        upg.run_cmd(g, "update download")
        m = g.wait_for(r"@@UPDATE_DL name=initramfs bytes=([1-9]\d{6,})", timeout=1200)
        g.proc.kill()
        g.proc.wait(timeout=30)
    check(esp_state(target) == esp0, "a cut download changed the ESP")
    g = disk_guest(s["stick"], target, "cut-dl-again")
    with g:
        boot_desktop(g, VERSION)
        expect(g, "update download", r"no update has been checked", 1)
        expect(g, check_cmd(srv), r"@@UPDATE check=available", 0)
        expect(g, "update download", r"@@UPDATE download=ok", 0, timeout=1200)
        expect(g, "update install", r"@@UPDATE install=ok gen=2", 0, timeout=600)
        upg.poweroff(g)
    entries, _, _ = esp_state(target)
    check(entries[0]["version"].endswith("+upd-b"), f"after the re-run: {entries}")
    check(user_files(target)[1] == home0, "/home changed")
    out.append(f"download cut at {m.group(1)} B of initramfs: ESP untouched; after the boot the download restarted "
               f"and the install finished")
    # 2. power cuts during the install
    cuts = [("after-kernel", 2, None), ("after-commit", 4, None), ("clean+200ms", 1, 0.2)]
    for label, step, delay in cuts:
        t = WORK / f"cut-{label}.img"
        shutil.copyfile(s["base"], t)
        feed = make_feed(srv, "b", files_b, next_serial(), REL_B, VERSION + "+upd-b")
        offer(srv, feed, ssh_sign(s["signing"], feed))
        g = disk_guest(s["stick"], t, f"cut-{label}")
        with g:
            boot_desktop(g, VERSION)
            expect(g, check_cmd(srv), r"@@UPDATE check=available", 0)
            expect(g, "update download", r"@@UPDATE download=ok", 0, timeout=1200)
            upg.run_cmd(g, "update install" + ("" if delay is not None else f" --stop-after={step}"))
            g.wait_for(rf"@@UPDATE_STEP n={step} ", timeout=600)
            if delay is None:
                g.wait_for(rf"@@UPDATE_PAUSED n={step}", timeout=60)
            else:
                time.sleep(delay)
            last = re.findall(r"@@UPDATE_STEP n=(\d)", g.serial())
            g.proc.kill()
            g.proc.wait(timeout=30)
        entries, default, _ = esp_state(t)
        new_default = entries[int(default) - 1]["version"].endswith("+upd-b")
        fs = upg.Fat32(t)
        for e in entries:
            want = files_b if e["version"].endswith("+upd-b") else s["files"]["a"]
            check(fs.read(e["kernel"]) == want["kernel"] and fs.read(e["initramfs"]) == want["initramfs"],
                  f"{label}: entry gen {e['gen']} is incomplete")
        check(user_files(t)[1] == home0, f"{label}: /home changed")
        want = VERSION + ("+upd-b" if new_default else "")
        g = disk_guest(s["stick"], t, f"cut-{label}-boot")
        with g:
            boot_desktop(g, want)
            if new_default:
                g.wait_for(r"@@BOOTCOUNT ok=1 gen=2", timeout=120, since=0)
            else:
                # the old system finishes the job
                expect(g, check_cmd(srv), r"@@UPDATE check=available", 0)
                expect(g, "update download", r"@@UPDATE download=ok", 0, timeout=1200)
                expect(g, "update install", r"@@UPDATE install=ok gen=2", 0, timeout=600)
            upg.no_lockdep(g)
            upg.poweroff(g)
        entries, _, _ = esp_state(t)
        check(entries[0]["version"].endswith("+upd-b"), f"{label}: B is not installed in the end: {entries}")
        out.append(f"install cut {label} (last step {last[-1] if last else 0}): booted {'B' if new_default else 'A'}"
                   f"{' (confirmed)' if new_default else ', re-run finished'}")
    return "; ".join(out) + "; /home unchanged in every case"


@scenario
def release_trust():
    """The release image trusts the release key only; the test image the test key and CA."""
    pub_test = update_keys.pub_line(update_keys.public_key(update_keys.SIGNING_SEED)).split()[1].encode()
    pub_rel = (env.ROOT / "release/aurora-release-signing.pub").read_text().split()[1].encode()
    ca = update_keys.TEST_CA_PEM.read_bytes().splitlines()[2]
    seen = {}
    for v in ("release", "test"):
        img = env.BUILD / v / "initramfs.img"
        check(img.exists(), f"{img} missing (make update builds both)")
        raw = zlib.decompress(img.read_bytes()[12:])
        seen[v] = (pub_rel in raw, pub_test in raw, ca in raw)
    check(seen["release"] == (True, False, False), f"release image trust: {seen['release']}")
    check(seen["test"] == (False, True, True), f"test image trust: {seen['test']}")
    return "release initramfs: release key only, no test key or test CA; test initramfs: test key and CA only"


ALL = [release_trust, update_a_to_b, tampered, rollback, interrupted]


def main():
    names = sys.argv[1:]
    for fn in ALL:
        if names and fn.__name__.replace("_", "-") not in names:
            continue
        fn()
    ok = sum(r["ok"] for r in results)
    print(f"update: {ok}/{len(results)} passed (QEMU {SMP} CPU(s); emulated devices only, not real hardware)",
          flush=True)
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / f"update-smp{SMP}.json").write_text(json.dumps(results, indent=2))
    return 0 if ok == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
