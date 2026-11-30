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
    # 1.6: HarfBuzz (text shaping). The SHA-256 is the digest GitHub
    # publishes for the release asset (checked against the download on
    # 2026-11-07). Only src/ and the licence are unpacked (the archive's
    # test fonts and docs are not needed).
    "harfbuzz": {
        "version": "15.0.0",
        "url": "https://github.com/harfbuzz/harfbuzz/releases/download/15.0.0/harfbuzz-15.0.0.tar.xz",
        "algo": "sha256",
        "digest": "968536e9abd782f07f7954044c0c4020199fcdd39b41d221ec42d2a3be4a44df",
        "top": "harfbuzz-15.0.0",
        "only": ["src/", "COPYING", "README.md"],
    },
    # 1.4: uACPI, the AML interpreter (D-1.4-1). Release 6.1.1 is tag 6.1.1
    # = commit fd92d3f3bdd614afda47d08ff5fc373c6d1e4c27; the archive is
    # GitHub's tarball of that commit. uACPI publishes no digest, so the
    # SHA-256 is the one of the archive downloaded twice (identical) and
    # inspected on 2026-11-07 (see DEPENDENCIES.md). Only source/ and
    # include/ are compiled, by tools/build.py; nothing in it is run.
    "uacpi": {
        "version": "6.1.1",
        "url": "https://codeload.github.com/uACPI/uACPI/tar.gz/fd92d3f3bdd614afda47d08ff5fc373c6d1e4c27",
        "algo": "sha256",
        "digest": "6fc2f95db32d6a188d9fed9b12450fdc574e66b709d94eafc7bded54aa81a163",
        "top": "uACPI-fd92d3f3bdd614afda47d08ff5fc373c6d1e4c27",
    },
    # 1.5: Dropbear SSH (the dbclient client, with its bundled libtomcrypt
    # and libtommath). SHA-256 as listed in the release directory's
    # SHA256SUM (https://matt.ucc.asn.au/dropbear/releases/SHA256SUM),
    # checked against the download on 2026-11-08. Only selected sources are
    # compiled (tools/dropbear_port.py); its configure script is never run.
    "dropbear": {
        "version": "2026.94",
        "url": "https://matt.ucc.asn.au/dropbear/releases/dropbear-2026.94.tar.bz2",
        "algo": "sha256",
        "digest": "e098034a843699200c8c977a991fff73159735bf795d5f72ef672c41a6b1ae81",
        "top": "dropbear-2026.94",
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
    # 1.6: stb_image (PNG/JPEG decoding) at the last commit touching the
    # file (v2.30); the file's git blob id 9eedabed... matches GitHub's
    # tree for that commit. SHA-256 of the file downloaded on 2026-11-07.
    "stb_image": {
        "version": "2.30-013ac3b",
        "url": "https://raw.githubusercontent.com/nothings/stb/013ac3beddff3dbffafd5177e7972067cd2b5083/"
               "stb_image.h",
        "algo": "sha256",
        "digest": "594c2fe35d49488b4382dbfaec8f98366defca819d916ac95becf3e75f4200b3",
        "name": "stb_image.h",
    },
    # 1.6: Noto Sans CJK JP (region-subset OTF, version 2.004) and its
    # licence (SIL OFL 1.1) at the last commit touching the font; the git
    # blob ids (4af556ab..., d952d62c...) match GitHub's tree for that
    # commit. Subset further at build time (tools/cjkfont.py) before it
    # ships; the full file never goes into the image.
    "noto_sans_jp": {
        "version": "2.004-165c01b",
        "url": "https://raw.githubusercontent.com/notofonts/noto-cjk/165c01b46ea533872e002e0785ff17e44f6d97d8/"
               "Sans/SubsetOTF/JP/NotoSansJP-Regular.otf",
        "algo": "sha256",
        "digest": "dff723ba59d57d136764a04b9b2d03205544f7cd785a711442d6d2d085ac5073",
        "name": "NotoSansJP-Regular.otf",
    },
    "noto_cjk_license": {
        "version": "165c01b",
        "url": "https://raw.githubusercontent.com/notofonts/noto-cjk/165c01b46ea533872e002e0785ff17e44f6d97d8/"
               "LICENSE",
        "algo": "sha256",
        "digest": "6a73f9541c2de74158c0e7cf6b0a58ef774f5a780bf191f2d7ec9cc53efe2bf2",
        "name": "LICENSE",
    },
    # 1.6: Unicode 17.0.0 character data for the bidi algorithm (tables
    # generated at build time by tools/gen_unicode.py) and its conformance
    # test (host tests only). unicode.org publishes no digests: SHA-256 of
    # the files downloaded on 2026-11-07.
    "ucd_bidi_class": {
        "version": "17.0.0",
        "url": "https://www.unicode.org/Public/17.0.0/ucd/extracted/DerivedBidiClass.txt",
        "algo": "sha256",
        "digest": "4867b4b7f0731ed1bfcd34cc6251211ff1542541fce0734b6fbda139ee80b3a4",
        "name": "DerivedBidiClass.txt",
    },
    "ucd_bidi_brackets": {
        "version": "17.0.0",
        "url": "https://www.unicode.org/Public/17.0.0/ucd/BidiBrackets.txt",
        "algo": "sha256",
        "digest": "dadbaf38a0d0246e5b805bf8725cb81b7c621f93d030595635f5ba2c2f179428",
        "name": "BidiBrackets.txt",
    },
    "ucd_bidi_mirroring": {
        "version": "17.0.0",
        "url": "https://www.unicode.org/Public/17.0.0/ucd/BidiMirroring.txt",
        "algo": "sha256",
        "digest": "a2f16fb873ab4fcdf3221cb1a8a85a134ddd6ed03603181823ff5206af3741ce",
        "name": "BidiMirroring.txt",
    },
    "ucd_bidi_test": {
        "version": "17.0.0",
        "url": "https://www.unicode.org/Public/17.0.0/ucd/BidiCharacterTest.txt",
        "algo": "sha256",
        "digest": "a3e6e905ab5afbe318a96df5401d0372a04cd73ef139ab5e3cf0ae241c255488",
        "name": "BidiCharacterTest.txt",
    },
}


# 1.7: test-only Python packages for tools/storage2_test.py: pyfatfs (an
# independent FAT implementation used to read and write sticks "as another
# OS") and its dependencies. Pure-Python wheels, pinned to the SHA-256 that
# PyPI publishes for each file (checked on 2026-11-07). They are only
# unpacked into one directory that the test puts on sys.path; nothing here
# installs or runs them, and they never go into an Aurora image.
WHEELS_VERSION = "1.7"
WHEELS = {
    "pyfatfs-1.1.0": ("https://files.pythonhosted.org/packages/cb/de/feb531b25eb2315aa73a7dba335c253ee0075ff7f55b6fe742fb6d492ade/"
                      "pyfatfs-1.1.0-py3-none-any.whl",
                      "7401fd39d9e92f531b2abea5b5d1d2c19d5461f4ba9ce8819b1ba35aea73c65d"),
    "fs-2.4.16": ("https://files.pythonhosted.org/packages/b9/5c/a3d95dc1ec6cdeb032d789b552ecc76effa3557ea9186e1566df6aac18df/"
                  "fs-2.4.16-py2.py3-none-any.whl",
                  "660064febbccda264ae0b6bace80a8d1be9e089e0a5eb2427b7d517f9a91545c"),
    "appdirs-1.4.4": ("https://files.pythonhosted.org/packages/3b/00/2344469e2084fb287c2e0b57b72910309874c3245463acd6cf5e3db69324/"
                      "appdirs-1.4.4-py2.py3-none-any.whl",
                      "a841dacd6b99318a741b166adb07e19ee71a274450e68237b4650ca1055ab128"),
    "six-1.17.0": ("https://files.pythonhosted.org/packages/b7/ce/149a00dd41f10bc29e5921b496af8b574d8413afcd5e30dfa0ed46c2cc5e/"
                   "six-1.17.0-py2.py3-none-any.whl",
                   "4721f391ed90541fddacab5acf947aa0d3dc7d27b2e1e8eda2be8970586c3274"),
    "setuptools-75.8.0": ("https://files.pythonhosted.org/packages/69/8a/b9dc7678803429e4a3bc9ba462fa3dd9066824d3c607490235c6a796be5a/"
                          "setuptools-75.8.0-py3-none-any.whl",
                          "e3982f444617239225d675215d51f6ba05f845d4eec313da4418fdbb56fb27e3"),
}
WHEELS_DIR = THIRD_PARTY / f"pywheels-{WHEELS_VERSION}"


def fetch_wheels() -> Path:
    stamp = WHEELS_DIR / ".verified"
    want = "\n".join(f"{k} {v[1]}" for k, v in sorted(WHEELS.items())) + "\n"
    if stamp.exists() and stamp.read_text() == want:
        print(f"python test wheels: already present in {WHEELS_DIR.relative_to(ROOT)}")
        return WHEELS_DIR
    tmp = WHEELS_DIR.with_suffix(".tmp")
    if tmp.exists():
        shutil.rmtree(tmp)
    tmp.mkdir(parents=True)
    for name, (url, digest) in sorted(WHEELS.items()):
        print(f"{name}: downloading {url}")
        try:
            data = fetch(url)
        except Exception as exc:
            sys.exit(f"error: could not download {name}: {exc}")
        got = sha256(data)
        if got != digest:
            sys.exit(f"error: {name} SHA-256 mismatch: got {got}, expected {digest}")
        with zipfile.ZipFile(io.BytesIO(data)) as zf:
            for info in zf.infolist():
                parts = Path(info.filename).parts
                if info.filename.startswith(("/", "\\")) or ".." in parts or not parts:
                    sys.exit(f"error: unsafe path in {name}: {info.filename}")
                if info.is_dir():
                    continue
                out = tmp / Path(*parts)
                out.parent.mkdir(parents=True, exist_ok=True)
                out.write_bytes(zf.read(info))
        print(f"{name}: verified sha256 {got[:16]}...")
    if WHEELS_DIR.exists():
        shutil.rmtree(WHEELS_DIR)
    tmp.rename(WHEELS_DIR)
    stamp.write_text(want)
    return WHEELS_DIR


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


PATCHES = ROOT / "tools" / "patches"


def patch_file(name: str):
    """1.4: Aurora's local fixes to a pinned source (tools/patches/<name>-
    <version>.py, a list of exact replacements), or None."""
    s = SOURCES[name]
    f = PATCHES / f"{name}-{s['version']}.py"
    return f if f.exists() else None


def expected_stamp(name: str) -> str:
    s = SOURCES[name]
    f = patch_file(name)
    if not f:
        return s["digest"]
    return s["digest"] + "+patch:" + hashlib.sha256(f.read_bytes()).hexdigest()


def apply_patches(name: str, tree: Path) -> int:
    f = patch_file(name)
    if not f:
        return 0
    ns = {}
    exec(compile(f.read_text(), str(f), "exec"), ns)  # our own file, in the repository
    for rel_path, old, new in ns["PATCHES"]:
        target = tree / rel_path
        text = target.read_text(encoding="utf-8")
        if text.count(old) != 1:
            sys.exit(f"error: {f.name}: the text to replace occurs {text.count(old)} times in {rel_path}")
        target.write_text(text.replace(old, new), encoding="utf-8")
    return len(ns["PATCHES"])


def fetch_source(name: str) -> None:
    s = SOURCES[name]
    dest = source_dir(name)
    stamp = dest / ".verified"
    if stamp.exists() and stamp.read_text().strip() == expected_stamp(name):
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
            if s.get("only") and not any(rel.as_posix().startswith(o) for o in s["only"]):
                continue  # 1.6: unpack only what the build uses
            out = tmp / rel
            if m.isdir():
                out.mkdir(parents=True, exist_ok=True)
            elif m.isfile():
                out.parent.mkdir(parents=True, exist_ok=True)
                out.write_bytes(tf.extractfile(m).read())
    n = apply_patches(name, tmp)
    if dest.exists():
        shutil.rmtree(dest)
    tmp.rename(dest)
    stamp.write_text(expected_stamp(name) + "\n")
    print(f"{name} {s['version']}: verified {s['algo']} {digest[:16]}..." + (f", {n} local fix(es) applied" if n else ""))


# 2.1a: Bluetooth firmware for the MediaTek MT7921 family (the reference
# candidate's RZ608, USB 0e8d:0608), from linux-firmware, pinned to the
# commit of tag 20261019 and to each file's SHA-256 (downloaded and
# inspected on 2026-11-08; DEPENDENCIES.md). LICENCE.mediatek allows
# redistribution for use with MediaTek chipsets. Shipped in the image under
# /system/firmware; the MT7961 "1a" file is the variant some modules report.
LINUX_FIRMWARE_COMMIT = "a2dcb924f0897368b0b4f305cbf9808cdda90ce0"
LINUX_FIRMWARE_URL = ("https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/"
                      "{path}?id=" + LINUX_FIRMWARE_COMMIT)
FIRMWARE = {
    "mediatek/BT_RAM_CODE_MT7961_1_2_hdr.bin":
        ("mediatek/BT_RAM_CODE_MT7961_1_2_hdr.bin",
         "7a440a0f7404c73a2f03d8cc0475ac9f7fdc931b494dce37705e7d578153dbae", 533870),
    "mediatek/BT_RAM_CODE_MT7961_1a_2_hdr.bin":
        ("mediatek/BT_RAM_CODE_MT7961_1a_2_hdr.bin",
         "671d18fd594a73bc4747c1922b17271878c8bb26fa8fd122238e797d52e337e9", 494705),
    "LICENCE.mediatek":
        ("LICENSES/LICENCE.mediatek", "a90d3f66704d85889945fec5525ea77622549da83aced1aac99828383f8f1805", 561),
}
FIRMWARE_DIR = THIRD_PARTY / ("linux-firmware-" + LINUX_FIRMWARE_COMMIT[:12])


def fetch_firmware() -> None:
    for name, (path, digest, size) in FIRMWARE.items():
        dest = FIRMWARE_DIR / name
        if dest.exists() and hashlib.sha256(dest.read_bytes()).hexdigest() == digest:
            continue
        url = LINUX_FIRMWARE_URL.format(path=path)
        print(f"linux-firmware {LINUX_FIRMWARE_COMMIT[:12]}: downloading {path}")
        try:
            data = fetch(url)
        except Exception as exc:
            sys.exit(f"error: could not download {path}: {exc}")
        got = hashlib.sha256(data).hexdigest()
        if got != digest or len(data) != size:
            sys.exit(f"error: {path} SHA-256 mismatch: got {got} ({len(data)} bytes), expected {digest}")
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(data)
    print(f"linux-firmware {LINUX_FIRMWARE_COMMIT[:12]}: {len(FIRMWARE)} files verified in "
          f"{FIRMWARE_DIR.relative_to(ROOT)}")


def firmware_path(name: str):
    """The verified local copy of a pinned firmware file, or None."""
    spec = FIRMWARE.get(name)
    f = FIRMWARE_DIR / name
    if spec and f.exists() and hashlib.sha256(f.read_bytes()).hexdigest() == spec[1]:
        return f
    return None


def firmware_files() -> dict:
    """Verified firmware files present locally, as {path under /system/firmware:
    bytes} (the licence goes to /system/licenses). Missing or altered files are
    left out."""
    out = {}
    for name in FIRMWARE:
        f = firmware_path(name)
        if f:
            out[name if name.endswith(".bin") else "../licenses/linux-firmware-" + name] = f.read_bytes()
    return out


def main() -> int:
    fetch_limine()
    for name in SOURCES:
        fetch_source(name)
    for name in FILES:
        fetch_file(name)
    fetch_wheels()
    fetch_firmware()
    return 0


if __name__ == "__main__":
    sys.exit(main())
