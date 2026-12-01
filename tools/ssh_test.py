#!/usr/bin/env python3
"""SSH server acceptance (Dropbear 2026.94 on Aurora; docs/ssh.md).

    python tools/ssh_test.py          (make ssh)

Two boots of the test build with one data disk (/home); QEMU user
networking forwards a free 127.0.0.1 port to the guest's port 22. The
clients are the host's OpenSSH (ssh, ssh-keyscan, scp) and paramiko (the
pinned venv of network2, build/ssh-venv: passwords, pty size changes,
crafted authentication requests). Nothing but 127.0.0.1 is contacted.

Boot 1 (accounts alice and bob, a root password; the server is off until
the script runs `systemctl enable ssh`):
  service-off-by-default  `systemctl status ssh` before enabling: disabled,
                          no server process; then enabled, host keys made
  password-login          alice by password (paramiko): `id` as uid 1000
  wrong-password          bob with a wrong password and with the right one
                          plus "\\0junk" is refused; the kernel's audit
                          lines for it are in the serial log
  root-password-refused   root with root's correct password is refused
                          (permit_root_login no, the default)
  pubkey-login            ~/.ssh/authorized_keys written over SSH; OpenSSH
                          logs in by Ed25519 key with passwords disabled
  pty-session             interactive shell on a pty: `tty`, `stty size`
                          24x80, a window change to 40x100, `exit 3`
                          gives status 3; without a pty `tty` says "not a
                          tty"
  exit-status             `ssh alice@guest 'exit 7'` returns 7
  cat-pipe-1MiB           1 MiB of random bytes through `cat` and back,
                          byte-identical; 60000 bytes stored in ~ with
                          `cat >` and read back by a second login; scp -O
                          upload of the same file
  concurrent-20           20 logins open at once (10 alice, 10 bob: the
                          per-user process limit), each running `cat`,
                          each echoes two tokens while all are open
  disconnect-no-zombies   a pty session running `sleep 300` dropped
                          (socket closed), an OpenSSH client running
                          `cat` killed: afterwards no zombie, no leftover
                          sleep/cat, the same listener, new logins work
  guest-dbclient          from an SSH session: dbclient to the guest's own
                          server (password; via the host's port forward,
                          as Aurora's IPv4 has no loopback), and to the
                          host's paramiko server (network2's) as 10.0.2.2
  auth-fuzz               200 crafted connections and authentication
                          requests (garbage banners, random user names,
                          methods, passwords with NULs, oversized fields);
                          all refused, the server keeps serving
Boot 2 (same disk, nothing enabled by the script):
  hostkey-stable-reboot   the server starts by itself (setting kept), no
                          host key generated again, Ed25519 and ECDSA
                          fingerprints equal boot 1's; OpenSSH with
                          StrictHostKeyChecking=yes logs in
  root-login-configurable `permit_root_login yes` + `systemctl restart ssh`
                          lets root in with its password
  hostkey-files           read on the host from the data disk afterwards:
                          /home/.system/ssh 0700, keys 0600, owner root

Set AURORA_TEST_SMP=N for N CPUs. Results: build/test-results/ssh-smpN.json
"""
import base64
import hashlib
import json
import os
import random
import re
import shutil
import socket
import subprocess
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.stdout.reconfigure(errors="replace")
try:
    import paramiko
except ImportError:  # run again inside the pinned venv (network2's)
    from network2_test import ssh_venv_python
    py = ssh_venv_python()
    sys.exit(subprocess.run([str(py), str(Path(__file__).resolve())] + sys.argv[1:]).returncode)

import aurora_env as env  # noqa: E402
import hwimage  # noqa: E402
from network2_test import Gate, SshServer  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402
from upgrade_test import pfs_snapshot  # noqa: E402  (independent PFS reader)

SMP = os.environ.get("AURORA_TEST_SMP", "1")
OUT = env.RESULTS
WORK = env.RESULTS / f"ssh-work-smp{SMP}"
MIB = 1024 * 1024
PW = {"alice": "alice-" + os.urandom(6).hex(), "bob": "bob-" + os.urandom(6).hex(),
      "root": "root-" + os.urandom(6).hex()}
results = []


def check(cond, msg):
    if not cond:
        raise GuestError(msg)


def tool(name):
    p = shutil.which(name) or shutil.which(name, path=r"C:\Windows\System32\OpenSSH")
    check(p, f"host OpenSSH tool {name} not found")
    return p


class Ctx:
    g = None
    port = None
    gate = None
    key = None
    kh = None
    fp1 = None


C = Ctx()


def case(name, fn):
    t0 = time.time()
    try:
        detail = fn()
        ok = True
    except Exception as e:  # noqa: BLE001
        detail, ok = f"{type(e).__name__}: {e}", False
    if ok and C.g is not None:
        s = C.g.serial()
        if "AURORA_PANIC" in s or "LOCKDEP:" in s:
            detail, ok = "kernel panic or lock validator report:\n" + s[-2000:], False
    results.append({"name": name, "ok": ok, "detail": str(detail)[:3000], "seconds": round(time.time() - t0, 1)})
    print(f"{'PASS' if ok else 'FAIL'}  {name} ({results[-1]['seconds']} s): {str(detail)[:3000]}", flush=True)
    return ok


# ---- guest -------------------------------------------------------------------------------

def boot(name, script, disk):
    port = socket.create_server(("127.0.0.1", 0))
    C.port = port.getsockname()[1]
    port.close()
    img = hwimage.build(WORK / f"{name}.img", autorun_script=script)
    g = Guest(img, data_disk=str(disk), keep_dir=OUT / f"ssh-{name}-smp{SMP}", name=f"ssh-{name}", memory="512M",
              network=f"hostfwd=tcp:127.0.0.1:{C.port}-:22")
    g.start()
    C.g = g
    return g


def wait_server(timeout=240):
    """Until the forwarded port answers with Dropbear's banner."""
    deadline = time.time() + timeout
    while time.time() < deadline:
        check(C.g.alive(), "guest exited:\n" + C.g.serial()[-2000:])
        check("AURORA_PANIC" not in C.g.serial(), "panic:\n" + C.g.serial()[-2000:])
        try:
            with socket.create_connection(("127.0.0.1", C.port), timeout=5) as s:
                s.settimeout(10)
                if s.recv(64).startswith(b"SSH-2.0-dropbear"):
                    return
        except OSError:
            pass
        time.sleep(1)
    raise GuestError("no SSH banner on the forwarded port:\n" + C.g.serial()[-2500:])


# ---- clients -----------------------------------------------------------------------------

def pconnect(user, password=None, pkey=None):
    c = paramiko.SSHClient()
    c.set_missing_host_key_policy(paramiko.AutoAddPolicy())  # pinned separately (hostkey cases)
    c.connect("127.0.0.1", C.port, username=user, password=password, pkey=pkey, look_for_keys=False,
              allow_agent=False, timeout=60, banner_timeout=60, auth_timeout=120)
    return c


def prun(c, cmd, data=b""):
    ch = c.get_transport().open_session()
    ch.settimeout(180)
    ch.exec_command(cmd)
    if data:
        ch.sendall(data)
    ch.shutdown_write()
    out, err = bytearray(), bytearray()
    while True:
        d = ch.recv(65536)
        if not d:
            break
        out += d
    while ch.recv_stderr_ready():
        err += ch.recv_stderr(65536)
    return ch.recv_exit_status(), bytes(out), bytes(err)


def refused(user, password):
    c = paramiko.SSHClient()
    c.set_missing_host_key_policy(paramiko.AutoAddPolicy())
    try:
        c.connect("127.0.0.1", C.port, username=user, password=password, look_for_keys=False, allow_agent=False,
                  timeout=60, banner_timeout=60, auth_timeout=120)
    except paramiko.AuthenticationException:
        return True
    finally:
        c.close()  # else the refused connection stays open (a pre-auth process in the guest)
    return False


def ossh_args(user="alice", strict="accept-new", tty=False):
    return [tool("ssh"), "-p", str(C.port), "-i", str(C.key), "-o", "IdentitiesOnly=yes", "-o", "BatchMode=yes",
            "-o", "PasswordAuthentication=no", "-o", "KbdInteractiveAuthentication=no",
            "-o", f"UserKnownHostsFile={C.kh.as_posix()}", "-o", f"StrictHostKeyChecking={strict}",
            "-o", "HostKeyAlias=aurora-guest", "-o", "ConnectTimeout=60", "-o", "ServerAliveInterval=0"] + \
        (["-tt"] if tty else ["-T"]) + [f"{user}@127.0.0.1"]


def ossh(cmd, data=b"", strict="accept-new", tty=False, timeout=300, user="alice"):
    r = subprocess.run(ossh_args(user=user, strict=strict, tty=tty) + [cmd], input=data, capture_output=True, timeout=timeout)
    return r.returncode, r.stdout, r.stderr


def fingerprints():
    """{type: SHA256 fingerprint} of the server's Ed25519 and ECDSA host keys."""
    r = subprocess.run([tool("ssh-keyscan"), "-p", str(C.port), "-t", "ed25519,ecdsa", "-T", "60", "127.0.0.1"],
                       capture_output=True, text=True, timeout=180)
    fps = {}
    for line in r.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 3 and not line.startswith("#"):
            fps[parts[1]] = "SHA256:" + base64.b64encode(hashlib.sha256(base64.b64decode(parts[2])).digest()) \
                .decode().rstrip("=")
    check("ssh-ed25519" in fps and any(k.startswith("ecdsa-sha2") for k in fps),
          f"ssh-keyscan found {sorted(fps)}: {r.stderr[-500:]}")
    return fps


def ps():
    c = pconnect("alice", PW["alice"])
    try:
        st, out, _ = prun(c, "ps")
    finally:
        c.close()
    check(st == 0, "ps failed")
    rows = [l.split(None, 4) for l in out.decode(errors="replace").splitlines()[1:] if l.strip()]
    rows = [r for r in rows if len(r) == 5]
    for r in rows:  # "/system/bin/cat" -> "cat"
        r[4] = r[4].strip().split("/")[-1] if " " not in r[4].strip() else \
            r[4].strip().split(" ", 1)[0].split("/")[-1] + " " + r[4].strip().split(" ", 1)[1]
    C.last_ps = rows
    return rows  # pid ppid uid state command


# ---- boot 1 ------------------------------------------------------------------------------

SCRIPT1 = """netwait 60
echo {alice} | useradd -S alice
echo {bob} | useradd -S bob
echo {root} | passwd -S root
echo SSH_STATUS_BEFORE
systemctl status ssh
ps
echo SSH_STATUS_BEFORE_END
systemctl enable ssh
netgate 10.0.2.2 {gate} done 3600
poweroff
"""

SCRIPT2 = """netwait 60
netgate 10.0.2.2 {gate} boot2 3600
echo permit_root_login yes >> /home/.system/ssh/config
systemctl restart ssh
netgate 10.0.2.2 {gate} rootyes 3600
poweroff
"""


def c_service_off():
    wait_server()
    C.fp1 = fingerprints()
    s = C.g.serial()
    m = re.search(r"^SSH_STATUS_BEFORE\r?$(.*?)^SSH_STATUS_BEFORE_END", s, re.M | re.S)
    before = m.group(1) if m else ""
    check(m and "ssh: disabled" in before and "ssh: running" not in before and "dropbear" not in before,
          "before enabling: " + before[-800:])
    check(len(re.findall(r"sshd: generated the (ed25519|ecdsa) host key", s)) == 2, "host keys not generated:\n" +
          s[-1500:])
    check("sshd: starting Dropbear on port 22 (root login: no, passwords: yes)" in s, "sshd start line")
    return f"disabled and no dropbear process before `systemctl enable ssh`; Ed25519+ECDSA keys generated; {C.fp1}"


def c_password_login():
    t0 = time.time()
    c = pconnect("alice", PW["alice"])
    dt = time.time() - t0
    try:
        st, out, _ = prun(c, "id; echo $HOME; pwd")
    finally:
        c.close()
    text = out.decode(errors="replace")
    check(st == 0 and "uid=1000(alice) gid=1000(alice)" in text and "/home/alice" in text, f"{st} {text!r}")
    return f"alice by password in {dt:.1f} s (Argon2id in the kernel); {text.strip()!r}"


def c_wrong_password():
    check(refused("bob", "not-" + PW["bob"]), "wrong password accepted")
    time.sleep(2.5)  # the kernel's per-account back-off after a failure (1 s, then 2 s)
    check(refused("bob", PW["bob"] + "\0junk"), "right password + NUL + junk accepted")
    time.sleep(4.5)
    c = pconnect("bob", PW["bob"])  # bob's right password still works after the back-off
    st, out, _ = prun(c, "id")
    c.close()
    check(b"uid=1001(bob)" in out, out)
    s = C.g.serial()
    check(len(re.findall(r"Bad password attempt for 'bob'", s)) >= 2, "Dropbear did not log the bad attempts")
    return "wrong password and right-password+NUL refused (Dropbear: 'Bad password attempt' x2); right one works"


def c_root_refused():
    check(refused("root", PW["root"]), "root logged in with its password")
    check("root login rejected" in C.g.serial(), "Dropbear did not log the root refusal")
    return "root with its correct password refused; server log: 'root login rejected'"


def c_pubkey():
    pub = (str(C.key) + ".pub")
    for user in ("alice", "bob"):
        c = pconnect(user, PW[user])
        st, out, err = prun(c, "mkdir .ssh; cat > .ssh/authorized_keys; chmod 600 .ssh/authorized_keys",
                            Path(pub).read_bytes())
        c.close()
        check(st == 0, f"installing {user}'s authorized_keys: {st} {out!r} {err!r}")
    st, out, err = ossh("echo pubkey-ok; id")
    check(st == 0 and b"pubkey-ok" in out and b"uid=1000(alice)" in out, f"{st} {out!r} {err[-800:]!r}")
    st, out2, err = ossh("id", user="bob")
    check(st == 0 and b"uid=1001(bob)" in out2, f"bob: {st} {out2!r} {err[-800:]!r}")
    v = subprocess.run([tool("ssh"), "-V"], capture_output=True, text=True).stderr.strip()
    return f"OpenSSH ({v}) Ed25519 key login, passwords off: {out.decode().split()[0]}"


def c_pty():
    c = pconnect("alice", PW["alice"])
    try:
        st, out, _ = prun(c, "tty")
        check(st == 1 and b"not a tty" in out, f"tty without a pty: {st} {out!r}")
        ch = c.invoke_shell(term="xterm", width=80, height=24)
        ch.settimeout(120)
        buf = bytearray()

        def until(pat):
            deadline = time.time() + 120
            while not re.search(pat, buf.decode(errors="replace"), re.M):
                check(time.time() < deadline, f"pty: no {pat!r} in {buf.decode(errors='replace')[-600:]!r}")
                buf.extend(ch.recv(4096))
            return buf.decode(errors="replace")

        ch.sendall(b"tty; stty size; echo E\"\"1\n")
        t = until(r"^E1\r?$")
        check(re.search(r"/dev/tty\r?$", t, re.M) and re.search(r"^24 80\r?$", t, re.M), f"pty: {t[-500:]!r}")
        ch.resize_pty(width=100, height=40)
        ch.sendall(b"stty size; echo E\"\"2\n")
        t = until(r"^E2\r?$")
        # typeahead: the command can be echoed before the shell's prompt, so
        # the output may follow "$ " on its line (as /dev/tty does above)
        check(re.search(r"(^|\$ )40 100\r?$", t, re.M), f"after window change: {t[-500:]!r}")
        ch.sendall(b"id; echo E\"\"3\n")
        t = until(r"^E3\r?$")
        check("uid=1000(alice)" in t, t[-300:])
        ch.sendall(b"exit 3\n")
        st = ch.recv_exit_status()
        check(st == 3, f"pty shell exit status {st}")
    finally:
        c.close()
    st, out, err = ossh("tty", tty=True)
    check(st == 0 and b"/dev/tty" in out, f"OpenSSH -tt tty: {st} {out!r} {err[-300:]!r}")
    return "no pty: 'not a tty' (1); pty: /dev/tty, 24 80 -> window change -> 40 100, `exit 3` -> 3; ssh -tt tty ok"


def c_exit_status():
    st, out, err = ossh("exit 7")
    check(st == 7, f"ssh 'exit 7' returned {st} {err[-300:]!r}")
    c = pconnect("alice", PW["alice"])
    st2 = prun(c, "false")[0]
    c.close()
    check(st2 == 1, f"false -> {st2}")
    return "OpenSSH: 'exit 7' -> 7; paramiko: false -> 1"


def c_cat_pipe():
    blob = random.Random(7).randbytes(MIB)
    t0 = time.time()
    st, out, err = ossh("cat", blob)
    dt = time.time() - t0
    check(st == 0 and out == blob, f"cat round trip: status {st}, {len(out)} bytes back, equal={out == blob} "
                                   f"{err[-300:]!r}")
    small = random.Random(8).randbytes(60000)
    st, _, err = ossh("cat > stored.bin", small)
    check(st == 0, f"cat > stored.bin: {st} {err!r}")
    st, out, _ = ossh("cat stored.bin")
    check(st == 0 and out == small, f"stored file read back: {len(out)} bytes, equal={out == small}")
    detail = f"1 MiB through cat in {dt:.1f} s, SHA-256 {hashlib.sha256(out if False else blob).hexdigest()[:16]} " \
             f"both ways; 60000 bytes stored with `cat >` and read back identical"
    src = WORK / "scp-src.bin"
    src.write_bytes(small[::-1])
    r = subprocess.run([tool("scp"), "-O", "-P", str(C.port), "-i", str(C.key), "-o", "IdentitiesOnly=yes",
                        "-o", "BatchMode=yes", "-o", f"UserKnownHostsFile={C.kh.as_posix()}",
                        "-o", "HostKeyAlias=aurora-guest", src.as_posix(), "alice@127.0.0.1:scp.bin"],
                       capture_output=True, timeout=300)
    check(r.returncode == 0, f"scp -O upload: {r.returncode} {r.stderr[-500:]!r}")
    st, out, _ = ossh("cat scp.bin")
    check(out == small[::-1], f"scp'd file differs ({len(out)} bytes)")
    return detail + "; scp -O (guest scp -t) upload of 60000 bytes identical"


def c_concurrent():
    procs = []
    try:
        for i in range(20):
            # 10 per user: RLIMIT_NPROC (0.9h) allows 24 processes per user, and a
            # session is 2 (Dropbear's session process, cat)
            p = subprocess.Popen(ossh_args(user=("alice", "bob")[i % 2]) + ["exec cat"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                 stderr=subprocess.PIPE)
            procs.append(p)
            p.stdin.write(f"first-{i}\n".encode())
            p.stdin.flush()
            line = p.stdout.readline()
            if line != f"first-{i}\n".encode():
                try:
                    p.wait(20)
                except subprocess.TimeoutExpired:
                    pass
                raise GuestError(f"session {i}: {line!r}, status {p.poll()}, {p.stderr.read()[-600:] if p.poll() is not None else b''!r}\n"
                                 + C.g.serial()[-2500:])
        rows = ps()
        cats = sum(1 for r in rows if len(r) == 5 and r[4].strip() == "cat")
        check(cats == 20, f"{cats} cat processes while 20 sessions are open")
        for i, p in enumerate(procs):
            p.stdin.write(f"second-{i}\n".encode())
            p.stdin.flush()
        for i, p in enumerate(procs):
            line = p.stdout.readline()
            check(line == f"second-{i}\n".encode(), f"session {i} second token: {line!r}")
        for p in procs:
            p.stdin.close()
        codes = [p.wait(120) for p in procs]
        check(codes == [0] * 20, f"exit codes {codes}")
    finally:
        for p in procs:
            if p.poll() is None:
                p.kill()  # our own ssh client
    return f"20 sessions (10 alice, 10 bob) open at once (20 cat processes in ps, {len(rows)} processes in all); 40 tokens echoed; all exit 0"


def listener_pid():
    rows = ps()
    return [r[0] for r in rows if len(r) == 5 and r[1] == "1" and r[4].startswith("dropbear")]


def c_disconnect():
    before = listener_pid()
    check(len(before) == 1, f"listener {before} in {C.last_ps}")
    c = pconnect("alice", PW["alice"])
    ch = c.invoke_shell(width=80, height=24)
    ch.sendall(b"sleep 300\n")
    p = subprocess.Popen(ossh_args() + ["cat"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    p.stdin.write(b"x\n")
    p.stdin.flush()
    check(p.stdout.readline() == b"x\n", "cat session did not start")
    time.sleep(3)
    rows = ps()
    check(any(r[4].startswith("sleep 300") for r in rows if len(r) == 5), "sleep 300 not running")
    c.get_transport().sock.close()  # drop the connection without closing the channel
    p.kill()  # our own OpenSSH client, mid-session
    p.wait(30)
    deadline = time.time() + 120
    while True:
        rows = ps()
        zombies = [r for r in rows if len(r) == 5 and r[3] == "Z"]
        left = [r for r in rows if len(r) == 5 and (r[4].startswith("sleep 300") or r[4].strip() == "cat")]
        sessions = [r for r in rows if len(r) == 5 and r[4].startswith("dropbear") and r[1] != "1"]
        if not zombies and not left and len(sessions) == 1:  # the ps session itself
            break
        check(time.time() < deadline, f"zombies {zombies}, leftovers {left}, sessions {sessions}")
        time.sleep(3)
    check(listener_pid() == before, "the listener changed")
    return f"no zombie, no leftover sleep/cat, one session process (ps's own), listener pid {before[0]} unchanged"


def c_guest_dbclient():
    pubf = WORK / "dbclient_authorized.pub"
    srv = SshServer("hostuser", PW["bob"] + "-host", pubf)
    try:
        c = pconnect("alice", PW["alice"])
        st, out, err = prun(c, f"export DROPBEAR_PASSWORD={PW['bob']}; dbclient -y -p {C.port} bob@10.0.2.2 'echo loop-ok; id'")
        check(st == 0 and b"loop-ok" in out and b"uid=1001(bob)" in out, f"hairpin: {st} {out!r} {err[-600:]!r}")
        # dbclient's known_hosts is per host name, and the host is 10.0.2.2 both times
        st, out2, err = prun(c, f"rm .ssh/known_hosts; export DROPBEAR_PASSWORD={PW['bob']}-host; "
                                f"dbclient -y -p {srv.port} hostuser@10.0.2.2 aurora-sha256", b"hello\n")
        c.close()
        want = hashlib.sha256(b"hello\n").hexdigest()
        check(st == 0 and want.encode() in out2, f"to host: {st} {out2!r} {err[-600:]!r}")
    finally:
        srv.close()
    return "alice's session: dbclient -> the guest's own server as bob (password; through the host's port " \
           "forward, Aurora has no IPv4 loopback) ok; " \
           "dbclient -> host paramiko server: stdin hashed on the host matches"


def c_auth_fuzz():
    rnd = random.Random(1234)
    n_garbage = n_auth = 0
    for i in range(40):  # garbage instead of a version line, or after it
        try:
            with socket.create_connection(("127.0.0.1", C.port), timeout=30) as s:
                s.settimeout(30)
                s.recv(64)
                pre = b"SSH-2.0-fuzz\r\n" if i % 2 else b""
                s.sendall(pre + rnd.randbytes(rnd.randint(1, 3000)))
                try:
                    while s.recv(4096):
                        pass
                except OSError:
                    pass
            n_garbage += 1
        except OSError:
            pass
    names = ["", "root", "alice\0", "a" * 300, "nobody", "bob ", "\u00e9l\u00e8ve", "../../x", "bob\nroot"]
    for i in range(160):
        t = paramiko.Transport(("127.0.0.1", C.port))
        try:
            t.banner_timeout = 60
            t.start_client(timeout=120)
            for _ in range(3):
                user = rnd.choice(names + ["u" + rnd.randbytes(4).hex()])
                m = paramiko.Message()
                m.add_byte(bytes([paramiko.common.MSG_USERAUTH_REQUEST]))
                m.add_string(user.encode("utf-8", "surrogatepass")[:rnd.choice([10, 400, 70000])])
                m.add_string(rnd.choice([b"ssh-connection", b"ssh-userauth", rnd.randbytes(8)]))
                meth = rnd.choice([b"password", b"none", b"publickey", b"keyboard-interactive", rnd.randbytes(6)])
                m.add_string(meth)
                if meth == b"password":
                    m.add_boolean(rnd.random() < 0.1)
                    m.add_string(rnd.choice([b"", b"x\0y", rnd.randbytes(rnd.randint(1, 300)),
                                             PW["bob"].encode() + b"\0"]))
                elif meth == b"publickey":
                    m.add_boolean(rnd.random() < 0.5)
                    m.add_string(b"ssh-ed25519")
                    m.add_string(rnd.randbytes(rnd.randint(0, 100)))
                else:
                    m.add_bytes(rnd.randbytes(rnd.randint(0, 64)))
                t._send_message(m)
            time.sleep(0.05)
            check(not t.is_authenticated(), f"fuzz request {i} authenticated")
            n_auth += 1
        except (paramiko.SSHException, OSError, EOFError):
            n_auth += 1
        finally:
            t.close()
    time.sleep(5)
    c = pconnect("alice", PW["alice"])
    st, out, _ = prun(c, "echo still-serving")
    c.close()
    check(st == 0 and b"still-serving" in out, "server not serving after the fuzz")
    s = C.g.serial()
    check(not re.search(r"segv|Segmentation|killed by signal", s, re.I), "crash in the serial log:\n" + s[-1500:])
    return f"{n_garbage} garbage connections, {n_auth} connections with 3 crafted USERAUTH_REQUESTs each: " \
           f"none authenticated, no crash, alice still logs in"


# ---- boot 2 ------------------------------------------------------------------------------

def c_hostkey_stable():
    wait_server()
    s = C.g.serial()
    check("sshd: generated" not in s, "host key generated again on boot 2")
    fp2 = fingerprints()
    check(fp2 == C.fp1, f"fingerprints changed: {C.fp1} -> {fp2}")
    st, out, err = ossh("echo strict-ok", strict="yes")
    check(st == 0 and b"strict-ok" in out, f"StrictHostKeyChecking=yes login: {st} {err[-500:]!r}")
    return f"started at boot from the kept setting; fingerprints equal ({fp2['ssh-ed25519']}); " \
           "StrictHostKeyChecking=yes with boot 1's known_hosts logs in"


def c_root_configurable():
    C.gate.release("boot2")
    C.gate.wait(C.g, "rootyes", timeout=600)
    wait_server()
    check("sshd: starting Dropbear on port 22 (root login: yes, passwords: yes)" in C.g.serial(), "restart line")
    c = pconnect("root", PW["root"])
    st, out, _ = prun(c, "id")
    c.close()
    check(st == 0 and b"uid=0(root)" in out, out)
    return "permit_root_login yes + systemctl restart ssh: root logs in with its password"


def c_hostkey_files(disk):
    files, _, _ = pfs_snapshot(disk, first_lba=0)
    get = lambda n: files.get(n) or files.get("/" + n)  # noqa: E731
    d = get(".system/ssh")
    out = []
    if d:
        check(d[1] & 0o777 == 0o700 and d[2] == 0, f".system/ssh mode {d[1]:o} uid {d[2]}")
        out.append(f".system/ssh {d[1] & 0o777:o} uid {d[2]}")
    for k in ("ed25519", "ecdsa"):
        f = get(f".system/ssh/dropbear_{k}_host_key")
        check(f, f"{k} host key not on the disk: {sorted(files)[:40]}")
        check(f[1] & 0o777 == 0o600 and f[2] == 0, f"{k} key mode {f[1]:o} uid {f[2]}")
        out.append(f"{k} key {f[1] & 0o777:o} uid {f[2]} ({len(f[5])} bytes)")
    check(d, "directory .system/ssh not in the catalog")
    return "; ".join(out)


def main():
    WORK.mkdir(parents=True, exist_ok=True)
    disk = WORK / "home.img"
    with open(disk, "wb") as f:
        f.truncate(32 * MIB)
    C.key = WORK / "id_ed25519"
    for p in (C.key, Path(str(C.key) + ".pub")):
        if p.exists():
            p.unlink()
    subprocess.run([tool("ssh-keygen"), "-q", "-t", "ed25519", "-N", "", "-C", "ssh-test", "-f", str(C.key)],
                   check=True)
    C.kh = WORK / "known_hosts"
    C.kh.write_text("")
    t_all = time.time()
    C.gate = Gate()
    g = boot("boot1", SCRIPT1.format(gate=C.gate.port, **PW), disk)
    try:
        case("service-off-by-default", c_service_off)
        if C.fp1:  # the server answered
            for name, fn in (("password-login", c_password_login), ("wrong-password", c_wrong_password),
                             ("root-password-refused", c_root_refused), ("pubkey-login", c_pubkey),
                             ("pty-session", c_pty), ("exit-status", c_exit_status), ("cat-pipe-1MiB", c_cat_pipe),
                             ("concurrent-20", c_concurrent), ("disconnect-no-zombies", c_disconnect),
                             ("guest-dbclient", c_guest_dbclient), ("auth-fuzz", c_auth_fuzz)):
                case(name, fn)
        C.gate.wait(g, "done", timeout=600)
        C.gate.release("done")
        deadline = time.time() + 180
        while g.alive() and time.time() < deadline:
            time.sleep(1)
    finally:
        g.stop()
    g = boot("boot2", SCRIPT2.format(gate=C.gate.port), disk)
    try:
        C.gate.wait(g, "boot2", timeout=600)
        if case("hostkey-stable-reboot", c_hostkey_stable):
            case("root-login-configurable", c_root_configurable)
        C.gate.release("rootyes")
        deadline = time.time() + 180
        while g.alive() and time.time() < deadline:
            time.sleep(1)
        check(not g.alive(), "boot 2 did not power off")
    finally:
        g.stop()
        C.gate.close()
    C.g = None
    case("hostkey-files", lambda: c_hostkey_files(disk))
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / f"ssh-smp{SMP}.json").write_text(json.dumps({"smp": SMP, "seconds": round(time.time() - t_all),
                                                       "results": results}, indent=2))
    ok = sum(r["ok"] for r in results)
    print(f"ssh: {ok}/{len(results)} passed at -smp {SMP} in {time.time() - t_all:.0f} s")
    sys.exit(0 if ok == len(results) else 1)


if __name__ == "__main__":
    main()
