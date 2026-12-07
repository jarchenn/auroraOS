#!/usr/bin/env python3
"""0.9d: build and run the host-side parser fuzzers.

Each harness links the real portable kernel parser it targets with
libFuzzer (clang's -fsanitize=fuzzer,address,undefined). If the host clang
has no libFuzzer, a deterministic mutation harness is built instead (ASan +
UBSan, same entry point, a fixed-seed mutator) and that choice is recorded
as decision D-0.9-11.

Usage:
  python tools/fuzz_build.py build              # build every fuzzer
  python tools/fuzz_build.py run [--seconds N]  # build, then run each a while
  python tools/fuzz_build.py ci                 # replay the repo corpus only
Crashes are written to tools/fuzz/findings/<name>/ and the minimized input
is added to the corpus (tools/fuzz/corpus/<name>/) as a regression seed.
"""
import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import aurora_env as env  # noqa: E402

ROOT = env.ROOT
FUZZ = ROOT / "tools" / "fuzz"
BUILD = env.BUILD / "fuzz"
HARNESS = FUZZ / "harness"
CORPUS = FUZZ / "corpus"
FINDINGS = FUZZ / "findings"

# name -> (harness source, extra kernel sources, extra defines)
TARGETS = {
    "elf": ("fuzz_elf.c", ["kernel/core/elf.c", "kernel/lib/string.c"], []),
    "pfs": ("fuzz_pfs.c", ["kernel/fs/pfs.c", "kernel/lib/crc32.c", "kernel/lib/string.c"], []),
    # merge with 1.5 (D-1.5-9): the stack now also needs IPv6, fragment
    # reassembly, pf, the TCP option parser and the stack's random source.
    "net": ("fuzz_net.c", ["kernel/net/stack.c", "kernel/net/tcp.c", "kernel/net/proto.c", "kernel/net/proto6.c",
                           "kernel/net/ipv6.c", "kernel/net/frag.c", "kernel/net/pf.c", "kernel/net/tcp_opt.c",
                           "kernel/net/netrand.c", "kernel/lib/string.c", "kernel/lib/crc32.c", "kernel/lib/format.c",
                           "tools/fuzz/harness/net_stubs.c"], ["-DAURORA_FUZZ=1"]),
    "font": ("fuzz_font.c", ["kernel/graphics/font_check.c"], []),
    # 0.8 parsers, added when 0.8 and 0.9 were merged (every parser of
    # untrusted input has a fuzz target from 0.9 on).
    "hid": ("fuzz_hid.c", ["kernel/drivers/hid_parse.c", "kernel/lib/string.c"], []),
    "gpt": ("fuzz_gpt.c", ["kernel/fs/gpt.c", "kernel/lib/crc32.c", "kernel/lib/string.c"], []),
    "fat32": ("fuzz_fat32.c", ["kernel/fs/fat32.c", "kernel/lib/string.c", "kernel/lib/crc32.c"], []),  # 1.7 fat32 uses crc32
    "usbdesc": ("fuzz_usbdesc.c", ["kernel/drivers/usb_desc.c", "kernel/lib/string.c"], []),
    "wav": ("fuzz_wav.c", [], []),
    # merge with 1.7: the FAT32/exFAT/ext2 mount fuzzer of the host tests
    # (tests/host/test_media_fuzz.c, entry media_fuzz_one) as a libFuzzer
    # target; media_stubs.c stands in for the host test runner.
    "media": ("../../../tests/host/test_media_fuzz.c",
              ["kernel/fs/mediafs.c", "kernel/fs/fat32.c", "kernel/fs/exfat.c", "kernel/fs/ext2.c",
               "kernel/fs/path.c", "kernel/lib/string.c", "kernel/lib/crc32.c", "kernel/lib/format.c",
               "tools/fuzz/harness/media_stubs.c"],
              ["-DMEDIA_LIBFUZZER", "-I", "tests/host"]),
    # 2.0a: the DMAR (VT-d remapping reporting) ACPI table parser.
    "dmar": ("fuzz_dmar.c", ["kernel/drivers/dmar.c", "kernel/lib/string.c"], []),
    # 2.3: the update feed parser, SSHSIG verifier and boot-state record
    "feed": ("fuzz_feed.c", ["user/update/feed.c", "user/update/ed25519.c", "kernel/fs/bootstate.c",
                             "kernel/lib/string.c", "kernel/lib/format.c", "kernel/lib/crc32.c"],
             ["-I", str(ROOT / "user/update")]),
    # 2.0b: handle tables, rights tables and handle passing between two tables.
    "handle": ("fuzz_handle.c", ["kernel/core/handle.c"], []),
    # 2.0c: the driver request ring (kernel half) against a hostile driver.
    "drvring": ("fuzz_drvring.c", ["kernel/core/drv_ring.c"], []),
    # 2.1: the Bluetooth host stack's parsers of radio and controller data
    # (one harness, tools/fuzz/harness/fuzz_bt.c, six entry points).
    "bthci": ("fuzz_bt.c", "BT", ["-DBT_TARGET=1"]),
    "btl2cap": ("fuzz_bt.c", "BT", ["-DBT_TARGET=2"]),
    "btatt": ("fuzz_bt.c", "BT", ["-DBT_TARGET=3"]),
    "btsmp": ("fuzz_bt.c", "BT", ["-DBT_TARGET=4"]),
    "btsdp": ("fuzz_bt.c", "BT", ["-DBT_TARGET=5"]),
    "bthid": ("fuzz_bt.c", "BT", ["-DBT_TARGET=6"]),
    # 2.2: Bluetooth audio (AVDTP, AVRCP, the SDP server)
    "btavdtp": ("fuzz_bt.c", "BT", ["-DBT_TARGET=7"]),
    "btavrcp": ("fuzz_bt.c", "BT", ["-DBT_TARGET=8"]),
    "btsdpsrv": ("fuzz_bt.c", "BT", ["-DBT_TARGET=9"]),
}

BT_SOURCES = ["user/bt/hci.c", "user/bt/l2cap.c", "user/bt/att.c", "user/bt/smp.c", "user/bt/sdp.c",
              "user/bt/a2dp.c", "user/bt/avrcp.c", "user/bt/sbc.c",  # 2.2
              "user/bt/hidmap.c", "user/bt/host.c", "user/bt/bond.c", "user/bt/btcrypto.c",
              "kernel/drivers/hid_parse.c", "kernel/lib/string.c"]


def bearssl_objects(cc) -> Path:
    """BearSSL for the fuzz compiler (its own ABI), built once; returns a
    response file listing the objects (Windows command lines are short)."""
    import concurrent.futures
    import fetch_deps
    br = fetch_deps.source_dir("bearssl")
    odir = BUILD / "bearssl"
    odir.mkdir(parents=True, exist_ok=True)
    jobs = [(s, odir / (s.stem + ".o")) for s in sorted((br / "src").rglob("*.c"))]
    todo = [j for j in jobs if (not j[1].exists() or j[1].stat().st_mtime < j[0].stat().st_mtime)
            and not j[1].with_suffix(".failed").exists()]  # x86-intrinsic files: tried once

    def one(j):
        r = subprocess.run([cc, "-O1", "-g", "-w", "-I", str(br / "inc"), "-I", str(br / "src"), "-c", str(j[0]),
                            "-o", str(j[1])], capture_output=True, text=True)
        if r.returncode:
            j[1].with_suffix(".failed").write_text(r.stderr[:2000])
        return r.returncode
    if todo:
        print(f"  BEARSSL (fuzz) compiling {len(todo)} sources")
        with concurrent.futures.ThreadPoolExecutor(max_workers=max(2, (os.cpu_count() or 4) // 2)) as ex:
            list(ex.map(one, todo))
    # An archive, so the linker takes only what the stack uses (a few
    # x86-intrinsic files do not build with the MSVC-targeting clang and are
    # not needed: the stack uses br_aes_ct and br_ec_p256_m31).
    lib = BUILD / "bearssl.lib"
    objs = [o for _, o in jobs if o.exists()]
    if not lib.exists() or any(o.stat().st_mtime > lib.stat().st_mtime for o in objs):
        ar = Path(cc).parent / ("llvm-ar" + env.EXE)
        rsp = BUILD / "bearssl.rsp"
        rsp.write_text("\n".join('"' + str(o).replace("\\", "/") + '"' for o in objs) + "\n")
        if lib.exists():
            lib.unlink()
        subprocess.run([str(ar), "rcs", str(lib), "@" + str(rsp)], check=True)
    return lib

BASE = ["-g", "-O1", "-std=c11", "-DAURORA_HOST=1", "-DAURORA_FUZZ=1",
        '-DAURORA_VERSION="fuzz"', '-DAURORA_BUILD_ID="fuzz"', '-DAURORA_VARIANT="fuzz"',
        "-Wall", "-Wno-unused-function", "-Wno-unused-parameter", "-fno-omit-frame-pointer"]


def clang():
    # Prefer the full LLVM clang (ships libFuzzer on Windows) over the
    # llvm-mingw clang that `make test` uses (ASan only).
    for d in env._WIN_LLVM:
        c = Path(d) / ("clang" + env.EXE)
        if c.exists():
            return str(c)
    return env._find(["clang"], env._WIN_LLVM) or env.host_cc()


def has_libfuzzer(cc) -> bool:
    BUILD.mkdir(parents=True, exist_ok=True)
    probe = BUILD / "probe.c"
    probe.write_text("#include <stdint.h>\n#include <stddef.h>\n"
                     "int LLVMFuzzerTestOneInput(const uint8_t*d,size_t n){return 0;}\n")
    exe = BUILD / ("probe" + env.EXE)
    r = subprocess.run([cc, "-fsanitize=fuzzer,address", str(probe), "-o", str(exe)], capture_output=True)
    if r.returncode != 0:
        return False
    run = subprocess.run([str(exe), "-runs=1"], capture_output=True, env=_san_env())
    return run.returncode == 0


def _san_env():
    """clang on Windows needs the compiler-rt DLL dir on PATH for ASan."""
    e = dict(os.environ)
    cc = clang()
    if cc and env.IS_WINDOWS:
        base = Path(cc).resolve().parent.parent / "lib" / "clang"
        for d in base.glob("*/lib/windows") if base.exists() else []:
            e["PATH"] = str(d) + os.pathsep + e.get("PATH", "")
    return e


def build_one(cc, name, libfuzzer, stb_inc):
    src, extra, defs = TARGETS[name]
    out = BUILD / (name + env.EXE)
    bt = extra == "BT"
    if bt:
        extra = BT_SOURCES
    sources = [str(HARNESS / src)] + [str(ROOT / s) for s in extra]
    san = ["-fsanitize=fuzzer,address,undefined"] if libfuzzer else ["-fsanitize=address,undefined"]
    if not libfuzzer:
        sources.append(str(HARNESS / "driver_main.c"))
    inc = ["-I", str(ROOT / "kernel/include"), "-I", str(ROOT / "kernel")] + stb_inc
    if bt:
        import fetch_deps
        inc += ["-I", str(ROOT / "user/bt"), "-I", str(ROOT / "tests/host"), "-I", str(ROOT / "kernel/include/abi"),
                "-I", str(fetch_deps.source_dir("bearssl") / "inc")]
        sources.append(str(bearssl_objects(cc)))
    cmd = [cc] + BASE + defs + san + inc + sources + ["-o", str(out)]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        print(f"  BUILD FAIL {name}\n{r.stdout}{r.stderr}")
        return None
    print(f"  built {name}")
    return out


def corpus_dir(name):
    d = CORPUS / name
    d.mkdir(parents=True, exist_ok=True)
    if not any(d.iterdir()):
        (d / "seed").write_bytes(b"\0" * 64)  # a trivial seed so the dir is non-empty
    return d


def run_one(exe, name, seconds, libfuzzer):
    cdir = corpus_dir(name)
    fdir = FINDINGS / name
    fdir.mkdir(parents=True, exist_ok=True)
    e = _san_env()
    if libfuzzer:
        cmd = [str(exe), str(cdir), f"-max_total_time={seconds}", f"-artifact_prefix={fdir}{os.sep}",
               "-print_final_stats=1", "-max_len=65536"]
    else:
        cmd = [str(exe), str(cdir), str(fdir), str(seconds)]
    r = subprocess.run(cmd, capture_output=True, text=True, env=e)
    tail = (r.stdout + r.stderr).strip().splitlines()[-6:]
    crashed = r.returncode != 0
    print(f"  {name}: {'CRASH' if crashed else 'ok'} (exit {r.returncode})")
    for l in tail:
        print(f"    {l}")
    return not crashed


def ci_one(exe, name, libfuzzer):
    cdir = corpus_dir(name)
    e = _san_env()
    # Replay every corpus file once; any crash fails CI.
    if libfuzzer:
        r = subprocess.run([str(exe), str(cdir), "-runs=0"], capture_output=True, text=True, env=e)
    else:
        r = subprocess.run([str(exe), str(cdir), "--replay"], capture_output=True, text=True, env=e)
    ok = r.returncode == 0
    print(f"  {name}: {'ok' if ok else 'CRASH'} replaying {sum(1 for _ in cdir.iterdir())} inputs")
    return ok


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cmd", choices=["build", "run", "ci"])
    ap.add_argument("--seconds", type=int, default=60)
    ap.add_argument("--only", nargs="*")
    a = ap.parse_args()
    cc = clang()
    if not cc:
        sys.exit("error: no clang for the fuzzers")
    BUILD.mkdir(parents=True, exist_ok=True)
    import fetch_deps
    stb_inc = ["-I", str(fetch_deps.file_dir("stb_truetype"))]
    libfuzzer = has_libfuzzer(cc)
    print(f"fuzzer: {'libFuzzer' if libfuzzer else 'deterministic mutation harness (no libFuzzer)'} ({cc})")
    names = [n for n in TARGETS if not a.only or n in a.only]
    exes = {}
    for n in names:
        exe = build_one(cc, n, libfuzzer, stb_inc)
        if exe:
            exes[n] = exe
    if a.cmd == "build":
        return 0 if len(exes) == len(names) else 1
    ok = True
    for n, exe in exes.items():
        if a.cmd == "run":
            ok &= run_one(exe, n, a.seconds, libfuzzer)
        else:
            ok &= ci_one(exe, n, libfuzzer)
    ok &= len(exes) == len(names)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
