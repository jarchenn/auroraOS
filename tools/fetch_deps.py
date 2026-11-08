#!/usr/bin/env python3
"""Download and verify pinned third-party build dependencies.

Only data/binary release assets are fetched; nothing downloaded is executed by
this script. Every asset is verified against a pinned SHA-256 before use.
"""
import hashlib
import io
import shutil
import sys
import tarfile
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
THIRD_PARTY = ROOT / "third_party"

LIMINE_VERSION = "12.9.3"
LIMINE_URL = (
    "https://github.com/limine-bootloader/limine/releases/download/"
    f"v{LIMINE_VERSION}/limine-binary.zip"
)
LIMINE_SHA256 = "1bdbbcda650c5dba9b1eca5833d598137bf11bd6289bc89b6bcc4f8f112fa676"
LIMINE_DIR = THIRD_PARTY / f"limine-{LIMINE_VERSION}"

# Files we actually use from the Limine binary release.
LIMINE_REQUIRED = ["BOOTX64.EFI", "limine-bios.sys", "LICENSE", "limine.c"]


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def fetch(url: str) -> bytes:
    req = urllib.request.Request(url, headers={"User-Agent": "aurora-os-build"})
    with urllib.request.urlopen(req, timeout=60) as resp:
        return resp.read()


def limine_ready() -> bool:
    stamp = LIMINE_DIR / ".verified"
    return stamp.exists() and all((LIMINE_DIR / f).exists() for f in LIMINE_REQUIRED)


def fetch_limine() -> None:
    if limine_ready():
        print(f"limine {LIMINE_VERSION}: already present in {LIMINE_DIR.relative_to(ROOT)}")
        return
    print(f"limine {LIMINE_VERSION}: downloading {LIMINE_URL}")
    try:
        data = fetch(LIMINE_URL)
    except Exception as exc:  # network errors are reported verbatim
        sys.exit(f"error: could not download Limine: {exc}")
    digest = sha256(data)
    if digest != LIMINE_SHA256:
        sys.exit(f"error: Limine SHA-256 mismatch: got {digest}, expected {LIMINE_SHA256}")
    tmp = LIMINE_DIR.with_suffix(".tmp")
    if tmp.exists():
        shutil.rmtree(tmp)
    tmp.mkdir(parents=True)
    with zipfile.ZipFile(io.BytesIO(data)) as zf:
        for info in zf.infolist():
            name = info.filename
            # Reject absolute paths and traversal inside the archive.
            parts = Path(name).parts
            if name.startswith(("/", "\\")) or ".." in parts:
                sys.exit(f"error: unsafe path in Limine archive: {name}")
            if not parts or parts[0] != "limine-binary":
                continue
            rel = Path(*parts[1:]) if len(parts) > 1 else None
            if rel is None or info.is_dir():
                continue
            dest = tmp / rel
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(zf.read(info))
    for f in LIMINE_REQUIRED:
        if not (tmp / f).exists():
            sys.exit(f"error: Limine archive is missing {f}")
    if LIMINE_DIR.exists():
        shutil.rmtree(LIMINE_DIR)
    tmp.rename(LIMINE_DIR)
    (LIMINE_DIR / ".verified").write_text(LIMINE_SHA256 + "\n")
    print(f"limine {LIMINE_VERSION}: verified sha256 {digest}")


# Source archives for the user-space ports (0.6). Each is pinned to the
# digest the project publishes next to the release (newlib: sha512.sum on
# sourceware.org). Archives are only unpacked; their build scripts are never
# run: tools/build.py compiles the selected sources itself.
SOURCES = {
    "newlib": {
        "version": "4.6.0.20260123",
        "url": "https://sourceware.org/pub/newlib/newlib-4.6.0.20260123.tar.gz",
        "algo": "sha512",
        "digest": "ffa16d6465c0b429264c46395fa760fbcf072d3ff86e87330ba1f483efcfe66393ef83b0"
                  "3932759444a0ebeaef94d3ca58a59e91ab7b97b2a6ac6be2e7589657",
        "top": "newlib-4.6.0.20260123",
    },
    # Lua: SHA-256 as listed on https://www.lua.org/ftp/ and /tests/.
    "lua": {
        "version": "5.4.9",
        "url": "https://www.lua.org/ftp/lua-5.4.9.tar.gz",
        "algo": "sha256",
        "digest": "2335b6c582a52654f94612bf10d2f4672805d05329aa6568b1d8cd9e5c6fb8e6",
        "top": "lua-5.4.9",
    },
    "lua-tests": {
        "version": "5.4.9",
        "url": "https://www.lua.org/tests/lua-5.4.9-tests.tar.gz",
        "algo": "sha256",
        "digest": "7d971845f545ffc09fbb3128a86b2c6524161c70d0fdf0154a16e8c00c343fca",
        "top": "lua-5.4.9-tests",
    },
    # BearSSL 0.6 (0.9g TLS). Pinned to the SHA-256 of the release tarball
    # downloaded and inspected on 2026-11-07 (DEPENDENCIES.md; bearssl.org
    # publishes no digest next to the download). Built into user space by
    # tools/userland.py; its own makefiles are never run.
    "bearssl": {
        "version": "0.6",
        "url": "https://bearssl.org/bearssl-0.6.tar.gz",
        "algo": "sha256",
        "digest": "6705bba1714961b41a728dfc5debbe348d2966c117649392f8c8139efc83ff14",
        "top": "bearssl-0.6",
    },
    # DejaVu fonts (0.7): no digest is published next to the release, so the
    # SHA-256 is the one of the archive downloaded and inspected on
    # 2026-11-06 (see DEPENDENCIES.md).
    "dejavu": {
        "version": "2.37",
        "url": "https://github.com/dejavu-fonts/dejavu-fonts/releases/download/version_2_37/"
               "dejavu-fonts-ttf-2.37.tar.bz2",
        "algo": "sha256",
        "digest": "fa9ca4d13871dd122f61258a80d01751d603b4d3ee14095d65453b4e846e17d7",
        "top": "dejavu-fonts-ttf-2.37",
    },
    # 1.1: zlib for tools/native/abt.c (the initramfs compressor, on the
    # host and on Aurora) and Aurora's git client. SHA-256 as published on
    # https://zlib.net/ for zlib-1.3.1.tar.gz; the same zlib version as the
    # Python 3.12.10 that packed initramfs images until 1.0 (D-1.0-3).
    "zlib": {
        "version": "1.3.1",
        "url": "https://zlib.net/fossils/zlib-1.3.1.tar.gz",
        "algo": "sha256",
        "digest": "9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23",
        "top": "zlib-1.3.1",
    },
    # 1.1: GNU make for builds on Aurora. SHA-256 of the release tarball,
    # whose GPG signature (make-4.4.1.tar.gz.sig, key B2508A90102F8AE3B12A0090DEACCAAEDB78137A,
    # Paul D. Smith) was checked with gpgv against gnu-keyring.gpg on 2026-11-08.
    "make": {
        "version": "4.4.1",
        "url": "https://ftp.gnu.org/gnu/make/make-4.4.1.tar.gz",
        "algo": "sha256",
        "digest": "dd16fb1d67bfab79a72f5e8390735c49e3e8e70b4945a15ab1f81ddb78658fb3",
        "top": "make-4.4.1",
    },
    # 0.8c: UEFI firmware for the QEMU suites (not shipped in the image).
    # rust-osdev/ovmf-prebuilt builds the tagged edk2 stable release; the
    # SHA-256 is the digest GitHub publishes for the release asset (checked
    # against the download on 2026-11-07). x64/code.fd + x64/vars.fd are used.
    "ovmf": {
        "version": "edk2-stable202605-r1",
        "url": "https://github.com/rust-osdev/ovmf-prebuilt/releases/download/edk2-stable202605-r1/"
               "edk2-stable202605-r1-bin.tar.xz",
        "algo": "sha256",
        "digest": "8ae4d2d73161cc2335f5675d3b8b6edfa0642301679764a246940488ea3ce20d",
        "top": "edk2-stable202605-r1-bin",
    },
}

# Single files pinned to a commit (0.7). stb has no releases; the commit is
# the last one touching stb_truetype.h (v1.26) and the digest is that of the
# file at that commit, downloaded and inspected on 2026-11-06.
FILES = {
    # CA bundle (0.9g). Mozilla's roots as distributed by the curl project,
    # pinned to a dated snapshot and its SHA-256 (the update path: fetch a
    # newer dated file and repin). Downloaded and inspected on 2026-11-07.
    "cacert": {
        "version": "2025-09-09",
        "url": "https://curl.se/ca/cacert-2025-09-09.pem",
        "algo": "sha256",
        "digest": "f290e6acaf904a4121424ca3ebdd70652780707e28e8af999221786b86bb1975",
        "name": "cacert.pem",
    },
    "stb_truetype": {
        "version": "1.26-6e9f34d",
        "url": "https://raw.githubusercontent.com/nothings/stb/6e9f34d5429cf16790ec43c9bac3f1ee4ad1f760/"
               "stb_truetype.h",
        "algo": "sha256",
        "digest": "ecd30b05e0dd4fea3a13c26810dd9e1992dc379049482c393d5a19e6b5090aab",
        "name": "stb_truetype.h",
    },
}


def file_dir(name: str) -> Path:
    s = FILES[name]
    return THIRD_PARTY / f"{name}-{s['version']}"


def fetch_file(name: str) -> None:
    s = FILES[name]
    dest = file_dir(name)
    stamp = dest / ".verified"
    if stamp.exists() and stamp.read_text().strip() == s["digest"] and (dest / s["name"]).exists():
        print(f"{name} {s['version']}: already present in {dest.relative_to(ROOT)}")
        return
    print(f"{name} {s['version']}: downloading {s['url']}")
    try:
        data = fetch(s["url"])
    except Exception as exc:
        sys.exit(f"error: could not download {name}: {exc}")
    digest = hashlib.new(s["algo"], data).hexdigest()
    if digest != s["digest"]:
        sys.exit(f"error: {name} {s['algo']} mismatch: got {digest}, expected {s['digest']}")
    dest.mkdir(parents=True, exist_ok=True)
    (dest / s["name"]).write_bytes(data)
    stamp.write_text(s["digest"] + "\n")
    print(f"{name} {s['version']}: verified {s['algo']} {digest[:16]}...")


def source_dir(name: str) -> Path:
    s = SOURCES[name]
    return THIRD_PARTY / f"{name}-{s['version']}"


def fetch_source(name: str) -> None:
    s = SOURCES[name]
    dest = source_dir(name)
    stamp = dest / ".verified"
    if stamp.exists() and stamp.read_text().strip() == s["digest"]:
        print(f"{name} {s['version']}: already present in {dest.relative_to(ROOT)}")
        return
    print(f"{name} {s['version']}: downloading {s['url']}")
    try:
        data = fetch(s["url"])
    except Exception as exc:
        sys.exit(f"error: could not download {name}: {exc}")
    digest = hashlib.new(s["algo"], data).hexdigest()
    if digest != s["digest"]:
        sys.exit(f"error: {name} {s['algo']} mismatch: got {digest}, expected {s['digest']}")
    tmp = dest.with_suffix(".tmp")
    if tmp.exists():
        shutil.rmtree(tmp)
    tmp.mkdir(parents=True)
    with tarfile.open(fileobj=io.BytesIO(data), mode="r:*") as tf:
        for m in tf.getmembers():
            parts = Path(m.name).parts
            if m.name.startswith(("/", "\\")) or ".." in parts or not parts or parts[0] != s["top"]:
                sys.exit(f"error: unsafe path in {name} archive: {m.name}")
            if m.issym() or m.islnk():
                continue  # links are not needed and are never followed
            rel = Path(*parts[1:]) if len(parts) > 1 else None
            if rel is None:
                continue
            out = tmp / rel
            if m.isdir():
                out.mkdir(parents=True, exist_ok=True)
            elif m.isfile():
                out.parent.mkdir(parents=True, exist_ok=True)
                out.write_bytes(tf.extractfile(m).read())
    if dest.exists():
        shutil.rmtree(dest)
    tmp.rename(dest)
    stamp.write_text(s["digest"] + "\n")
    print(f"{name} {s['version']}: verified {s['algo']} {digest[:16]}...")


def main() -> int:
    fetch_limine()
    for name in SOURCES:
        fetch_source(name)
    for name in FILES:
        fetch_file(name)
    return 0


if __name__ == "__main__":
    sys.exit(main())
