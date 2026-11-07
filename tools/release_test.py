#!/usr/bin/env python3
"""Checks the release artifacts written by `tools/build.py release` (1.0d).

    python tools/release_test.py [DIR]     # default build/release-artifacts/aurora-<version>

1. Every file is listed in SHA256SUMS with the right digest, and the
   signature verifies against release/allowed_signers (ssh-keygen -Y verify).
2. The tracked files contain no private key, and the public key in release/
   matches allowed_signers.
3. The release notes name the version, the commit and the checksums of
   every image.
4. The QEMU image boots to the desktop under UEFI (pinned OVMF) and under
   SeaBIOS; the USB image boots to the desktop from QEMU's usb-storage
   device behind xHCI, with no other disk (UEFI). QEMU device models only.
5. The source tarball unpacks to the same files the tree tracks.

Results: build/test-results/release.json.
"""
import gzip
import io
import json
import re
import subprocess
import sys
import tarfile
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.stdout.reconfigure(errors="replace")
import aurora_env as env  # noqa: E402
import build  # noqa: E402
import release  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402

OUT = env.BUILD / "test-results"
results = []


def record(name, ok, detail=""):
    results.append({"test": name, "result": "pass" if ok else "fail", "detail": detail})
    print(f"{'PASS' if ok else 'FAIL'}  {name}  {detail}", flush=True)


def boot(name, image, firmware="uefi", usb=False):
    extra = []
    if usb:
        extra = ["-device", "qemu-xhci,id=xhci",
                 "-drive", f"file={image},format=raw,if=none,id=stick,snapshot=on",
                 "-device", "usb-storage,bus=xhci.0,drive=stick,bootindex=0"]
    g = Guest(image, firmware=firmware, name=name, keep_dir=OUT / name, boot_disk=not usb, extra=extra)
    t0 = time.time()
    try:
        g.start()
        g.wait_for(r"AURORA_DESKTOP_READY", timeout=240)
        time.sleep(2)
        ok = g.alive() and "AURORA_PANIC" not in g.serial()
        record(name, ok, f"desktop in {time.time() - t0:.1f} s")
    except GuestError as e:
        record(name, False, str(e).splitlines()[0])
    finally:
        g.stop()


def main():
    d = Path(sys.argv[1]) if len(sys.argv) > 1 else env.BUILD / "release-artifacts" / f"aurora-{build.VERSION}"
    if not (d / "SHA256SUMS").exists():
        sys.exit(f"error: {d}/SHA256SUMS missing; run `make release` first")
    v = build.VERSION
    OUT.mkdir(parents=True, exist_ok=True)

    record("checksums-and-signature", release.verify(d, quiet=True) and (d / "SHA256SUMS.sig").exists(),
           "SHA256SUMS covers every file; signature checked with release/allowed_signers")

    # The check must be able to fail: a SHA256SUMS with one changed digest
    # and the original signature has to be rejected.
    sums_text = (d / "SHA256SUMS").read_text()
    with tempfile.TemporaryDirectory() as td:
        bad = Path(td) / "SHA256SUMS"
        bad.write_text(("0" if sums_text[0] != "0" else "1") + sums_text[1:])
        with open(bad, "rb") as f:
            r = subprocess.run([release.ssh_keygen(), "-Y", "verify", "-f", str(release.ALLOWED), "-I", release.IDENTITY,
                                "-n", release.NAMESPACE, "-s", str(d / "SHA256SUMS.sig")], stdin=f, capture_output=True)
    record("tampered-sums-rejected", r.returncode != 0, "ssh-keygen -Y verify rejects a modified SHA256SUMS")

    tracked = [t for t in subprocess.run(["git", "ls-files", "-z"], cwd=env.ROOT, capture_output=True,
                                         text=True).stdout.split("\0") if t]
    leaks = [t for t in tracked if t and (env.ROOT / t).is_file()
             and b"PRIVATE KEY-----" in (env.ROOT / t).read_bytes() and not t.startswith("tools/release")]
    pub = release.PUBKEY.read_text().split()[:2]
    allowed = release.ALLOWED.read_text().split()
    record("no-private-key-in-tree", not leaks and pub == allowed[2:4],
           f"{len(tracked)} tracked files scanned" + (f"; LEAKED: {leaks}" if leaks else ""))

    notes = (d / "RELEASE-NOTES.md").read_text(encoding="utf-8")
    sums = dict(reversed(line.split("  ", 1)) for line in (d / "SHA256SUMS").read_text().splitlines())
    images = [f"aurora-{v}-qemu.img", f"aurora-{v}-usb.img", f"aurora-{v}-kernel.elf", f"aurora-{v}-src.tar.gz"]
    missing = [n for n in images if n not in sums or sums[n] not in notes]
    commit = re.search(r"commit `([0-9a-f]{40}|unknown)`", notes)
    record("release-notes", f"# Aurora OS {v}" in notes and commit is not None and not missing
           and "## Known issues" in notes and "## Changes" in notes,
           f"commit {commit.group(1)[:12] if commit else '?'}" + (f", missing {missing}" if missing else ""))

    with tarfile.open(fileobj=io.BytesIO(gzip.decompress((d / f"aurora-{v}-src.tar.gz").read_bytes()))) as tf:
        names = sorted(m.name.split("/", 1)[1] for m in tf.getmembers() if m.isfile())
    want = release.source_files()
    record("source-tarball", names == want, f"{len(names)} files" + ("" if names == want else
           f"; differs from git ls-files ({len(set(names) ^ set(want))} names)"))

    boot("release-qemu-uefi", d / f"aurora-{v}-qemu.img")
    boot("release-qemu-bios", d / f"aurora-{v}-qemu.img", firmware="bios")
    boot("release-usb-uefi", d / f"aurora-{v}-usb.img", usb=True)

    (OUT / "release.json").write_text(json.dumps(results, indent=1))
    failed = [r for r in results if r["result"] != "pass"]
    print(f"release: {len(results) - len(failed)}/{len(results)} passed")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
