#!/usr/bin/env python3
"""1.6: fuzz targets for the parsers of untrusted input that 1.6 adds:

  png     image_decode() on PNG data   (user/gui/common/image.c, stb_image 2.30)
  jpeg    image_decode() on JPEG data  (same code, separate corpus)
  otfont  the font loader as text.c drives it: font_sfnt_ok, stb_truetype,
          HarfBuzz face/font/shaping, then glyph checks and rasterization

The approach is 0.9's (tools/fuzz_build.py on roadmap-0.9, D-0.9-11): each
harness has the libFuzzer entry point; with LLVM's clang and libFuzzer it
is built with -fsanitize=fuzzer,address,undefined, otherwise against the
deterministic mutation driver tools/fuzz/harness/driver_main.c (copied
unchanged from 0.9) with ASan and UBSan.

Seeds are generated, not stored: the sample images (tools/mediagen.py),
the host test's JPEG, and subsets of the shipped fonts (DejaVu Sans with
Latin and Arabic, Noto Sans CJK JP with a few kana and kanji) made with
the build's own subsetter. Crashing inputs go to tools/fuzz/findings/<name>/
and, minimized, into tools/fuzz/corpus/<name>/ as regression seeds.

Usage:
  python tools/media_fuzz.py run [--seconds N] [--only NAME...]
  python tools/media_fuzz.py ci                  # replay seeds + regression corpus
Results: build/test-results/media-fuzz.json
"""
import argparse
import json
import os
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import aurora_env as env  # noqa: E402
import fetch_deps  # noqa: E402

ROOT = env.ROOT
FUZZ = ROOT / "tools" / "fuzz"
HARNESS = FUZZ / "harness"
BUILD = env.BUILD / "fuzz-media"
OUT = env.BUILD / "test-results"

TARGETS = {
    "png": ("fuzz_png.c", ["user/gui/common/image.c"], False),
    "jpeg": ("fuzz_jpeg.c", ["user/gui/common/image.c"], False),
    "otfont": ("fuzz_otfont.c", ["user/gui/common/fontcheck.c"], True),  # needs HarfBuzz (C++)
}


def llvm_clang():
    for d in env._WIN_LLVM:
        c = Path(d) / ("clang" + env.EXE)
        if c.exists():
            return str(c)
    return env._find(["clang"], env._WIN_LLVM)


def san_env():
    e = dict(os.environ)
    cc = llvm_clang()
    if cc and env.IS_WINDOWS:
        base = Path(cc).resolve().parent.parent / "lib" / "clang"
        for d in base.glob("*/lib/windows") if base.exists() else []:
            e["PATH"] = str(d) + os.pathsep + e.get("PATH", "")
    return e


def has_libfuzzer(cc):
    BUILD.mkdir(parents=True, exist_ok=True)
    probe = BUILD / "probe.c"
    probe.write_text("#include <stdint.h>\n#include <stddef.h>\n"
                     "int LLVMFuzzerTestOneInput(const uint8_t*d,size_t n){return 0;}\n")
    exe = BUILD / ("probe" + env.EXE)
    if subprocess.run([cc, "-fsanitize=fuzzer,address", str(probe), "-o", str(exe)], capture_output=True).returncode:
        return False
    return subprocess.run([str(exe), "-runs=1"], capture_output=True, env=san_env()).returncode == 0


# MSVC's STL checks that every object agrees on container annotations; the
# libFuzzer runtime is built without them.
WIN_CXX = ["-D_DISABLE_VECTOR_ANNOTATION", "-D_DISABLE_STRING_ANNOTATION"]


def build_one(name, cc, libfuzzer):
    src, extra, needs_hb = TARGETS[name]
    exe = BUILD / (name + env.EXE)
    inc = ["-I", str(ROOT / "user/gui/include"), "-I", str(ROOT / "kernel/include"),
           "-I", str(fetch_deps.file_dir("stb_image")), "-I", str(fetch_deps.file_dir("stb_truetype")),
           "-I", str(fetch_deps.source_dir("harfbuzz") / "src")]
    san = ["-fsanitize=fuzzer,address,undefined"] if libfuzzer else ["-fsanitize=address,undefined"]
    base = ["-g", "-O1", "-DAURORA_HOST=1", "-DAURORA_FUZZ=1", "-fno-omit-frame-pointer", "-w"] + env.host_repro_flags(cc)
    if not libfuzzer:
        san = [s for s in san]
    objs = []
    sources = [HARNESS / src] + [ROOT / e for e in extra]
    if not libfuzzer:
        sources.append(HARNESS / "driver_main.c")
    objdir = BUILD / ("obj-" + name)
    objdir.mkdir(parents=True, exist_ok=True)
    for s in sources:
        o = objdir / (s.stem + ".o")
        r = subprocess.run([cc] + base + san + inc + ["-std=c11", "-c", str(s), "-o", str(o)],
                           capture_output=True, text=True)
        if r.returncode:
            print(f"  BUILD FAIL {name}: {s.name}\n{r.stderr[:2000]}")
            return None
        objs.append(o)
    cxx = None
    if needs_hb:
        cxx = cc.replace("clang.exe", "clang++.exe") if cc.endswith("clang.exe") else cc.replace("clang", "clang++")
        o = BUILD / ("harfbuzz-" + ("lf" if libfuzzer else "drv") + ".o")
        if not o.exists():
            print("  compiling HarfBuzz for the font fuzzer (once)")
            flags = base + san + ["-std=c++17", "-fno-exceptions", "-fno-rtti", "-DHB_TINY"] + \
                (WIN_CXX if env.IS_WINDOWS else [])
            r = subprocess.run([cxx] + flags + ["-c", str(fetch_deps.source_dir("harfbuzz") / "src" / "harfbuzz.cc"),
                                                "-o", str(o)], capture_output=True, text=True)
            if r.returncode:
                print(f"  BUILD FAIL harfbuzz\n{r.stderr[:2000]}")
                return None
        objs.append(o)
    link = [cxx or cc] + san + [str(o) for o in objs] + ["-o", str(exe)]
    r = subprocess.run(link, capture_output=True, text=True)
    if r.returncode:
        print(f"  LINK FAIL {name}\n{r.stdout[:1500]}{r.stderr[:1500]}")
        return None
    print(f"  built {name}")
    return exe


def seeds(name):
    """The generated seed corpus for a target (deterministic)."""
    d = BUILD / "seeds" / name
    if d.exists() and any(d.iterdir()):
        return d
    d.mkdir(parents=True, exist_ok=True)
    import mediagen
    if name in ("png", "jpeg"):
        ext = ".png" if name == "png" else ".jpg"
        for img in mediagen.IMAGES:
            if img.endswith(ext):
                (d / img).write_bytes(mediagen.encoded(img))
        if name == "jpeg":
            w = h = 16
            px = [(x * 16, y * 16, (x + y) * 8) for y in range(h) for x in range(w)]
            (d / "small444.jpg").write_bytes(mediagen.jpeg_encode(w, h, px, quality=50, subsample=False))
            (d / "small420.jpg").write_bytes(mediagen.jpeg_encode(w, h, px, quality=95, subsample=True))
    else:
        import cjkfont
        tool = cjkfont.host_tool()
        dejavu = fetch_deps.source_dir("dejavu") / "ttf"
        cjk = fetch_deps.file_dir("noto_sans_jp") / fetch_deps.FILES["noto_sans_jp"]["name"]
        jobs = [("latin-arabic.ttf", dejavu / "DejaVuSans.ttf",
                 list(range(0x20, 0x7F)) + list(range(0x0621, 0x064B))),
                ("mono.ttf", dejavu / "DejaVuSansMono.ttf", list(range(0x20, 0x7F))),
                ("cjk.otf", cjk, [0x3042, 0x3044, 0x65E5, 0x672C, 0x8A9E, 0x30A2, 0x3001])]
        for fname, font, cps in jobs:
            lst = d / (fname + ".txt")
            lst.write_text("".join(f"{c:X}\n" for c in cps))
            subprocess.run([str(tool), str(font), str(lst), str(d / fname)], check=True, capture_output=True)
            lst.unlink()
    return d


def corpus(name):
    c = FUZZ / "corpus" / name
    return c if c.exists() and any(c.iterdir()) else None


def run(exe, name, seconds, libfuzzer):
    sd = seeds(name)
    work = BUILD / "work" / name
    work.mkdir(parents=True, exist_ok=True)
    findings = FUZZ / "findings" / name
    findings.mkdir(parents=True, exist_ok=True)
    dirs = [str(work), str(sd)] + ([str(corpus(name))] if corpus(name) else [])
    t0 = time.time()
    if libfuzzer:
        cmd = [str(exe)] + dirs + [f"-max_total_time={seconds}", f"-artifact_prefix={findings}{os.sep}",
                                   "-print_final_stats=1", "-max_len=262144", "-rss_limit_mb=2048"]
    else:
        cmd = [str(exe), str(sd), str(findings), str(seconds)]
    r = subprocess.run(cmd, capture_output=True, text=True, env=san_env())
    out = (r.stdout + r.stderr).strip().splitlines()
    execs = next((l for l in reversed(out) if "stat::number_of_executed_units" in l or "driver:" in l), "")
    ok = r.returncode == 0
    if not any(findings.iterdir()):
        findings.rmdir()
    return {"target": name, "result": "pass" if ok else "crash", "seconds": round(time.time() - t0, 1),
            "detail": execs.strip() or (out[-1] if out else ""), "tail": out[-8:] if not ok else []}


def replay(exe, name, libfuzzer):
    dirs = [seeds(name)] + ([corpus(name)] if corpus(name) else [])
    n = sum(1 for d in dirs for _ in d.iterdir())
    ok = True
    for d in dirs:
        cmd = [str(exe), str(d), "-runs=0"] if libfuzzer else [str(exe), str(d), "--replay"]
        r = subprocess.run(cmd, capture_output=True, text=True, env=san_env())
        ok &= r.returncode == 0
    return {"target": name, "result": "pass" if ok else "crash", "detail": f"replayed {n} inputs", "seconds": 0}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cmd", choices=["run", "ci", "build"])
    ap.add_argument("--seconds", type=int, default=60)
    ap.add_argument("--only", nargs="*")
    a = ap.parse_args()
    cc = llvm_clang()
    lf = bool(cc) and has_libfuzzer(cc)
    if not lf:
        cc = env.host_cc()
    print(f"fuzzer: {'libFuzzer' if lf else 'deterministic mutation driver'} ({cc})")
    results = []
    for name in TARGETS:
        if a.only and name not in a.only:
            continue
        exe = build_one(name, cc, lf)
        if not exe:
            results.append({"target": name, "result": "build-fail", "detail": "", "seconds": 0})
            continue
        if a.cmd == "build":
            continue
        res = run(exe, name, a.seconds, lf) if a.cmd == "run" else replay(exe, name, lf)
        res["engine"] = "libFuzzer" if lf else "driver"
        results.append(res)
        print(f"  {name}: {res['result']} ({res['detail']}){' ' + str(res['seconds']) + ' s' if res['seconds'] else ''}")
        for line in res.get("tail", []):
            print("    " + line)
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / f"media-fuzz-{a.cmd}.json").write_text(json.dumps(results, indent=2))
    bad = [r for r in results if r["result"] != "pass"]
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
