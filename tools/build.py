#!/usr/bin/env python3
"""Aurora OS build driver (Python 3 standard library only).

Usage: python tools/build.py <command> [options]

Commands:
  build [--variant release|test|panic]   build kernel, initramfs and disk image
  run   [--variant V] [--memory M] [--bios]   interactive QEMU
  debug [--variant V]                    QEMU paused with GDB stub on tcp::1234
  test                                   portable host tests
  check [--variant V]                    image and linkage consistency checks
  clean                                  remove build/ output
  dist                                   package source, image and docs
  release [--no-sign] [--key K]          release artifacts (tools/release.py, 1.0d)
"""
import argparse
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import aurora_env as env  # noqa: E402
import fetch_deps  # noqa: E402
import userland  # noqa: E402
import sounds  # noqa: E402
import media16  # noqa: E402  (1.6)

ROOT = env.ROOT
BUILD = env.BUILD
VERSION = "1.0.0-rc2"
# 1.0e: tools/upgrade_test.py builds a second system ("version B") into its
# own AURORA_BUILD_DIR with a tag appended to the version string.
VERSION += os.environ.get("AURORA_VERSION_TAG", "")
# 2.3: the release sequence number the update feed's anti-rollback rule
# compares (major*10000 + minor*100 + patch); test candidates override it.
# shortcut: a pre-release (1.0.0-rc2) gets its final release's number, so rc -> rc or rc -> final
# is not an update to the feed; give pre-releases their own numbers when updates ship to them.
RELEASE = int(os.environ.get("AURORA_UPDATE_RELEASE") or
              (lambda m: int(m[0]) * 10000 + int(m[1]) * 100 + int(m[2]))(VERSION.split("+")[0].split("-")[0].split(".")[:3]))

VARIANTS = {
    "release": [],
    "test": ["-DAURORA_TEST=1", "-DAURORA_LOCKDEP=1", "-DAURORA_HEAP_DEBUG=1", "-DAURORA_UBSAN=1"],
    "panic": ["-DAURORA_TEST=1", "-DAURORA_PANIC_TEST=1"],
    # 0.9d: the syscall fuzzer's kernel: the test build plus coverage. The
    # -DAURORA_FUZZ define also makes init run sysfuzz instead of the desktop
    # (user programs read it too; see tools/build.py user flags).
    "fuzz": ["-DAURORA_TEST=1", "-DAURORA_LOCKDEP=1", "-DAURORA_HEAP_DEBUG=1", "-DAURORA_UBSAN=1",
             "-DAURORA_KCOV=1", "-DAURORA_FUZZ=1"],
}

# 0.9c/0.9d: instrumentation per variant.
# UBSan is broad (a blocklist of the runtimes and the panic path). Coverage
# (trace-pc) is an ALLOWLIST of the system-call-reachable subsystems only:
# the hook reads per-CPU data through GS, which is not set up in early boot
# or during AP start-up, so boot/arch code must never be instrumented (it
# would fault before GS is ready and triple-fault the machine).
UBSAN_FLAGS = ["-fsanitize=undefined", "-fno-sanitize=function,vptr,float-cast-overflow,float-divide-by-zero",
               "-fno-sanitize-recover=unreachable,return",
               # 1.1: check metadata keeps the last 3 path components (kernel/dir/file.c),
               # not the checkout path, so test builds are reproducible across directories
               "-fsanitize-undefined-strip-path-components=-3"]
KCOV_FLAGS = ["-fsanitize-coverage=trace-pc"]
NO_INSTRUMENT = {"kernel/core/ubsan.c", "kernel/core/kcov.c", "kernel/core/harden.c", "kernel/core/panic.c"}
KCOV_FILES = {
    "kernel/core/syscall.c", "kernel/core/process.c", "kernel/core/file.c", "kernel/core/signal.c",
    "kernel/core/pty.c", "kernel/core/local.c", "kernel/core/elf.c", "kernel/core/random.c",
    "kernel/core/clock.c", "kernel/core/oom.c",
    "kernel/fs/vfs.c", "kernel/fs/pfs.c", "kernel/fs/ramfs.c", "kernel/fs/path.c", "kernel/fs/initramfs.c",
    "kernel/net/stack.c", "kernel/net/tcp.c", "kernel/net/proto.c",
    "kernel/memory/uvm.c",
    "kernel/core/devnode.c",  # merge 0.8+0.9: the 0.8 device nodes behind open/read/ioctl
}


def instrument_flags(variant: str, src: Path) -> list:
    r = rel(src).replace("\\", "/")
    if not r.endswith(".c") or r.startswith("build/"):
        return []  # generated code (build/<variant>/gen/assets.c, font data) is not instrumented
    flags = []
    if "-DAURORA_UBSAN=1" in VARIANTS.get(variant, []) and r not in NO_INSTRUMENT:
        flags += UBSAN_FLAGS
    if "-DAURORA_KCOV=1" in VARIANTS.get(variant, []) and r in KCOV_FILES:
        flags += KCOV_FLAGS
    return flags

KERNEL_CFLAGS = [
    "--target=x86_64-unknown-none-elf",
    "-std=c11", "-ffreestanding", "-nostdlibinc", "-fno-builtin-printf",
    "-fstack-protector-strong", "-mstack-protector-guard=global",  # 0.9a
    "-fno-stack-check", "-fno-pic", "-fno-pie",
    "-mno-red-zone", "-mcmodel=kernel", "-mgeneral-regs-only",
    "-mno-mmx", "-mno-sse", "-mno-sse2", "-mno-80387",
    "-fno-omit-frame-pointer", "-fno-strict-aliasing", "-fwrapv",
    "-O2", "-g",
    "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wvla", "-Wshadow",
    "-Werror=implicit-function-declaration", "-Werror=return-type",
    "-Werror=incompatible-pointer-types", "-Werror=int-conversion",
]

# uACPI configuration (shared by the kernel, the glue and the host fuzzers):
# the kernel heap knows block sizes, so frees are unsized; logging is
# pre-formatted by uACPI.
UACPI_DEFINES = ["-DUACPI_DEFAULT_LOG_LEVEL=UACPI_LOG_WARN",
                 # write back and invalidate caches right before SLP_EN (S1-S3)
                 '-DUACPI_ARCH_FLUSH_CPU_CACHE()=__asm__ volatile("wbinvd" ::: "memory")']
# Third-party code: keep -Wall, drop the project's stricter style warnings.
UACPI_CFLAGS = ["-Wno-shadow", "-Wno-sign-compare", "-Wno-missing-field-initializers",
                "-Wno-unused-parameter", "-Wno-implicit-fallthrough"]


# Kernel modules that are hardware independent and compiled into host tests.
HOST_TEST_SOURCES = [
    "kernel/lib/format.c",
    "kernel/lib/string.c",
    "kernel/lib/crc32.c",
    "kernel/lib/inflate.c",
    "kernel/lib/crypto.c",  # 0.9f
    "kernel/graphics/rect.c",
    "kernel/drivers/kbd_decode.c",
    "kernel/drivers/mouse_decode.c",
    "kernel/core/event_queue.c",
    "kernel/fs/path.c",
    "kernel/fs/vfs.c",
    "kernel/fs/ramfs.c",
    "kernel/fs/workfs.c",  # 1.1
    "kernel/fs/initramfs.c",
    "user/gui/apps/terminal/cmdline.c",
    "user/gui/lib/textbuf.c",
    "kernel/memory/heap.c",
    "kernel/memory/physical.c",
    "kernel/core/elf.c",
    "kernel/fs/pfs.c",
    "kernel/net/proto.c",
    "kernel/net/proto6.c",
    "kernel/net/frag.c",
    "kernel/net/tcp_opt.c",
    "kernel/net/pf.c",
    "kernel/drivers/acpi_tables.c",
    "kernel/fs/gpt.c",
    "kernel/fs/fat32.c",
    "kernel/fs/espboot.c",
    "kernel/drivers/hid_parse.c",
    "kernel/drivers/usb_desc.c",    # merge 0.8+0.9
    "kernel/graphics/font_check.c", # 0.9d
    "kernel/lib/aes.c",       # 1.7
    "kernel/lib/argon2.c",
    "kernel/fs/crypt.c",
    "kernel/fs/exfat.c",
    "kernel/fs/ext2.c",
    "kernel/fs/mediafs.c",
    "kernel/fs/media.c",
    "kernel/core/accounts.c",  # 1.3
    "kernel/core/sandbox.c",
    "kernel/core/audit.c",
    "kernel/drivers/dmar.c",        # 2.0a
    "kernel/drivers/iova.c",        # 2.0a
    "kernel/drivers/iopt.c",        # 2.0a
    "kernel/core/aio_ring.c",       # 2.0d
    "kernel/fs/bootstate.c",        # 2.3
    "kernel/core/handle.c",         # 2.0b
    "kernel/core/drv_ring.c",       # 2.0c
    "user/drv/policy.c",            # 2.0c (supervisor policy)
]


def run(cmd, **kw):
    try:
        subprocess.run(cmd, check=True, **kw)
    except FileNotFoundError:
        sys.exit(f"error: cannot execute {cmd[0]}")
    except subprocess.CalledProcessError as exc:
        sys.exit(f"error: command failed ({exc.returncode}): {' '.join(map(str, cmd))}")


def rel(p: Path) -> str:
    try:
        return str(p.relative_to(ROOT))
    except ValueError:
        pass
    # An external AURORA_BUILD_DIR (1.0e) is named as the default build/
    # would be, so object names (and the build log) do not depend on it.
    try:
        return str(Path("build") / p.relative_to(BUILD))
    except ValueError:
        return str(p)


def needs_rebuild(obj: Path, dep: Path, src: Path, extra=()) -> bool:
    if not obj.exists() or not dep.exists():
        return True
    t = obj.stat().st_mtime
    if src.stat().st_mtime > t:
        return True
    for e in extra:
        if Path(e).stat().st_mtime > t:
            return True
    text = dep.read_text(errors="replace").replace("\\\n", " ")
    _, _, deps = text.partition(":")
    for d in deps.split():
        d = d.replace("\\ ", " ")
        p = Path(d)
        if not p.is_absolute():
            p = ROOT / p
        if not p.exists() or p.stat().st_mtime > t:
            return True
    return False


def git_id() -> str:
    # 1.0d: an explicit build ID (tools/repro_test.py, release builds from
    # an exported tree) wins over asking git.
    if os.environ.get("AURORA_BUILD_ID"):
        return os.environ["AURORA_BUILD_ID"]
    try:
        out = subprocess.run(["git", "rev-parse", "--short", "HEAD"], cwd=ROOT,
                             capture_output=True, text=True, timeout=10)
        if out.returncode == 0:
            return out.stdout.strip()
    except Exception:
        pass
    return "local"


# 1.1 (D-1.1-1): every build step that is not a compiler, linker or
# archiver run goes through tools/native/abt.c, which is also what builds
# the image on Aurora itself (tools/selfhost/build.mk).
ZLIB_SOURCES = ["adler32.c", "crc32.c", "deflate.c", "trees.c", "zutil.c", "compress.c"]


def abt_tool() -> Path:
    """The Aurora build tool, compiled with the host C compiler."""
    tool = BUILD / "host-tools" / ("abt" + env.EXE)
    zdir = fetch_deps.source_dir("zlib")
    if not (zdir / ".verified").exists():
        sys.exit("error: zlib sources missing; run `make deps` (tools/fetch_deps.py)")
    srcs = [ROOT / "tools/native/abt.c"] + [zdir / s for s in ZLIB_SOURCES]
    if tool.exists() and all(s.stat().st_mtime <= tool.stat().st_mtime for s in srcs):
        return tool
    cc = env.require("host-cc", env.host_cc())
    tool.parent.mkdir(parents=True, exist_ok=True)
    print(f"  HOSTCC {rel(tool)}")
    run([cc, "-O2", "-std=c11", "-I", str(zdir)] + [str(s) for s in srcs] + ["-o", str(tool)])
    return tool


def abt(*args):
    run([str(abt_tool())] + [str(a) for a in args])


def source_key(root: Path):
    """Sort key for source files: path components compared as strings, the
    same on every host (D-1.1-4; abt ls uses the same order)."""
    return lambda p: p.relative_to(root).as_posix().split("/")


def generate(gen: Path) -> Path:
    gen.mkdir(parents=True, exist_ok=True)
    out = gen / "assets.c"
    srcs = [ROOT / "assets/fonts/spleen-8x16.bdf", ROOT / "assets/fonts/spleen-12x24.bdf",
            ROOT / "tools/native/abt.c"]
    if not out.exists() or any(s.stat().st_mtime > out.stat().st_mtime for s in srcs):
        abt("assets", srcs[0], srcs[1], out)
    return out


def build_kernel(variant: str) -> Path:
    cc = env.require("clang", env.clang())
    ld = env.require("ld.lld", env.lld())
    vdir = BUILD / variant
    objdir = vdir / "obj"
    gen = vdir / "gen"
    asset_c = generate(gen)
    defines = [f'-DAURORA_VERSION="{VERSION}"', f'-DAURORA_BUILD_ID="{git_id()}"',
               f'-DAURORA_VARIANT="{variant}"'] + VARIANTS[variant]
    if os.environ.get("AURORA_TEST_BOOT_PANIC") and variant != "release":
        defines.append("-DAURORA_TEST_BOOT_PANIC=1")  # 2.3: the rollback test's broken candidate
    uacpi = fetch_deps.source_dir("uacpi")
    env.require("uacpi (run make deps)", (uacpi / ".verified").exists() and uacpi)
    # UBSan (0.9c, test builds) writes file names into the object: the
    # source location of every check and, for an anonymous struct, the
    # place it is declared ("struct (unnamed at C:\\...\\devpm.c:11:8)").
    # -ffile-prefix-map reaches neither, so two trees built different test
    # kernels (repro_test after the 0.9 merge). These variants compile from
    # ROOT with tree-relative source and include paths, which clang keeps
    # as given; the other variants are unchanged.
    # The generated font file (in the build directory, which may be outside
    # the tree) is compiled as before, absolute path and all, whichever the
    # build directory, and not instrumented (instrument_flags).
    ubsan = "-DAURORA_UBSAN=1" in VARIANTS[variant]

    def in_tree(path: Path) -> bool:
        try:
            path.relative_to(ROOT)
            return True
        except ValueError:
            return False

    incs = ["-I" + (ROOT / "kernel/include").as_posix(), "-I" + (ROOT / "kernel").as_posix(), "-I" + gen.as_posix(),
            "-I" + (uacpi / "include").as_posix()]
    incs_rel = ["-I" + (p.relative_to(ROOT).as_posix() if in_tree(p) else p.as_posix())
                for p in (ROOT / "kernel/include", ROOT / "kernel", gen, uacpi / "include")]
    key = source_key(ROOT / "kernel")
    sources = sorted((ROOT / "kernel").rglob("*.c"), key=key) + sorted((ROOT / "kernel").rglob("*.S"), key=key)
    sources = [s for s in sources if "host" not in s.relative_to(ROOT).parts] + [asset_c]
    # 1.4: the uACPI AML interpreter (D-1.4-1), pinned in tools/fetch_deps.py.
    third = sorted((uacpi / "source").glob("*.c"), key=source_key(uacpi / "source"))
    sources += third
    objs = []
    stamp = vdir / "flags.txt"
    flagline = env.portable(" ".join(KERNEL_CFLAGS + env.repro_flags() + defines + UACPI_DEFINES + UACPI_CFLAGS + UBSAN_FLAGS
                                     + ["ubsan-relative-tree-sources-2"] + KCOV_FLAGS + sorted(NO_INSTRUMENT)
                                     + sorted(KCOV_FILES))) + " " + env.toolchain_id()
    flags_changed = not stamp.exists() or stamp.read_text() != flagline
    vdir.mkdir(parents=True, exist_ok=True)
    if flags_changed:
        stamp.write_text(flagline)
    for src in sources:
        name = rel(src).replace("\\", "/").replace("/", "_")
        obj = objdir / (name + ".o")
        dep = objdir / (name + ".d")
        objs.append(obj)
        if not flags_changed and not needs_rebuild(obj, dep, src):
            continue
        obj.parent.mkdir(parents=True, exist_ok=True)
        print(f"  CC  {rel(src)}")
        extra = UACPI_CFLAGS if src in third else []
        relmode = ubsan and in_tree(src) and src != asset_c
        run([cc] + KERNEL_CFLAGS + env.repro_flags() + instrument_flags(variant, src) + defines + UACPI_DEFINES + extra
            + (incs_rel if relmode else incs)
            + ["-MMD", "-MF", str(dep), "-c", src.relative_to(ROOT).as_posix() if relmode else src.as_posix(),
               "-o", str(obj)], cwd=ROOT if relmode else None)
    elf = vdir / "kernel.elf"
    script = ROOT / "kernel/linker.ld"
    if (not elf.exists() or any(o.stat().st_mtime > elf.stat().st_mtime for o in objs)
            or script.stat().st_mtime > elf.stat().st_mtime):
        print(f"  LD  {rel(elf)}")
        run([ld, "-nostdlib", "-static", "-z", "max-page-size=0x1000", "-z", "noexecstack",
             "--build-id=none", "--no-undefined", "-T", str(script), "-o", str(elf)] + [str(o) for o in objs])
        if variant != "release":
            compress_debug(elf)
    return elf


def compress_debug(elf: Path):
    """D-INT-10: zlib-compress the .debug_* sections of an instrumented kernel
    (SHF_COMPRESSED, ELFCOMPRESS_ZLIB; LLDB and GDB read them), so three test
    generations fit the installer's ESP (D-INT-3). Done here, not with
    --compress-debug-sections, because the pinned host LLVM (1.1) is built
    without zlib. The release kernel is never touched (selfhost compares it)."""
    import zlib
    d = bytearray(elf.read_bytes())
    shoff, = struct.unpack_from("<Q", d, 0x28)
    shnum, shstrndx = struct.unpack_from("<HH", d, 0x3c)
    sh = [list(struct.unpack_from("<IIQQQQIIQQ", d, shoff + 64 * i)) for i in range(shnum)]
    names = sh[shstrndx][4]
    name = lambda h: d[names + h[0]:d.index(0, names + h[0])].decode()  # noqa: E731
    tail = sorted((h for h in sh[1:] if not h[2] & 2 and h[1] != 8), key=lambda h: h[4])  # not ALLOC, not NOBITS
    start = tail[0][4]
    if any(h[2] & 2 and h[1] != 8 and h[4] + h[5] > start for h in sh[1:]):
        sys.exit(f"error: {rel(elf)}: allocated data after the first non-allocated section")
    out = bytearray(d[:start])
    for h in tail:
        data = bytes(d[h[4]:h[4] + h[5]])
        if name(h).startswith(".debug_") and not h[2] & 0x800:
            data = struct.pack("<IIQQ", 1, 0, len(data), h[8]) + zlib.compress(data, 9)
            h[2] |= 0x800  # SHF_COMPRESSED
            h[8] = 8
        out += bytes(-len(out) % max(h[8], 1))
        h[4], h[5] = len(out), len(data)
        out += data
    out += bytes(-len(out) % 8)
    struct.pack_into("<Q", out, 0x28, len(out))
    for h in sh:
        out += struct.pack("<IIQQQQIIQQ", *h)
    elf.write_bytes(bytes(out))


def compile_obj(cc, flags, src: Path, objdir: Path, force: bool) -> Path:
    name = rel(src).replace("\\", "/").replace("/", "_")
    obj = objdir / (name + ".o")
    dep = objdir / (name + ".d")
    if force or needs_rebuild(obj, dep, src):
        obj.parent.mkdir(parents=True, exist_ok=True)
        print(f"  UCC {rel(src)}")
        run([cc] + flags + ["-MMD", "-MF", str(dep), "-c", src.as_posix(), "-o", str(obj)])
    return obj


def build_user(variant: str) -> dict:
    """Builds every user/bin/*.c program against newlib + Aurora's libc
    layer (tools/userland.py); returns {name: elf_path}."""
    userland.ensure_sysroot()
    so = userland.build_shared()  # 1.2: libc.so before any program (AURORA_DYNAMIC_SYSTEM)
    cc = env.require("clang", env.clang())
    udir = BUILD / variant / "user"
    objdir = udir / "obj"
    uextra = [f'-DAURORA_VERSION="{VERSION}"', f"-DAURORA_RELEASE={RELEASE}"]
    if variant == "fuzz":
        uextra.append("-DAURORA_FUZZ=1")  # 0.9d: init runs sysfuzz instead of the desktop
    flags = userland.target_flags(userland.USER_PROGRAM_FLAGS + uextra)
    stamp = udir / "flags.txt"
    flagline = env.portable(" ".join(flags)) + (userland.SYSROOT / "lib" / "aurora.stamp").read_text()
    force = not stamp.exists() or stamp.read_text() != flagline
    udir.mkdir(parents=True, exist_ok=True)
    stamp.write_text(flagline)
    script = ROOT / "user/linker.ld"
    libs = [userland.SYSROOT / "lib" / n for n in ("crt0.o", "libaurora.a", "libc.a", "libm.a")]
    out = {}
    kflags = flags + ["-DAURORA_HOST=1", "-I", (ROOT / "kernel/include").as_posix(), "-I", (ROOT / "kernel").as_posix(),
                      "-I", (ROOT / "user/bt").as_posix(), "-I", (ROOT / "user/update").as_posix()]
    zdir = fetch_deps.source_dir("zlib")
    zinc = ["-I", zdir.as_posix()]
    for src in sorted((ROOT / "user/bin").glob("*.c")):
        shared = USER_SHARED.get(src.stem)
        zlib = src.stem in USER_ZLIB
        obj = compile_obj(cc, (kflags if shared else flags) + (zinc if zlib else []), src, objdir, force)
        objs = [obj] + [compile_obj(cc, kflags, ROOT / k, objdir, force) for k in (shared or [])]
        if zlib:
            objs += [compile_obj(cc, flags + ["-w"] + zinc, zdir / z, objdir, force) for z in USER_ZLIB_SOURCES]
        elf = udir / src.stem
        deps = objs + [script] + libs
        if not elf.exists() or any(d.stat().st_mtime > elf.stat().st_mtime for d in deps):
            print(f"  ULD {rel(elf)}")
            userland.link_program(objs, elf, script)
        out[src.stem] = elf
    # 2.1: the Bluetooth host-stack service, from the portable library in
    # user/bt plus 0.8e's HID report-descriptor parser (BearSSL is linked
    # into every program by userland.link_program).
    for name, srcs in BT_PROGRAMS.items():
        objs = [compile_obj(cc, kflags + (["-DAURORA_TEST=1"] if variant == "test" else []), ROOT / s, objdir, force)
                for s in srcs]
        elf = udir / name
        deps = objs + [script] + libs
        if not elf.exists() or any(d.stat().st_mtime > elf.stat().st_mtime for d in deps):
            print(f"  ULD {rel(elf)}")
            userland.link_program(objs, elf, script)
        out[name] = elf
    # 2.0c: the driver supervisor and the user-space drivers (user/drv).
    for name, srcs in DRV_PROGRAMS.items():
        objs = [compile_obj(cc, flags + ["-I", str(ROOT / "user/drv")], ROOT / s, objdir, force) for s in srcs]
        elf = udir / name
        deps = objs + [script] + libs
        if not elf.exists() or any(d.stat().st_mtime > elf.stat().st_mtime for d in deps):
            print(f"  ULD {rel(elf)}")
            userland.link_program(objs, elf, script)
        out[name] = elf
    # 1.2: dynamically linked test programs (user/dyn) against /system/lib/libc.so
    if variant == "test":
        for src in sorted((ROOT / "user/dyn").glob("*.c")):
            obj = compile_obj(cc, flags, src, objdir, force)
            elf = udir / src.stem
            if not elf.exists() or any(d.stat().st_mtime > elf.stat().st_mtime for d in [obj, so["libc.so"]]):
                print(f"  DLD {rel(elf)}")
                userland.link_dynamic([obj], elf)
            out[src.stem] = elf
    for name, elf in userland.build_ports(variant).items():
        out[name] = elf
    out.update(build_gui(variant, cc, flags, udir, force))
    return out


# 0.8: user programs that share portable kernel modules (built in
# AURORA_HOST mode against newlib).
USER_SHARED = {
    "install": ["kernel/fs/gpt.c", "kernel/fs/fat32.c", "kernel/fs/espboot.c", "kernel/lib/format.c",
                "kernel/lib/string.c"],
    # 1.5: pfctl parses pf.conf with the kernel's portable parser.
    "pfctl": ["kernel/net/pf.c", "kernel/net/proto.c", "kernel/net/proto6.c", "kernel/lib/format.c",
              "kernel/lib/string.c"],
    "bt": ["user/bt/btclient.c", "user/bt/bondstore.c", "user/bt/bond.c"],  # 2.1f
    "lp": ["user/print/ipp.c"],  # 2.4: IPP printing
    # 2.3: the updater: feed verifier + the 1.0e upgrade path
    "update": ["user/update/feed.c", "user/update/ed25519.c", "kernel/fs/fat32.c", "kernel/fs/espboot.c",
               "kernel/lib/format.c", "kernel/lib/string.c"],
}

# 1.1: user programs linked with zlib (third_party, pinned), compiled with
# the program's flags plus -w. Same lists in tools/selfhost/build.mk.
USER_ZLIB = {"git", "port"}
USER_ZLIB_SOURCES = ["adler32.c", "compress.c", "crc32.c", "deflate.c", "inffast.c", "inflate.c", "inftrees.c",
                     "trees.c", "uncompr.c", "zutil.c"]


def update_files(variant: str) -> dict:
    """2.3: what the updater trusts (D-2.3-4). The release build: the release
    public key only, and the public CA bundle for TLS. Every other variant
    (test builds, never shipped): the public test key and the test CA."""
    import update_keys
    etc = "system/etc/update/"
    if variant == "release":
        return {etc + "trusted.pub": (ROOT / "release/aurora-release-signing.pub").read_bytes(),
                etc + "feed.url": b"https://updates.aurora-os.invalid/stable/feed\n"}
    return {etc + "trusted.pub": update_keys.pub_line(update_keys.public_key(update_keys.SIGNING_SEED)).encode(),
            etc + "ca.pem": update_keys.TEST_CA_PEM.read_bytes(),
            etc + "feed.url": b"https://updates.aurora.test/stable/feed\n"}

# 2.1: the portable Bluetooth library (also built for the host tests and
# the fuzz targets) and the service around it.
BT_LIB = ["user/bt/hci.c", "user/bt/l2cap.c", "user/bt/att.c", "user/bt/smp.c", "user/bt/sdp.c",
          "user/bt/a2dp.c", "user/bt/avrcp.c", "user/bt/sbc.c",  # 2.2
          "user/bt/hidmap.c", "user/bt/host.c", "user/bt/bond.c", "user/bt/btcrypto.c",
          "kernel/drivers/hid_parse.c"]
BT_PROGRAMS = {"btd": ["user/bt/btd.c", "user/bt/btaudio.c", "user/bt/bondstore.c"] + BT_LIB}
# 2.0c: user-space drivers and their supervisor
DRV_PROGRAMS = {"drvsup": ["user/drv/drvsup.c", "user/drv/policy.c", "user/drv/drv.c"],
                "nvmed": ["user/drv/nvmed.c", "user/drv/drv.c"],
                "vnetd": ["user/drv/vnetd.c", "user/drv/drv.c"],
                "evildrv": ["user/drv/evildrv.c", "user/drv/drv.c"]}


# 0.7 desktop: the display server and the apps, all user processes. They
# share the portable drawing code with the kernel (kernel/graphics, built in
# AURORA_HOST mode against newlib) and the generated bitmap fonts.
GUI_SHARED = ["kernel/graphics/rect.c", "kernel/graphics/surface.c", "kernel/graphics/font_check.c",
              "kernel/lib/format.c", "kernel/fs/path.c",
              "kernel/lib/string.c"]
GUI_APPS = ["terminal", "notes", "files", "settings", "welcome", "greeter", "viewer", "a11y", "login",  # greeter: 1.0f developer-guide example; 1.6: viewer, a11y; 1.3: login
            "notify", "search", "calculator", "monitor", "music", "code", "mail", "crashreport", "reader"]  # 2.4


def build_gui(variant: str, cc, base_flags, udir: Path, force: bool) -> dict:
    gdir = udir / "gui"
    objdir = gdir / "obj"
    gen = BUILD / variant / "gen"
    asset_c = generate(gen)
    stb = fetch_deps.file_dir("stb_truetype")
    flags = base_flags + ["-DAURORA_HOST=1", "-DAURORA_GUI=1", "-I", (ROOT / "user/gui/include").as_posix(),
                          "-I", (ROOT / "user/bt").as_posix(),
                          "-I", (ROOT / "kernel/include").as_posix(), "-I", gen.as_posix(), "-I", Path(stb).as_posix()]
    if variant == "test":
        flags.append("-DAURORA_TEST=1")
    stamp = gdir / "flags.txt"
    line = env.portable(" ".join(flags))
    force = force or not stamp.exists() or stamp.read_text() != line
    gdir.mkdir(parents=True, exist_ok=True)
    stamp.write_text(line)

    def objs(paths):
        return [compile_obj(cc, flags, p, objdir, force) for p in paths]

    # 1.6: HarfBuzz, the bidi tables, the image decoder (tools/media16.py).
    flags += media16.gui_flags()
    common = objs([ROOT / p for p in GUI_SHARED] + [asset_c] + sorted((ROOT / "user/gui/common").glob("*.c"))
                  + media16.gui_sources(gen)
                  + [ROOT / "user/bt/btclient.c"])  # 2.1f: Settings page and menu-bar item talk to btd
    common += media16.gui_cxx_objects(objdir, force)
    lib = objs(sorted((ROOT / "user/gui/lib").glob("*.c")))
    script = ROOT / "user/linker.ld"
    libs = [userland.SYSROOT / "lib" / n for n in ("crt0.o", "libaurora.a", "libc.a", "libm.a")]
    progs = {"display": objs(sorted((ROOT / "user/gui/server").glob("*.c"))) + common}
    for app in GUI_APPS:
        progs[app] = objs(sorted((ROOT / "user/gui/apps" / app).glob("*.c"))) + lib + common
    out = {}
    for name, o in progs.items():
        elf = gdir / name
        deps = o + [script] + libs
        if not elf.exists() or any(d.stat().st_mtime > elf.stat().st_mtime for d in deps):
            print(f"  ULD {rel(elf)}")
            userland.link_program(o, elf, script)
        out[name] = elf
    return out


# D-INT-3: the full desktop image needs 256 MiB (was 128 MiB). Limine
# loaded every padded initramfs tried in a 256 MiB UEFI guest, up to 115 MB
# (the most the 127 MiB FAT16 test image holds); the 7 MiB 128 MiB limit is
# gone. What binds first is the installed ESP (ESP_BUDGET below).
INITRAMFS_LIMIT = 115_000_000  # bytes, compressed: measured to load at 256 MiB
MIN_MEMORY = "256M"            # the smallest guest the full desktop is tested in
# install.c makes a 64 MiB ESP; during an upgrade it holds three generations
# (current, fallback, the new one: kernel/fs/espboot.c) of kernel + initramfs,
# plus Limine's files and the menu. 1 MiB is left for FAT metadata and slack.
ESP_BYTES = 64 << 20
ESP_SLACK = 1 << 20


def stripped(variant: str, programs: dict) -> dict:
    """Copies of the programs without symbol tables, for the initramfs
    (integration of 1.6/1.8): Limine loads the compressed initramfs into one
    contiguous block, and in a 128 MiB UEFI guest the largest one OVMF
    leaves is a little over 7 MiB (since D-INT-3 the minimum is 256 MiB;
    stripping still keeps the image small). The symbols stay in build/<variant>/user
    for the host-side tools (tools/aurora_prof.py, LLDB)."""
    strip = env.llvm_tool("llvm-strip")
    sdir = BUILD / variant / "stripped"
    sdir.mkdir(parents=True, exist_ok=True)
    out = {}
    for name, path in programs.items():
        dst = sdir / name
        if not dst.exists() or dst.stat().st_mtime < path.stat().st_mtime:
            run([strip, "--strip-all", "-o", str(dst), str(path)])
        out[name] = dst
    return out


def pinned_binaries() -> dict:
    """1.0c (D-1.0-27): tests/pinned-*/ hold programs built at a freeze and
    never rebuilt. Test images carry them byte for byte under
    /system/bin/pinned-<version>/ (executable: below system/bin/), after
    checking each against its SHA256SUMS; tools/conformance_test.py runs
    them against the build."""
    out = {}
    for d in sorted((ROOT / "tests").glob("pinned-*")):
        for line in (d / "SHA256SUMS").read_text().splitlines():
            digest, name = line.split(None, 1)
            name = name.strip().lstrip("*")
            data = (d / name).read_bytes()
            if hashlib.sha256(data).hexdigest() != digest:
                sys.exit(f"error: {d.name}/{name} does not match its SHA256SUMS entry")
            out[f"system/bin/{d.name}/{name}"] = data
    return out


def symbol_files(variant: str, programs: dict) -> dict:
    """2.4: /system/symbols/<program>.sym for the crash reporter
    (user/gui/apps/crashreport): the code symbols of each program, sorted by
    address, one "hex-offset name" line each (the programs are static PIEs
    linked at 0, so an address minus the load bias is the offset). Made
    from the unstripped ELF files by `abt syms` (llvm-nm before the merge
    with 1.1: build.mk makes the same files on Aurora, D-INT-11)."""
    sdir = BUILD / variant / "symbols"
    sdir.mkdir(parents=True, exist_ok=True)
    out = {}
    for name, path in programs.items():
        dst = sdir / (name + ".sym")
        if not dst.exists() or dst.stat().st_mtime < path.stat().st_mtime:
            abt("syms", path, dst)
        out[f"system/symbols/{name}.sym"] = dst
    return out


def build_initramfs(variant: str, programs: dict) -> Path:
    out = BUILD / variant / "initramfs.img"
    symbols = symbol_files(variant, programs)  # 2.4: before stripping
    gen = BUILD / variant / "gen"
    gen.mkdir(parents=True, exist_ok=True)
    programs = stripped(variant, programs)
    extra = {f"system/bin/{name}": path for name, path in programs.items()}
    extra.update(symbols)
    extra.update(userland.port_files(gen, abt, with_tests=(variant == "test")))
    wav = gen / "test.wav"
    abt("wav", wav)
    extra["system/share/sounds/test.wav"] = wav  # 0.8h
    extra.update(sounds.music_files())  # 2.4: the Music app's sample tunes
    extra.update(update_files(variant))  # 2.3
    # 1.2: the dynamic linker and the shared libc (and, in test images, the
    # deliberately buggy libc of the libc-update test, D-1.2-6)
    so = userland.build_shared()
    extra["system/lib/ld.so"] = so["ld.so"]
    extra["system/lib/libc.so"] = so["libc.so"]
    if variant == "test":
        extra["system/lib/test/libc-bug.so"] = so["libc-bug.so"]
    extra.update(media16.initramfs_files(variant))  # 1.6: CJK font, licences, sample media
    if variant == "test":  # 2.2: a 4-second sound for the Bluetooth audio suite (media keys, link drops)
        extra["system/share/sounds/long.wav"] = sounds.wav_bytes(sounds.test_samples(4.0))
    # 2.1a: MediaTek MT7921 Bluetooth firmware from linux-firmware (pinned
    # and hash-checked by `make deps`; optional: without it the RZ608 path
    # reports "firmware missing" and the firmware-free adapters still work).
    for rel_name, data in fetch_deps.firmware_files().items():
        lic = "../licenses/"
        extra[("system/licenses/" + rel_name[len(lic):]) if rel_name.startswith(lic) else
              ("system/firmware/" + rel_name)] = data
    if variant == "test":
        extra.update(pinned_binaries())  # 1.0c: the binaries pinned at the freeze, unchanged
    # 0.8f: the installer copies Limine's UEFI loader onto the new ESP.
    fetch_deps.fetch_limine()
    extra["system/boot/BOOTX64.EFI"] = fetch_deps.LIMINE_DIR / "BOOTX64.EFI"
    extra["system/licenses/limine-LICENSE.txt"] = fetch_deps.LIMINE_DIR / "LICENSE"
    # 1.4: uACPI is compiled into the kernel (MIT: the notice ships with it)
    extra["system/licenses/uacpi-LICENSE.txt"] = fetch_deps.source_dir("uacpi") / "LICENSE"
    # Contents produced in memory (merge of 1.1 into the integration) go
    # through files in gen/blobs, so abt packs every entry from a file.
    blobs = gen / "blobs"
    blobs.mkdir(exist_ok=True)
    for name, v in list(extra.items()):
        if isinstance(v, (bytes, bytearray)):
            f = blobs / name.replace("/", "_")
            if not f.exists() or f.read_bytes() != v:
                f.write_bytes(v)
            extra[name] = f
    # 0.7: compressed ("AZIP", 64-bit size, zlib stream), inflated by the
    # kernel at boot (kernel/lib/inflate.c). Packed by abt since 1.1.
    lst = BUILD / variant / "initramfs.list"
    lst.write_text("".join(f"{d}={Path(s).as_posix()}\n" for d, s in sorted(extra.items())))
    before = out.read_bytes() if out.exists() else None
    abt("initramfs", out, ROOT / "initramfs", lst)
    size = out.stat().st_size
    # In a 128 MiB UEFI guest Limine found only 7 MiB for the module
    # (D-INT-2), which the merged image outgrew; the minimum is 256 MiB now
    # (D-INT-3), where Limine loaded 115 MB. Over that the build fails.
    if size > INITRAMFS_LIMIT:
        sys.exit(f"error: {rel(out)} is {size} bytes; Limine was measured to load {INITRAMFS_LIMIT} "
                 f"in a {MIN_MEMORY} guest (D-INT-3)")
    if out.read_bytes() != before:
        print(f"  FS  {rel(out)}")
    return out


def limine_tool() -> Path:
    """Build the Limine host utility from the release's own limine.c source."""
    tool = BUILD / "host-tools" / ("limine" + env.EXE)
    src = fetch_deps.LIMINE_DIR / "limine.c"
    if tool.exists() and tool.stat().st_mtime >= src.stat().st_mtime:
        return tool
    cc = env.host_cc()
    if not cc:
        return None
    tool.parent.mkdir(parents=True, exist_ok=True)
    print(f"  HOSTCC {rel(tool)}")
    r = subprocess.run([cc, "-O2", "-std=c99", "-I", str(fetch_deps.LIMINE_DIR), str(src), "-o", str(tool)])
    return tool if r.returncode == 0 else None


def build_image(variant: str, elf: Path, initrd: Path) -> Path:
    fetch_deps.fetch_limine()
    lim = fetch_deps.LIMINE_DIR
    files = {
        "EFI/BOOT/BOOTX64.EFI": lim / "BOOTX64.EFI",
        "boot/limine/limine-bios.sys": lim / "limine-bios.sys",
        "boot/limine/limine.conf": ROOT / "boot/limine.conf",
        "boot/aurora/kernel.elf": elf,
        "boot/aurora/initramfs.img": initrd,
    }
    # D-INT-3: an upgrade must fit three generations into the installed ESP.
    gen = files["boot/aurora/kernel.elf"].stat().st_size + files["boot/aurora/initramfs.img"].stat().st_size
    fixed = sum(v.stat().st_size for k, v in files.items() if not k.startswith("boot/aurora/"))
    if 3 * gen + fixed + ESP_SLACK > ESP_BYTES:
        sys.exit(f"error: kernel + initramfs are {gen} bytes; three generations of them (an upgrade) "
                 f"do not fit the installer's {ESP_BYTES >> 20} MiB ESP (D-INT-3)")
    img = BUILD / variant / "aurora.img"
    print(f"  IMG {rel(img)}")
    lst = BUILD / variant / "image.list"
    lst.write_text("".join(f"{d}={Path(s).as_posix()}\n" for d, s in files.items()))
    abt("mkfat", img, lst)
    tool = limine_tool()
    if tool:
        r = subprocess.run([str(tool), "bios-install", str(img)], capture_output=True, text=True)
        if r.returncode != 0:
            print(f"warning: limine bios-install failed; image is UEFI-only\n{r.stdout}{r.stderr}")
            (BUILD / variant / "bios.txt").write_text("no")
        else:
            (BUILD / variant / "bios.txt").write_text("yes")
    else:
        print("warning: no host C compiler for the limine utility; image is UEFI-only")
        (BUILD / variant / "bios.txt").write_text("no")
    return img


def cmd_build(args):
    for v in (args.variant if isinstance(args.variant, list) else [args.variant]):
        print(f"[{v}]")
        elf = build_kernel(v)
        programs = build_user(v)
        initrd = build_initramfs(v, programs)
        img = build_image(v, elf, initrd)
        if v == "release":
            shutil.copyfile(img, BUILD / "aurora.img")
        print(f"built {rel(img)}")


def vars_copy(dirpath: Path) -> Path:
    _, vars_tmpl = env.ovmf()
    env.require("ovmf", vars_tmpl)
    dst = dirpath / "ovmf-vars.fd"
    shutil.copyfile(vars_tmpl, dst)
    return dst


def host_test_extra(stem):
    """1.4: tests that need uACPI (its object API) link it with the host
    kernel-API stubs of the AML fuzzer."""
    if stem == "test_update":  # 2.3: the feed verifier lives with the updater
        return ["-I" + str(ROOT / "user/update"), str(ROOT / "user/update/feed.c"), str(ROOT / "user/update/ed25519.c")]
    if stem == "test_apps24":  # 2.4: the portable parts of the new apps
        return [str(ROOT / s) for s in ("user/gui/apps/calculator/calc_eval.c", "user/gui/apps/code/syntax.c",
                                        "user/gui/apps/mail/mailproto.c", "user/gui/common/i18n.c",
                                        "user/print/ipp.c")]
    if stem != "test_acpi_power":
        return []
    u = fetch_deps.source_dir("uacpi")
    env.require("uacpi (run make deps)", (u / ".verified").exists() and u)
    return (["-I" + str(u / "include"), "-I" + str(ROOT / "tools/fuzz/harness"),
             "-DUACPI_DEFAULT_LOG_LEVEL=UACPI_LOG_ERROR", "-Wno-unused-parameter", "-Wno-sign-compare",
             "-Wno-missing-field-initializers", "-Wno-implicit-fallthrough",
             str(ROOT / "kernel/drivers/acpi_power.c"), str(ROOT / "tools/fuzz/harness/aml_host_os.c")]
            + [str(x) for x in sorted((u / "source").glob("*.c"))])
def host_bearssl(cc, out: Path) -> list:
    """2.1: BearSSL compiled for the host (the Bluetooth tests use its AES and
    P-256), once, in parallel; no sanitizers (it is not the code under test)."""
    import concurrent.futures
    br = fetch_deps.source_dir("bearssl")
    if not (br / ".verified").exists():
        sys.exit("error: BearSSL sources missing; run `make deps`")
    odir = out / "bearssl"
    odir.mkdir(parents=True, exist_ok=True)
    jobs = []
    for src in sorted((br / "src").rglob("*.c")):
        obj = odir / (src.stem + ".o")
        if not obj.exists() or obj.stat().st_mtime < src.stat().st_mtime:
            jobs.append((src, obj))

    def one(j):
        return subprocess.run([cc, "-O1", "-w", "-std=gnu99", "-I", str(br / "inc"), "-I", str(br / "src"), "-c",
                               str(j[0]), "-o", str(j[1])], capture_output=True).returncode
    if jobs:
        print(f"  BEARSSL (host) compiling {len(jobs)} sources")
        with concurrent.futures.ThreadPoolExecutor(max_workers=max(2, (os.cpu_count() or 4) // 2)) as ex:
            if any(ex.map(one, jobs)):
                sys.exit("error: BearSSL host build failed")
    return [str(o) for o in sorted(odir.glob("*.o"))]


def cmd_test(args):
    cc = env.require("host-cc", env.host_cc())
    out = BUILD / "host-tests"
    out.mkdir(parents=True, exist_ok=True)
    tests = sorted((ROOT / "tests/host").glob("test_*.c"))
    only = os.environ.get("AURORA_HOST_TEST_ONLY")  # e.g. "bt": just the suites whose name contains it
    if only:
        tests = [t for t in tests if only in t.stem]
    common = [str(ROOT / s) for s in HOST_TEST_SOURCES] + media16.host_test_sources()  # 1.6
    flags = ["-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-parameter", "-DAURORA_HOST=1",
             '-DAURORA_VERSION="host"', '-DAURORA_BUILD_ID="host"', '-DAURORA_VARIANT="host"',
             "-I" + str(ROOT / "kernel/include"), "-I" + str(ROOT / "kernel"), "-I" + str(ROOT / "tests/host"),
             "-I" + str(ROOT / "user/gui/include"),
             "-I" + str(ROOT / "kernel/include/abi")]  # 2.0d: <aurora_abi.h> for user/libc/include/aurora_aio.h
    san = ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-fno-omit-frame-pointer"]
    probe = out / "probe.c"
    probe.write_text("int main(void){return 0;}\n")
    use_san = subprocess.run([cc] + san + [str(probe), "-o", str(out / ("probe" + env.EXE))],
                             capture_output=True).returncode == 0
    print(f"host compiler: {cc}  sanitizers: {'address,undefined' if use_san else 'unavailable'}")
    failed = 0
    bt_extra = None
    for t in tests:
        exe = out / (t.stem + env.EXE)
        extra = []
        if t.stem.startswith("test_bt"):  # 2.1: the Bluetooth library and BearSSL
            if bt_extra is None:
                # BearSSL's ~280 objects go through a response file (Windows
                # limits a command line to 32 KiB).
                rsp = out / "bearssl.rsp"
                rsp.write_text("\n".join('"' + o.replace("\\", "/") + '"' for o in host_bearssl(cc, out)) + "\n")
                bt_extra = [str(ROOT / s) for s in BT_LIB if s not in HOST_TEST_SOURCES] + ["@" + str(rsp)]
            extra = ["-I" + str(ROOT / "user/bt"), "-I" + str(fetch_deps.source_dir("bearssl") / "inc")] + bt_extra
        cmd = [cc] + flags + (san if use_san else []) + [str(t), str(ROOT / "tests/host/harness.c")] + common + extra
        cmd += host_test_extra(t.stem) + ["-pthread", "-o", str(exe)]  # -pthread: 2.0d two-thread ring test
        r = subprocess.run(cmd)
        if r.returncode != 0:
            print(f"FAIL (compile) {t.stem}")
            failed += 1
            continue
        r = subprocess.run([str(exe)])
        if r.returncode != 0:
            print(f"FAIL {t.stem} (exit {r.returncode})")
            failed += 1
    # 1.0f: docs/syscalls.md is generated from the ABI header; stale = failure.
    tests.append("syscall-reference")
    if subprocess.run([sys.executable, str(ROOT / "tools/gen_syscall_ref.py"), "--check"]).returncode != 0:
        print("FAIL syscall-reference")
        failed += 1
    # 1.0b: every line of the frozen 1.0 interface tables still holds.
    tests.append("abi-freeze")
    if subprocess.run([sys.executable, str(ROOT / "tools/abi_freeze.py"), "--check"]).returncode != 0:
        print("FAIL abi-freeze")
        failed += 1
    print(f"host tests: {len(tests) - failed}/{len(tests)} passed")
    sys.exit(1 if failed else 0)


def parse_elf(path: Path):
    data = path.read_bytes()
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        raise ValueError("not a little-endian ELF64 file")
    (e_type, e_machine, _, e_entry, e_phoff, e_shoff, _, _, e_phentsize, e_phnum,
     e_shentsize, e_shnum, e_shstrndx) = struct.unpack_from("<HHIQQQIHHHHHH", data, 16)
    phdrs = []
    for i in range(e_phnum):
        p_type, p_flags, p_off, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = \
            struct.unpack_from("<IIQQQQQQ", data, e_phoff + i * e_phentsize)
        phdrs.append(dict(type=p_type, flags=p_flags, vaddr=p_vaddr, filesz=p_filesz, memsz=p_memsz, align=p_align))
    shdrs = []
    for i in range(e_shnum):
        shdrs.append(struct.unpack_from("<IIQQQQIIQQ", data, e_shoff + i * e_shentsize))
    strtab = shdrs[e_shstrndx]
    names = []
    for sh in shdrs:
        off = strtab[4] + sh[0]
        end = data.index(b"\0", off)
        names.append(data[off:end].decode())
    return dict(type=e_type, machine=e_machine, entry=e_entry, phdrs=phdrs, sections=names, data=data, shdrs=shdrs)


def pie_relocs_ok(u) -> bool:
    """Every relocation in .rela.dyn is R_X86_64_RELATIVE (type 8) or NONE."""
    data = u["data"]
    for sh in u["shdrs"]:
        if sh[1] == 4:  # SHT_RELA
            off, size = sh[4], sh[5]
            for i in range(0, size, 24):
                info = struct.unpack_from("<Q", data, off + i + 8)[0]
                if (info & 0xffffffff) not in (0, 8):
                    return False
        if sh[1] == 9:  # SHT_REL: never emitted for x86-64
            return False
    return True


def stac_clac_outside_helpers(elf_path: Path):
    """Disassembles the kernel; returns (list of functions outside the
    uaccess helpers that contain STAC/CLAC, total count)."""
    objdump = env._find(["llvm-objdump"], env._WIN_LLVM)
    if not objdump:
        return ["llvm-objdump not found"], 0
    out = subprocess.run([objdump, "-d", "--no-show-raw-insn", str(elf_path)], capture_output=True, text=True).stdout
    func, outside, total = "?", [], 0
    for line in out.splitlines():
        if line.endswith(">:"):
            func = line[line.find("<") + 1:-2]
        parts = line.split()
        if len(parts) >= 2 and parts[1] in ("stac", "clac"):
            total += 1
            if not func.startswith("uaccess_"):
                outside.append(func)
    return sorted(set(outside)), total


def cmd_check(args):
    variants = [args.variant] if args.variant else ["release"]
    ok = True

    def check(cond, msg):
        nonlocal ok
        print(("  ok    " if cond else "  FAIL  ") + msg)
        ok &= bool(cond)

    for v in variants:
        elf_path = BUILD / v / "kernel.elf"
        img_path = BUILD / v / "aurora.img"
        if not elf_path.exists():
            sys.exit(f"error: {rel(elf_path)} missing; run 'make' first")
        e = parse_elf(elf_path)
        print(f"[{v}] {rel(elf_path)}")
        check(e["type"] == 2, "ELF type is EXEC (non-PIE)")
        check(e["machine"] == 62, "ELF machine is x86-64")
        check(e["entry"] >= 0xFFFFFFFF80000000, f"entry point in higher half (0x{e['entry']:x})")
        types = [p["type"] for p in e["phdrs"]]
        check(3 not in types, "no PT_INTERP")
        check(2 not in types, "no PT_DYNAMIC")
        for p in e["phdrs"]:
            if p["type"] == 1:
                w, x = bool(p["flags"] & 2), bool(p["flags"] & 1)
                check(not (w and x), f"PT_LOAD at 0x{p['vaddr']:x} is not both writable and executable")
                check(p["vaddr"] % 4096 == 0, f"PT_LOAD at 0x{p['vaddr']:x} is page aligned")
        check(".limine_requests" in e["sections"], "has .limine_requests section")
        for bad in (".interp", ".dynamic", ".got.plt", ".plt"):
            check(bad not in e["sections"], f"no {bad} section")
        data = e["data"]
        for magic, what in ((struct.pack("<QQ", 0xf9562b2d5c95a6c8, 0x6a7b384944536bdc), "base revision tag"),
                            (struct.pack("<QQQQ", 0xf6b8f4b39de7d1ae, 0xfab91a6940fcb9cf, 0x785c6ed015d3e316, 0x181e920a7852b9d9), "requests start marker"),
                            (struct.pack("<QQ", 0xadc0e0531bb10d03, 0x9572709f31764c62), "requests end marker")):
            check(magic in data, f"contains Limine {what}")
        # Undefined symbols: lld was run with --no-undefined; check symtab anyway.
        undefined = 0
        for idx, sh in enumerate(e["shdrs"]):
            if sh[1] == 2:  # SHT_SYMTAB
                off, size, entsize = sh[4], sh[5], sh[9]
                for i in range(1, size // entsize):
                    st_name, st_info, st_other, st_shndx, st_value, st_size = struct.unpack_from("<IBBHQQ", data, off + i * entsize)
                    if st_shndx == 0 and (st_info >> 4) != 0:
                        undefined += 1
        check(undefined == 0, "no undefined global symbols")
        if img_path.exists():
            img = img_path.read_bytes()
            check(img[510:512] == b"\x55\xaa", "disk image has MBR signature")
            check(img[446 + 4] == 0xEF, "partition 1 type is EFI System (0xEF)")
            start = struct.unpack_from("<I", img, 446 + 8)[0]
            check(img[start * 512 + 54:start * 512 + 62] == b"FAT16   ", "partition contains FAT16")
            check(elf_path.read_bytes() in img, "image contains the current kernel.elf")
        else:
            check(False, f"{rel(img_path)} exists")
        # 0.6: every user program is a static non-PIE executable with W^X
        # segments and (when it has thread-local data) one PT_TLS header.
        progs = sorted(p for d in (BUILD / v / "user", BUILD / v / "user" / "gui") if d.exists()
                       for p in d.iterdir() if p.is_file() and p.suffix == "")
        # 0.9b: static PIE (ET_DYN linked at 0, PT_DYNAMIC with RELATIVE
        # relocations only), no PT_INTERP, W^X, non-executable PT_GNU_STACK.
        bad = []
        for p in progs:
            u = parse_elf(p)
            types = [ph["type"] for ph in u["phdrs"]]
            wx = any(ph["type"] == 1 and (ph["flags"] & 2) and (ph["flags"] & 1) for ph in u["phdrs"])
            xstack = any(ph["type"] == 0x6474E551 and (ph["flags"] & 1) for ph in u["phdrs"])
            nostack = 0x6474E551 not in types
            if (u["type"] != 3 or 3 in types or wx or xstack or nostack or types.count(7) > 1
                    or not pie_relocs_ok(u)):
                bad.append(p.name)
        check(len(progs) >= 40 and not bad,
              f"{len(progs)} user programs: static PIE (ET_DYN at 0, RELATIVE relocations only), no PT_INTERP, "
              "W^X, non-executable stack" + (f" (bad: {', '.join(bad)})" if bad else ""))
        # 0.9a: STAC/CLAC only inside the uaccess_* helpers (SMAP).
        outside, total = stac_clac_outside_helpers(elf_path)
        check(total > 0 and not outside,
              f"STAC/CLAC: {total} instructions, all inside uaccess_* helpers"
              + (f" (outside: {', '.join(outside[:5])})" if outside else ""))
        check(b"__stack_chk_guard" in e["data"], "kernel built with the stack protector (__stack_chk_guard)")
    sys.exit(0 if ok else 1)


def cmd_clean(args):
    # 1.1: the toolchains (tools/toolchain.py: host-llvm, aurora-llvm) take
    # an hour to rebuild and are kept; `rm -rf build` removes them too.
    keep = {"host-llvm", "toolchain"}
    if BUILD.exists():
        for p in BUILD.iterdir():
            if p.name in keep:
                continue
            if p.is_dir():
                shutil.rmtree(p)
            else:
                p.unlink()
    print("removed build/ (kept the toolchains: " + ", ".join(sorted(keep)) + ")")


def cmd_dist(args):
    args.variant = ["release"]
    cmd_build(args)
    dist = BUILD / "dist"
    dist.mkdir(parents=True, exist_ok=True)
    out = dist / f"aurora-os-{VERSION}.zip"
    skip_dirs = {"build", "third_party", ".git", "__pycache__", ".claude"}
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as zf:
        for p in sorted(ROOT.rglob("*")):
            r = p.relative_to(ROOT)
            if any(part in skip_dirs for part in r.parts) or not p.is_file():
                continue
            zf.write(p, f"aurora-os-{VERSION}/{r.as_posix()}")
        zf.write(BUILD / "aurora.img", f"aurora-os-{VERSION}/image/aurora.img")
        zf.write(BUILD / "release" / "kernel.elf", f"aurora-os-{VERSION}/image/kernel.elf")
        lic = fetch_deps.LIMINE_DIR / "LICENSE"
        zf.write(lic, f"aurora-os-{VERSION}/image/LIMINE-LICENSE.txt")
        for shot in sorted((ROOT / "docs" / "screenshots").glob("*.png")) if (ROOT / "docs" / "screenshots").exists() else []:
            pass  # already included via the source walk
    print(f"wrote {rel(out)} ({out.stat().st_size // 1024} KiB)")


HELP = """Aurora OS - make targets
  make              build the bootable release image (build/aurora.img)
  make run          interactive QEMU (UEFI/OVMF); MEM=512M changes guest RAM
  make run-bios     interactive QEMU with SeaBIOS
  make debug        QEMU paused with a GDB stub on tcp::1234
  make test         portable host tests (ASan/UBSan when the host compiler has them)
  make smoke        real-guest boot tests: 128/256/512 MiB UEFI, BIOS, panic diagnostic
  make integration  real-guest input / window / file / process tests via QMP (test build)
  make storage      persistent /home: reboot, power loss, crash-consistency stress
  make network      DHCP, ping, DNS, UDP, TCP and HTTP against host-side test servers
  make posix        0.6 POSIX userland acceptance tests (pipelines, signals, fork, Lua test suite)
  make desktop      0.7 desktop acceptance tests (golden screenshots, resize, dialogs, clipboard, keymaps)
  make hardware     0.8 drivers in QEMU (OVMF, pstore, netlog, HPET, NVMe/AHCI/GPT, e1000e, HDA, USB, installer)
  make observability  1.8 tracing, NMI profiler, GDB stub, crash dumps (LLDB on the host)
  make soak         4-minute random input + idle soak test
  make soak-long    1.0h: the release soak at -smp 4 (HOURS=6; HOURS=72 is the 1.0 requirement)
  make conformance  1.0c: frozen ABI tables, every system call and protocol message, pinned 1.0 binaries
  make check        image and linkage consistency checks
  make clean        remove build/ only
  make dist         package source, image and documentation (build/dist/)
  make release      1.0d: QEMU + USB images, SHA256SUMS, signature, notes (build/release-artifacts/)
  make release-test 1.0d: verify the release artifacts and boot both images
  make repro        1.0d: two clean builds in different directories must be byte-identical
  make perf         1.0g: QEMU performance baseline (tools/perf_test.py)

Requires: Python 3.8+, clang + ld.lld (LLVM >= 15), GNU make, qemu-system-x86_64,
OVMF/edk2 firmware (bundled with QEMU on Windows), a host C compiler with libc for
'make test', and network access once to fetch the pinned Limine release.
Without make: python tools/build.py <build|run|debug|test|check|clean|dist>."""


def main():
    if len(sys.argv) > 1 and sys.argv[1] == "help":
        print(HELP)
        return
    ap = argparse.ArgumentParser(description="Aurora OS build driver")
    sub = ap.add_subparsers(dest="cmd")
    b = sub.add_parser("build")
    b.add_argument("--variant", nargs="+", default=["release"], choices=list(VARIANTS))
    for name in ("run", "debug"):
        r = sub.add_parser(name)
        r.add_argument("--variant", default="release", choices=list(VARIANTS))
        r.add_argument("--memory", default="256M")
        r.add_argument("--smp", type=int, default=1, help="number of virtual CPUs")
        r.add_argument("--bios", action="store_true", help="boot via SeaBIOS instead of OVMF")
        r.add_argument("--no-disk", action="store_true", help="no persistent data disk (/home in RAM)")
        r.add_argument("--no-net", action="store_true", help="no network card")
    sub.add_parser("test")
    c = sub.add_parser("check")
    c.add_argument("--variant", choices=list(VARIANTS))
    sub.add_parser("clean")
    sub.add_parser("dist")
    rl = sub.add_parser("release", help="versioned, checksummed, signed release artifacts (1.0d, tools/release.py)")
    rl.add_argument("--no-sign", action="store_true")
    rl.add_argument("--key", help="signing key (default: $AURORA_SIGNING_KEY or ~/.aurora/release-signing-key)")
    rl.add_argument("--allow-dirty", action="store_true")
    args = ap.parse_args()
    if args.cmd in (None, "build"):
        if args.cmd is None:
            args.variant = ["release"]
        cmd_build(args)
    elif args.cmd == "run":
        cmd_run_wrapper(args, gdb=False)
    elif args.cmd == "debug":
        cmd_run_wrapper(args, gdb=True)
    elif args.cmd == "test":
        cmd_test(args)
    elif args.cmd == "check":
        cmd_check(args)
    elif args.cmd == "clean":
        cmd_clean(args)
    elif args.cmd == "dist":
        cmd_dist(args)
    elif args.cmd == "release":
        import release
        sys.exit(release.make_release(not args.no_sign, args.key, args.allow_dirty))


def cmd_run_wrapper(args, gdb):
    variant = args.variant
    bargs = argparse.Namespace(variant=[variant])
    cmd_build(bargs)
    img = BUILD / variant / "aurora.img"
    rundir = BUILD / "run"
    rundir.mkdir(parents=True, exist_ok=True)
    vc = vars_copy(rundir) if not args.bios else None
    disk = None
    if not args.no_disk:
        disk = rundir / "data.img"
        if not disk.exists():
            with open(disk, "wb") as f:
                f.truncate(32 * 1024 * 1024)  # blank: Aurora formats it on first boot
            print(f"created {rel(disk)} (32 MiB persistent /home)")
    cmd = env.qemu_command(img, vc, memory=args.memory, firmware="bios" if args.bios else "uefi",
                           serial="stdio", no_reboot=False, gdb=gdb, data_disk=disk,
                           network=None if args.no_net else True, smp=args.smp)
    print("+ " + " ".join(f'"{c}"' if " " in c else c for c in cmd))
    if gdb:
        print("GDB stub listening on tcp::1234; the guest is paused until a debugger continues it.")
        print(f"  gdb {rel(BUILD / variant / 'kernel.elf')} -ex 'target remote localhost:1234'")
    sys.exit(subprocess.call(cmd))


if __name__ == "__main__":
    main()
