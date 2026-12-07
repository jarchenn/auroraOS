#!/usr/bin/env python3
"""Release-notes generation (1.0d).

    python tools/release_notes.py [VERSION]     # print the notes for VERSION (default: build.py's)

The notes are assembled from files in the repository, so they are
reproducible: the CHANGELOG.md section for the version, KNOWN-ISSUES.md,
the toolchain that built the images, the checksums and the verification
procedure. `tools/build.py release` writes them as RELEASE-NOTES.md next to
the images.
"""
import re
import subprocess
import sys
import time
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import aurora_env as env  # noqa: E402
import fetch_deps  # noqa: E402

ROOT = env.ROOT


def changelog_section(version: str) -> str:
    text = (ROOT / "CHANGELOG.md").read_text(encoding="utf-8")
    m = re.search(rf"^## \[{re.escape(version)}\][^\n]*\n(.*?)(?=^## \[|\Z)", text, re.M | re.S)
    if not m:
        sys.exit(f"error: CHANGELOG.md has no section for {version}")
    return m.group(1).strip()


def _first_line(cmd):
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
        return (r.stdout or r.stderr).strip().splitlines()[0]
    except Exception:
        return "not found"


def toolchain() -> list:
    """(tool, version) pairs for the tools whose output is in the images."""
    clang = env.clang()
    rows = [
        ("clang", _first_line([clang, "--version"]) if clang else "not found"),
        ("ld.lld", _first_line([env.lld(), "--version"]) if env.lld() else "not found"),
        ("llvm-ar", " ".join(subprocess.run([env.llvm_tool("llvm-ar"), "--version"], capture_output=True,
                                            text=True).stdout.split()[2:5])),
        ("Python", sys.version.split()[0] + f" (zlib {zlib.ZLIB_RUNTIME_VERSION})"),
        ("host C compiler (Limine utility)", _first_line([env.host_cc(), "--version"]) if env.host_cc() else "not found"),
        ("Limine", fetch_deps.LIMINE_VERSION),
    ]
    for name, s in fetch_deps.SOURCES.items():
        if name != "ovmf":
            rows.append((name, s["version"]))
    rows.append(("stb_truetype", fetch_deps.FILES["stb_truetype"]["version"]))
    return rows


def generate(version: str, commit: str, epoch: int, hashes: dict, build_id: str) -> str:
    date = time.strftime("%Y-%m-%d %H:%M:%S UTC", time.gmtime(epoch))
    known = (ROOT / "KNOWN-ISSUES.md").read_text(encoding="utf-8").split("\n", 1)[1].strip()
    lines = [f"# Aurora OS {version}", "",
             f"Built from commit `{commit}` (build ID `{build_id}`), SOURCE_DATE_EPOCH {epoch} ({date}).", "",
             "**Every result for this release comes from QEMU. Nothing has been run on real hardware.**", "",
             "## Files", "",
             "| File | SHA-256 |", "|---|---|"]
    lines += [f"| `{n}` | `{h}` |" for n, h in sorted(hashes.items())]
    lines += ["",
              f"* `aurora-{version}-qemu.img`: raw disk image. `qemu-system-x86_64 -machine pc -m 256M "
              f"-drive file=aurora-{version}-qemu.img,format=raw` (add OVMF for UEFI; see docs/testing.md).",
              f"* `aurora-{version}-usb.img`: the live system with the `install` program. Write it to a USB "
              "stick block for block; boot it, open the Terminal and run `install --list`, then "
              "`install DEVICE`. Untested on real hardware (STATUS.md, 0.8).",
              f"* `aurora-{version}-kernel.elf`: the same kernel with debug information, for panic reports.",
              f"* `aurora-{version}-src.tar.gz`: the source tree. Third-party sources are fetched by "
              "`tools/fetch_deps.py` (pinned, hash-verified).", "",
              "## Verify", "",
              "```",
              "sha256sum -c SHA256SUMS",
              "ssh-keygen -Y verify -f allowed_signers -I release@aurora-os -n aurora-release \\",
              "    -s SHA256SUMS.sig < SHA256SUMS",
              "```", "",
              "`allowed_signers` is `release/allowed_signers` in the source tree. "
              "`python tools/release.py verify DIR` does both checks.", "",
              "## Changes", "", changelog_section(version), "",
              "## Known issues", "", known, "",
              "## Toolchain", "",
              "Rebuilding with these versions reproduces the files byte for byte "
              "(`tools/repro_test.py`; docs/release.md).", "",
              "| Tool | Version |", "|---|---|"]
    lines += [f"| {k} | {v} |" for k, v in toolchain()]
    return "\n".join(lines) + "\n"


if __name__ == "__main__":
    import build  # noqa: E402
    v = sys.argv[1] if len(sys.argv) > 1 else build.VERSION
    sys.stdout.reconfigure(encoding="utf-8")
    print(changelog_section(v))
