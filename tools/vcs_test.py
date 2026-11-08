#!/usr/bin/env python3
"""1.1 version control on Aurora: the git client (user/bin/git.c) against a
real git server, checked with the real git.

The host serves a test repository over git's smart HTTP protocol
(git-http-backend as CGI behind a small Python HTTP server; the pack it
sends has deltas). In the guest, a boot script clones it, inspects it
(log, status, diff), commits a change, makes a fresh repository with two
commits, and writes both repositories to a raw NVMe disk as a tar
archive. Back on the host, `git fsck --strict` must pass on both and
`git log`/`git show` must show exactly what the guest committed.

    python tools/vcs_test.py            (needs git with git-http-backend on the host)

Results: build/test-results/vcs.json, serial log in build/test-results/vcs/.
"""
import http.server
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import aurora_env as env  # noqa: E402
import hwimage  # noqa: E402
import qemu_harness  # noqa: E402

ROOT = env.ROOT
OUT = env.RESULTS
WORK = env.BUILD / "vcs-test"
results = []


def check(cond, what):
    results.append({"check": what, "ok": bool(cond)})
    print(("PASS " if cond else "FAIL ") + what, flush=True)
    return cond


def git(*args, cwd=None, env_extra=None, check_rc=True):
    e = dict(os.environ, GIT_CONFIG_NOSYSTEM="1", HOME=str(WORK), GIT_AUTHOR_NAME="Host Tester",
             GIT_AUTHOR_EMAIL="host@example.org", GIT_COMMITTER_NAME="Host Tester",
             GIT_COMMITTER_EMAIL="host@example.org")
    if env_extra:
        e.update(env_extra)
    r = subprocess.run(["git", *args], cwd=cwd, env=e, capture_output=True, text=True)
    if check_rc and r.returncode:
        raise RuntimeError(f"git {' '.join(args)} failed: {r.stderr}")
    return r.stdout


def make_server_repo():
    src = WORK / "seed"
    src.mkdir(parents=True)
    git("init", "-q", "-b", "main", cwd=src)
    big = "".join(f"line {i}: the quick brown fox jumps over the lazy dog\n" for i in range(4000))
    (src / "README").write_text("Aurora VCS test repository\n", newline="\n")
    (src / "big.txt").write_text(big, newline="\n")
    (src / "docs").mkdir()
    (src / "docs" / "guide.md").write_text("# Guide\n\nFirst version.\n", newline="\n")
    (src / "bin.dat").write_bytes(bytes(range(256)) * 64)
    for i, (when, msg) in enumerate([("1700000000 +0000", "initial import"), ("1700000600 +0000", "edit big file"),
                                     ("1700001200 +0000", "more docs")]):
        if i == 1:
            (src / "big.txt").write_text(big.replace("line 2000:", "line 2000 (changed):"), newline="\n")
        if i == 2:
            (src / "docs" / "guide.md").write_text("# Guide\n\nSecond version.\nWith more text.\n", newline="\n")
            (src / "run.sh").write_text("#!/system/bin/sh\necho hi\n", newline="\n")
            git("update-index", "--add", "--chmod=+x", "run.sh", cwd=src, check_rc=False)
        git("add", "-A", cwd=src)
        git("commit", "-q", "-m", msg, cwd=src, env_extra={"GIT_AUTHOR_DATE": when, "GIT_COMMITTER_DATE": when})
    bare = WORK / "srv" / "test.git"
    bare.parent.mkdir(parents=True)
    git("clone", "-q", "--bare", str(src), str(bare))
    git("gc", "-q", "--aggressive", cwd=bare)   # one pack with deltas
    return bare


class Backend(http.server.BaseHTTPRequestHandler):
    root = None
    backend = None
    log_lines = []

    def log_message(self, fmt, *a):
        Backend.log_lines.append(fmt % a)

    def _cgi(self):
        path, _, query = self.path.partition("?")
        n = int(self.headers.get("Content-Length") or 0)
        body = self.rfile.read(n) if n else b""
        e = dict(os.environ, GIT_PROJECT_ROOT=str(Backend.root), GIT_HTTP_EXPORT_ALL="1", PATH_INFO=path,
                 QUERY_STRING=query, REQUEST_METHOD=self.command, CONTENT_TYPE=self.headers.get("Content-Type", ""),
                 CONTENT_LENGTH=str(len(body)), REMOTE_ADDR="127.0.0.1", GIT_CONFIG_NOSYSTEM="1")
        r = subprocess.run([Backend.backend], input=body, env=e, capture_output=True)
        head, _, data = r.stdout.partition(b"\r\n\r\n")
        if not _:
            head, _, data = r.stdout.partition(b"\n\n")
        status = 200
        hdrs = []
        for line in head.decode(errors="replace").splitlines():
            k, _, v = line.partition(":")
            if k.lower() == "status":
                status = int(v.strip().split()[0])
            elif k:
                hdrs.append((k, v.strip()))
        self.send_response(status)
        for k, v in hdrs:
            self.send_header(k, v)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    do_GET = _cgi
    do_POST = _cgi


SCRIPT = """echo @@VCS start
cd /work
export GIT_AUTHOR_NAME=Aurora
export GIT_AUTHOR_EMAIL=aurora@example.org
export GIT_COMMITTER_NAME=Aurora
export GIT_COMMITTER_EMAIL=aurora@example.org
export GIT_AUTHOR_DATE="1762560000 +0000"
export GIT_COMMITTER_DATE="1762560000 +0000"
git clone http://10.0.2.2:{port}/test.git
echo @@VCS clone status=$?
cd test
git log --oneline
echo @@VCS log status=$?
cat docs/guide.md
echo "edited on Aurora" >> README
echo "a file made on Aurora" > aurora.txt
git status
git diff
echo @@VCS diff status=$?
git add README aurora.txt
git diff --cached
git commit -m "Change made on Aurora"
echo @@VCS commit status=$?
git log -n 2
git rev-parse --short HEAD
cd /work
git init fresh
cd fresh
echo one > a.txt
mkdir sub
echo two > sub/b.txt
git add .
git commit -m "first commit on Aurora"
echo three >> a.txt
git add a.txt
git commit -m "second commit on Aurora"
echo @@VCS fresh status=$?
git log --oneline
cd /work
tar -c -f /dev/disk/nvme0 test fresh
echo @@VCS exported status=$?
echo @@VCS done
poweroff
"""


def _force_remove(func, path, exc):
    os.chmod(path, 0o666)  # git makes its objects read-only
    func(path)


def main():
    if WORK.exists():
        shutil.rmtree(WORK, onexc=_force_remove)
    WORK.mkdir(parents=True)
    exec_path = git("--exec-path").strip()
    backend = Path(exec_path) / ("git-http-backend" + env.EXE)
    if not backend.exists():
        sys.exit(f"error: {backend} not found (the host's git has no smart-HTTP backend)")
    bare = make_server_repo()
    Backend.root = bare.parent
    Backend.backend = str(backend)
    srv = http.server.ThreadingHTTPServer(("0.0.0.0", 0), Backend)
    port = srv.server_address[1]
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    disk = WORK / "nvme.img"
    with open(disk, "wb") as f:
        f.truncate(64 << 20)
    img = hwimage.build(WORK / "boot.img", variant="release", autorun_script=SCRIPT.format(port=port))
    g = qemu_harness.Guest(img, memory="1G", name="vcs", keep_dir=OUT / "vcs", network=True,
                           extra=["-drive", f"file={disk},format=raw,if=none,id=nvv",
                                  "-device", "nvme,drive=nvv,serial=AURORAVCS1"])
    t0 = time.time()
    try:
        with g:
            g.wait_for(r"@@VCS done", timeout=900, since=0)
            deadline = time.time() + 60
            while g.proc.poll() is None and time.time() < deadline:
                time.sleep(1)
            s = g.serial()
    except qemu_harness.GuestError as e:
        check(False, f"guest finished the script ({str(e)[:300]})")
        (OUT / "vcs.json").write_text(json.dumps({"ok": False, "results": results}, indent=2))
        return 1
    for step in ("clone", "log", "diff", "commit", "fresh", "exported"):
        m = re.search(rf"@@VCS {step} status=(\d+)", s)
        check(m and m.group(1) == "0", f"guest: git {step} succeeded")
    check("Received" in s and "Checked out 5 files" in s, "guest: clone unpacked the pack and checked out 5 files")
    check(re.search(r"[0-9a-f]{7} more docs", s) and re.search(r"[0-9a-f]{7} initial import", s),
          "guest: git log --oneline shows the server's history")
    check("Second version." in s, "guest: checked-out file has the latest content")
    check("+edited on Aurora" in s and "--- a/README" in s, "guest: git diff shows the README change")
    check("modified:   README" in s and "aurora.txt" in s, "guest: git status lists the change and the new file")
    # Back on the host: the real git checks what the guest wrote.
    ext = WORK / "from-guest"
    ext.mkdir()
    with tarfile.open(disk, "r:") as tf:
        tf.extractall(ext, filter="data")
    for repo in ("test", "fresh"):
        r = subprocess.run(["git", "fsck", "--strict", "--no-dangling"], cwd=ext / repo, capture_output=True, text=True,
                           env=dict(os.environ, GIT_CONFIG_NOSYSTEM="1", HOME=str(WORK)))
        check(r.returncode == 0, f"host: git fsck --strict passes on the guest's '{repo}' repository "
                                 f"{(r.stdout + r.stderr).strip()[:200]}")
    gd = {"cwd": ext / "test"}
    log = git("log", "--format=%an|%ae|%at|%s", **gd).splitlines()
    check(log[:1] == ["Aurora|aurora@example.org|1762560000|Change made on Aurora"] and len(log) == 4,
          f"host: the guest's commit is on top of the cloned history ({log[:2]})")
    show = git("show", "--stat", "--format=", "HEAD", **gd)
    check("README" in show and "aurora.txt" in show, "host: git show HEAD lists README and aurora.txt")
    check(git("show", "HEAD:aurora.txt", **gd) == "a file made on Aurora\n", "host: aurora.txt content as committed")
    # (core.filemode=false: a Windows host cannot represent the exec bit the
    # tar archive carries; the tree's mode is checked separately)
    check(git("-c", "core.filemode=false", "status", "--porcelain", **gd).strip() == "",
          "host: the guest's index matches its work tree")
    check(git("ls-tree", "HEAD", "run.sh", **gd).startswith("100755 "), "host: run.sh kept its executable mode")
    check(git("rev-parse", "HEAD~1", **gd).strip() == git("rev-parse", "main", cwd=bare).strip(),
          "host: the commit's parent is the server's main")
    fl = git("log", "--format=%s", cwd=ext / "fresh").splitlines()
    check(fl == ["second commit on Aurora", "first commit on Aurora"], f"host: fresh repository history ({fl})")
    check(git("show", "HEAD:sub/b.txt", cwd=ext / "fresh") == "two\n", "host: fresh repository subdirectory content")
    ok = all(r["ok"] for r in results)
    (OUT / "vcs.json").write_text(json.dumps({"ok": ok, "seconds": round(time.time() - t0, 1), "results": results,
                                              "http": Backend.log_lines[-20:]}, indent=2))
    print(f"vcs: {sum(r['ok'] for r in results)}/{len(results)} checks passed")
    srv.shutdown()
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
