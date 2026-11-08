#!/usr/bin/env python3
"""1.6: the CJK font shipped in the image (decision D-1.6-3).

The pinned Noto Sans CJK JP (region-subset OTF, 4.5 MB, ~17,000 glyphs) is
too large to ship whole: every desktop process that draws Japanese text
loads its font file into memory, and the 128 MiB boot must keep working.
This module subsets it at build time with HarfBuzz's own subsetter (the
pinned HarfBuzz, built for the host as build/host-tools/cjksubset) to:

  * CJK punctuation, hiragana, katakana (U+3000-30FF, U+31F0-31FF)
  * the full-width and half-width forms (U+FF01-FF9F, U+FFE0-FFE6)
  * every character of JIS X 0208: its symbols and the 6,355 kanji of
    levels 1 and 2 (enumerated with Python's euc_jp codec)

The result goes into the image as /system/fonts/NotoSansCJKjp-Aurora.otf.
"""
import hashlib
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import aurora_env as env  # noqa: E402
import fetch_deps  # noqa: E402

ROOT = env.ROOT
OUT_NAME = "NotoSansCJKjp-Aurora.otf"


def codepoints():
    cps = set(range(0x3000, 0x3100)) | set(range(0x31F0, 0x3200)) | set(range(0xFF01, 0xFFA0)) | \
        set(range(0xFFE0, 0xFFE7))
    for row in range(0xA1, 0xFF):        # JIS X 0208 rows 1..94 in EUC-JP
        for cell in range(0xA1, 0xFF):
            try:
                ch = bytes([row, cell]).decode("euc_jp")
            except UnicodeDecodeError:
                continue
            if len(ch) == 1:
                cps.add(ord(ch))
    return sorted(c for c in cps if c > 0x7F)


def host_tool() -> Path:
    hb = fetch_deps.source_dir("harfbuzz") / "src"
    src = ROOT / "tools" / "host" / "cjksubset.c"
    tool = env.BUILD / "host-tools" / ("cjksubset" + env.EXE)
    if tool.exists() and tool.stat().st_mtime >= src.stat().st_mtime:
        return tool
    cc = env.require("host-cc", env.host_cc())
    cxx = cc.replace("clang", "clang++") if "clang" in Path(cc).name else cc.replace("gcc", "g++")
    obj = env.BUILD / "host-tools" / "harfbuzz-subset.o"
    obj.parent.mkdir(parents=True, exist_ok=True)
    print("  HOSTCXX harfbuzz-subset (font subsetter)")
    pm = env.host_repro_flags(cc)  # 1.0d path mapping for every compile
    subprocess.run([cxx, "-O1", "-std=c++17", "-fno-exceptions", "-fno-rtti"] + pm + ["-c", str(hb / "harfbuzz-subset.cc"),
                    "-o", str(obj)], check=True)
    cobj = env.BUILD / "host-tools" / "cjksubset.o"
    subprocess.run([cc, "-O1"] + pm + ["-I", str(hb), "-c", str(src), "-o", str(cobj)], check=True)
    subprocess.run([cxx, str(cobj), str(obj), "-o", str(tool)], check=True)
    return tool


def build() -> Path:
    """Returns the subset font, rebuilding it when an input changed."""
    font = fetch_deps.file_dir("noto_sans_jp") / fetch_deps.FILES["noto_sans_jp"]["name"]
    if not font.exists():
        sys.exit("error: Noto Sans CJK JP missing; run tools/fetch_deps.py")
    cps = codepoints()
    listing = "".join(f"{c:X}\n" for c in cps)
    digest = hashlib.sha256((fetch_deps.FILES["noto_sans_jp"]["digest"] + listing +
                             (ROOT / "tools/host/cjksubset.c").read_text()).encode()).hexdigest()
    outdir = env.BUILD / "cjk"
    out = outdir / OUT_NAME
    stamp = outdir / "stamp"
    if out.exists() and stamp.exists() and stamp.read_text() == digest:
        return out
    tool = host_tool()
    outdir.mkdir(parents=True, exist_ok=True)
    lst = outdir / "codepoints.txt"
    lst.write_text(listing)
    r = subprocess.run([str(tool), str(font), str(lst), str(out)], capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"error: font subsetting failed: {r.stdout}{r.stderr}")
    print("  " + r.stdout.strip())
    stamp.write_text(digest)
    return out


def unhinted(src: Path) -> Path:
    """`src` with its TrueType hints dropped and every glyph kept (the
    subsetter with --all), for the initramfs. The desktop rasterizes
    unhinted (stb_truetype ignores the instructions), so the pixels do not
    change; the three DejaVu fonts shrink from 931 to 726 KB compressed.
    Integration of 1.6/1.8: Limine has to load the compressed initramfs
    into the 7 MiB below OVMF's data at 8 MiB in a 128 MiB guest."""
    digest = hashlib.sha256(src.read_bytes() + (ROOT / "tools/host/cjksubset.c").read_bytes()).hexdigest()
    outdir = env.BUILD / "fonts"
    out = outdir / src.name
    stamp = outdir / (src.name + ".stamp")
    if out.exists() and stamp.exists() and stamp.read_text() == digest:
        return out
    tool = host_tool()
    outdir.mkdir(parents=True, exist_ok=True)
    r = subprocess.run([str(tool), str(src), "--all", str(out)], capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"error: dropping the hints of {src.name} failed: {r.stdout}{r.stderr}")
    print(f"  {src.name}: {r.stdout.strip()}")
    stamp.write_text(digest)
    return out


if __name__ == "__main__":
    print(build())
