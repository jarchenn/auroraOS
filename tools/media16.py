"""1.6 (desktop and media) build pieces, kept out of tools/build.py so the
shared build driver only gains a few calls:

  gui_flags()            include paths for the desktop programs (HarfBuzz, stb_image)
  gui_sources(gen)       generated C sources linked into every desktop program
  gui_cxx_objects(...)   HarfBuzz, compiled as C++ (header-only libc++, D-1.6-1)
  initramfs_files(v)     the CJK font, licences and sample media for /system
  host_test_sources()    portable 1.6 modules for `make test`
"""
import hashlib
import subprocess
import sys
from pathlib import Path

import aurora_env as env
import fetch_deps

ROOT = env.ROOT


def hb_src() -> Path:
    d = fetch_deps.source_dir("harfbuzz")
    if not (d / ".verified").exists():
        sys.exit("error: HarfBuzz sources missing; run tools/fetch_deps.py")
    return d / "src"


def gui_flags():
    # forward slashes: the header paths in the objects' debug information match
    # tools/selfhost/build.mk's on Aurora (1.1)
    return ["-I", hb_src().as_posix(), "-I", fetch_deps.file_dir("stb_image").as_posix()]


def unicode_tables(outdir: Path) -> Path:
    out = outdir / "unicode_tables.c"
    gen = ROOT / "tools" / "gen_unicode.py"
    srcs = [gen] + [fetch_deps.file_dir(n) / ".verified" for n in ("ucd_bidi_class", "ucd_bidi_brackets",
                                                                     "ucd_bidi_mirroring")]
    if not out.exists() or any(p.stat().st_mtime > out.stat().st_mtime for p in srcs):
        outdir.mkdir(parents=True, exist_ok=True)
        subprocess.run([sys.executable, str(gen), str(out)], check=True)
    return out


def gui_sources(gen: Path):
    return [unicode_tables(gen)]


# HarfBuzz configuration (D-1.6-1): HB_TINY keeps the OpenType shaper
# (GSUB/GPOS, the Arabic, Hebrew, Indic, Thai, USE shapers) and drops AAT,
# drawing, colour fonts, variations and thread safety (each desktop program
# is single-threaded).
HB_DEFINES = ["-DHB_TINY"]


def cxx_flags():
    inc = env.libcxx_include()
    if not inc:
        sys.exit("error: libc++ headers not found (needed header-only for HarfBuzz); set AURORA_LIBCXX")
    import userland
    base = userland.target_flags(["-std=c++17", "-fno-exceptions", "-fno-rtti", "-fno-threadsafe-statics", "-w"])
    # -isystem order: Aurora's __config_site, libc++, then the C headers.
    i = base.index("-isystem")
    base[i:i] = ["-isystem", (ROOT / "user" / "gui" / "shape" / "cxx").as_posix(), "-isystem", Path(inc).as_posix()]
    base = [f for f in base if f != "-O2"] + ["-Os"]
    # libc++'s headers live outside the tree: recorded as /libcxx (as build.mk does)
    return base + HB_DEFINES + [f"-ffile-prefix-map={f}=/libcxx" for f in env._path_forms(Path(inc))]


def gui_cxx_objects(objdir: Path, force: bool):
    cxx = env.require("clang++", env.clangxx())
    src = hb_src() / "harfbuzz.cc"
    obj = objdir / "harfbuzz.o"
    flags = cxx_flags()
    stamp = objdir / "harfbuzz.flags"
    # the stamp is compared, not shipped: no checkout or build path in it (1.0d)
    line = env.portable(" ".join(flags)) + (fetch_deps.source_dir("harfbuzz") / ".verified").read_text()
    if force or not obj.exists() or not stamp.exists() or stamp.read_text() != line:
        objdir.mkdir(parents=True, exist_ok=True)
        print("  UCXX harfbuzz.cc (HarfBuzz 15.0.0, HB_TINY)")
        r = subprocess.run([cxx] + flags + ["-c", src.as_posix(), "-o", str(obj)], capture_output=True, text=True)
        if r.returncode != 0:
            sys.exit(f"error: HarfBuzz failed to compile:\n{r.stderr[:4000]}")
        stamp.write_text(line)
    return [obj]


def licence_texts():
    out = {}
    hb = fetch_deps.source_dir("harfbuzz")
    out["system/licenses/harfbuzz-COPYING.txt"] = (hb / "COPYING").read_bytes()
    out["system/licenses/noto-cjk-OFL.txt"] = (fetch_deps.file_dir("noto_cjk_license") / "LICENSE").read_bytes()
    stb = (fetch_deps.file_dir("stb_image") / "stb_image.h").read_text(errors="replace")
    out["system/licenses/stb_image-LICENSE.txt"] = (
        "stb_image.h v2.30 (https://github.com/nothings/stb), used under the public-domain\n"
        "(Unlicense) alternative below:\n\n" + stb[stb.rindex("This software is available under 2 licenses"):]).encode()
    return out


def initramfs_files(variant: str):
    import cjkfont
    import mediagen
    files = {"system/fonts/" + cjkfont.OUT_NAME: cjkfont.build().read_bytes()}
    files.update(licence_texts())
    files.update(mediagen.samples())
    return files


def host_test_sources():
    """Sources (and the include paths they need) added to every host test."""
    return ["-I", str(fetch_deps.file_dir("stb_image")),
            str(ROOT / "user/gui/common/bidi.c"), str(unicode_tables(env.BUILD / "gen-host")),
            str(ROOT / "user/gui/common/image.c"), str(ROOT / "user/gui/common/fontcheck.c")]


def digest(*paths) -> str:
    h = hashlib.sha256()
    for p in paths:
        h.update(Path(p).read_bytes())
    return h.hexdigest()
