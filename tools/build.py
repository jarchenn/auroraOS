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
"""
import argparse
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

ROOT = env.ROOT
BUILD = env.BUILD
VERSION = "0.9.0"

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
    if not r.endswith(".c"):
        return []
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
    "kernel/drivers/acpi_tables.c",
    "kernel/fs/gpt.c",
    "kernel/fs/fat32.c",
    "kernel/drivers/hid_parse.c",
    "kernel/drivers/usb_desc.c",    # merge 0.8+0.9
    "kernel/graphics/font_check.c", # 0.9d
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
    incs = ["-I" + (ROOT / "kernel/include").as_posix(), "-I" + (ROOT / "kernel").as_posix(), "-I" + gen.as_posix()]
    key = source_key(ROOT / "kernel")
    sources = sorted((ROOT / "kernel").rglob("*.c"), key=key) + sorted((ROOT / "kernel").rglob("*.S"), key=key)
    sources = [s for s in sources if "host" not in s.relative_to(ROOT).parts] + [asset_c]
    objs = []
    stamp = vdir / "flags.txt"
    flagline = env.portable(" ".join(KERNEL_CFLAGS + env.repro_flags() + defines + UBSAN_FLAGS + KCOV_FLAGS +
                                   sorted(NO_INSTRUMENT) + sorted(KCOV_FILES))) + " " + env.toolchain_id()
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
        run([cc] + KERNEL_CFLAGS + instrument_flags(variant, src) + env.repro_flags() + defines + incs +
            ["-MMD", "-MF", str(dep), "-c", src.as_posix(), "-o", str(obj)])
    elf = vdir / "kernel.elf"
    script = ROOT / "kernel/linker.ld"
    if (not elf.exists() or any(o.stat().st_mtime > elf.stat().st_mtime for o in objs)
            or script.stat().st_mtime > elf.stat().st_mtime):
        print(f"  LD  {rel(elf)}")
        run([ld, "-nostdlib", "-static", "-z", "max-page-size=0x1000", "-z", "noexecstack",
             "--build-id=none", "--no-undefined", "-T", str(script), "-o", str(elf)] + [str(o) for o in objs])
    return elf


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
    cc = env.require("clang", env.clang())
    udir = BUILD / variant / "user"
    objdir = udir / "obj"
    uextra = [f'-DAURORA_VERSION="{VERSION}"']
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
    kflags = flags + ["-DAURORA_HOST=1", "-I", (ROOT / "kernel/include").as_posix(), "-I", (ROOT / "kernel").as_posix()]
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
    for name, elf in userland.build_ports(variant).items():
        out[name] = elf
    out.update(build_gui(variant, cc, flags, udir, force))
    return out


# 0.8: user programs that share portable kernel modules (built in
# AURORA_HOST mode against newlib).
USER_SHARED = {
    "install": ["kernel/fs/gpt.c", "kernel/fs/fat32.c"],
}

# 1.1: user programs linked with zlib (third_party, pinned), compiled with
# the program's flags plus -w. Same lists in tools/selfhost/build.mk.
USER_ZLIB = {"git"}
USER_ZLIB_SOURCES = ["adler32.c", "compress.c", "crc32.c", "deflate.c", "inffast.c", "inflate.c", "inftrees.c",
                     "trees.c", "uncompr.c", "zutil.c"]


# 0.7 desktop: the display server and the apps, all user processes. They
# share the portable drawing code with the kernel (kernel/graphics, built in
# AURORA_HOST mode against newlib) and the generated bitmap fonts.
GUI_SHARED = ["kernel/graphics/rect.c", "kernel/graphics/surface.c", "kernel/graphics/font_check.c",
              "kernel/lib/format.c", "kernel/fs/path.c",
              "kernel/lib/string.c"]
GUI_APPS = ["terminal", "notes", "files", "settings", "welcome"]


def build_gui(variant: str, cc, base_flags, udir: Path, force: bool) -> dict:
    gdir = udir / "gui"
    objdir = gdir / "obj"
    gen = BUILD / variant / "gen"
    asset_c = generate(gen)
    stb = fetch_deps.file_dir("stb_truetype")
    flags = base_flags + ["-DAURORA_HOST=1", "-DAURORA_GUI=1", "-I", (ROOT / "user/gui/include").as_posix(),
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

    common = objs([ROOT / p for p in GUI_SHARED] + [asset_c] + sorted((ROOT / "user/gui/common").glob("*.c")))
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


def build_initramfs(variant: str, programs: dict) -> Path:
    out = BUILD / variant / "initramfs.img"
    gen = BUILD / variant / "gen"
    gen.mkdir(parents=True, exist_ok=True)
    extra = {f"system/bin/{name}": path for name, path in programs.items()}
    extra.update(userland.port_files(gen, abt, with_tests=(variant == "test")))
    wav = gen / "test.wav"
    abt("wav", wav)
    extra["system/share/sounds/test.wav"] = wav  # 0.8h
    # 0.8f: the installer copies Limine's UEFI loader onto the new ESP.
    fetch_deps.fetch_limine()
    extra["system/boot/BOOTX64.EFI"] = fetch_deps.LIMINE_DIR / "BOOTX64.EFI"
    extra["system/licenses/limine-LICENSE.txt"] = fetch_deps.LIMINE_DIR / "LICENSE"
    # 0.7: compressed ("AZIP", 64-bit size, zlib stream), inflated by the
    # kernel at boot (kernel/lib/inflate.c). Packed by abt since 1.1.
    lst = BUILD / variant / "initramfs.list"
    lst.write_text("".join(f"{d}={Path(s).as_posix()}\n" for d, s in sorted(extra.items())))
    before = out.read_bytes() if out.exists() else None
    abt("initramfs", out, ROOT / "initramfs", lst)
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


def cmd_test(args):
    cc = env.require("host-cc", env.host_cc())
    out = BUILD / "host-tests"
    out.mkdir(parents=True, exist_ok=True)
    tests = sorted((ROOT / "tests/host").glob("test_*.c"))
    common = [str(ROOT / s) for s in HOST_TEST_SOURCES]
    flags = ["-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-parameter", "-DAURORA_HOST=1",
             '-DAURORA_VERSION="host"', '-DAURORA_BUILD_ID="host"', '-DAURORA_VARIANT="host"',
             "-I" + str(ROOT / "kernel/include"), "-I" + str(ROOT / "kernel"), "-I" + str(ROOT / "tests/host"),
             "-I" + str(ROOT / "user/gui/include")]
    san = ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-fno-omit-frame-pointer"]
    probe = out / "probe.c"
    probe.write_text("int main(void){return 0;}\n")
    use_san = subprocess.run([cc] + san + [str(probe), "-o", str(out / ("probe" + env.EXE))],
                             capture_output=True).returncode == 0
    print(f"host compiler: {cc}  sanitizers: {'address,undefined' if use_san else 'unavailable'}")
    failed = 0
    for t in tests:
        exe = out / (t.stem + env.EXE)
        cmd = [cc] + flags + (san if use_san else []) + [str(t), str(ROOT / "tests/host/harness.c")] + common + ["-o", str(exe)]
        r = subprocess.run(cmd)
        if r.returncode != 0:
            print(f"FAIL (compile) {t.stem}")
            failed += 1
            continue
        r = subprocess.run([str(exe)])
        if r.returncode != 0:
            print(f"FAIL {t.stem} (exit {r.returncode})")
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


HELP = """Aurora OS 0.1 - make targets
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
  make soak         4-minute random input + idle soak test
  make check        image and linkage consistency checks
  make clean        remove build/ only
  make dist         package source, image and documentation (build/dist/)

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
