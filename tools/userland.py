"""User-space toolchain for Aurora 0.6: sysroot, newlib, Aurora's libc layer
and the programs in user/bin.

newlib (pinned, verified by tools/fetch_deps.py) is compiled from its
sources directly: the file lists come from newlib's own Makefile.inc
fragments, evaluated for Aurora's configuration (full ELIX level, no nano
formatted I/O, no syscall stubs - Aurora's libc layer provides the OS
interface). newlib's configure script and makefiles are never run.

Layout (all under build/):
  sysroot/include   newlib headers + user/libc/include overrides + aurora_abi.h
  sysroot/lib       crt0.o, libc.a (newlib), libm.a, libaurora.a
"""
import hashlib
import os
import re
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import aurora_env as env
import fetch_deps

ROOT = env.ROOT
BUILD = env.BUILD
SYSROOT = BUILD / "sysroot"
LIBC_DIR = ROOT / "user" / "libc"

# newlib's configuration for Aurora lives in user/libc/newlib.cfg (1.1: a
# data file, so tools/native/abt.c builds the same libc on Aurora). It
# holds the Makefile.inc conditionals that are true, the directories, the
# files replaced by Aurora's libc layer, per-file flags, and small
# deterministic edits of installed headers.
NEWLIB_CFG = LIBC_DIR / "newlib.cfg"


def _unquote(s: str):
    """One "..." string with \\n \\t \\\\ \\" escapes at the start of s; returns (text, rest)."""
    s = s.lstrip(" \t")
    if not s.startswith('"'):
        sys.exit(f"error: {NEWLIB_CFG}: expected a quoted string: {s[:40]}")
    out, i = [], 1
    while i < len(s) and s[i] != '"':
        c = s[i]
        if c == "\\":
            i += 1
            c = {"n": "\n", "t": "\t", "\\": "\\", '"': '"'}.get(s[i])
            if c is None:
                sys.exit(f"error: {NEWLIB_CFG}: bad escape")
        out.append(c)
        i += 1
    return "".join(out), s[i + 1:]


def read_newlib_cfg(path=NEWLIB_CFG):
    cfg = {"true": set(), "libc": [], "libm": [], "exclude": set(), "flags": {}, "patch": [], "replace": [],
           "header": []}
    for line in path.read_text(encoding="ascii").splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        kw, _, rest = line.partition(" ")
        if kw in ("true", "exclude"):
            cfg[kw].update(rest.split())
        elif kw in ("libc", "libm"):
            cfg[kw] += rest.split()
        elif kw == "flags":
            f, *fl = rest.split()
            cfg["flags"].setdefault(f, []).extend(fl)
        elif kw == "header":
            frm, to = rest.split()
            cfg["header"].append((frm, to))
        elif kw in ("patch", "replace"):
            f, _, rest = rest.partition(" ")
            x, rest = _unquote(rest)
            y, _ = _unquote(rest)
            cfg[kw].append((f, x, y))
        else:
            sys.exit(f"error: {path}: unknown keyword {kw}")
    return cfg


_CFG = read_newlib_cfg()
TRUE_CONDS = _CFG["true"]
LIBC_DIRS = _CFG["libc"]
LIBM_DIRS = _CFG["libm"]
EXCLUDE = _CFG["exclude"]
FILE_FLAGS = _CFG["flags"]
HEADER_PATCHES = _CFG["patch"]
HEADER_REPLACEMENTS = _CFG["replace"]
MACHINE_HEADERS = _CFG["header"]


def target_flags(cc_extra=()):
    # 0.9b: everything in user space is position independent (static PIE,
    # loaded at a random base by the kernel).
    return ["--target=x86_64-unknown-none-elf", "-D__aurora__", "-fPIE",
            "-fno-stack-protector", "-fno-stack-check", "-ffunction-sections", "-fdata-sections",
            "-fno-omit-frame-pointer", "-nostdlibinc", "-isystem", (SYSROOT / "include").as_posix(),
            "-O2", "-g"] + env.repro_flags() + list(cc_extra)


NEWLIB_DEFINES = ["-D_COMPILING_NEWLIB", "-D_LIBC", "-DHAVE_NANOSLEEP", "-DHAVE_FCNTL",
                  "-DHAVE_RENAME", "-D_NO_GETCWD", "-DSIGNAL_PROVIDED", "-fno-builtin", "-w"]


def makefile_sources(directory: Path):
    """Source files listed in newlib's Makefile.inc for `directory`."""
    mk = directory / "Makefile.inc"
    if not mk.exists():
        return []
    stack = []
    out = []
    for raw in mk.read_text(errors="replace").splitlines():
        line = raw.strip()
        if line.startswith("if "):
            cond = line[3:].strip()
            neg = cond.startswith("!")
            name = cond.lstrip("!")
            val = name in TRUE_CONDS
            stack.append(val != neg)
            continue
        if line.startswith("else"):
            if stack:
                stack[-1] = not stack[-1]
            continue
        if line.startswith("endif"):
            if stack:
                stack.pop()
            continue
        if not all(stack):
            continue
        for tok in re.findall(r"%D%/([A-Za-z0-9_\-./]+\.(?:c|S))", line):
            out.append(directory / tok)
    seen = set()
    uniq = []
    for p in out:
        if p not in seen:
            seen.add(p)
            uniq.append(p)
    return uniq


def install_headers(newlib: Path):
    """newlib's headers + Aurora's overrides + the patches of newlib.cfg in
    sysroot/include. Built in memory, byte for byte (as abt newlib-headers
    does), and only changed files are rewritten, so a reinstall does not
    touch the timestamps of headers that stay the same (1.1). libc++'s
    headers (include/c++, tools/toolchain.py runtimes) are left alone."""
    inc = SYSROOT / "include"
    want = {}
    src_inc = newlib / "newlib" / "libc" / "include"
    for f in sorted(src_inc.rglob("*")):
        if f.is_file():
            want[f.relative_to(src_inc).as_posix()] = f.read_bytes()
    for f in sorted((LIBC_DIR / "include").rglob("*")):
        if f.is_file():
            want[f.relative_to(LIBC_DIR / "include").as_posix()] = f.read_bytes()
    want["aurora_abi.h"] = (ROOT / "kernel" / "include" / "abi" / "aurora_abi.h").read_bytes()
    for frm, to in MACHINE_HEADERS:
        want[to] = (newlib / "newlib" / frm).read_bytes()
    for rel_path, anchor, text in HEADER_PATCHES:
        s = want[rel_path].decode("latin-1")
        if s.count(anchor) != 1:
            sys.exit(f"error: newlib header patch anchor not found exactly once in {rel_path}")
        want[rel_path] = s.replace(anchor, anchor + text).encode("latin-1")
    for rel_path, old, new in HEADER_REPLACEMENTS:
        s = want[rel_path].decode("latin-1")
        if s.count(old) != 1:
            sys.exit(f"error: newlib header replacement not found exactly once in {rel_path}")
        want[rel_path] = s.replace(old, new).encode("latin-1")
    if inc.exists():
        for f in sorted(inc.rglob("*"), reverse=True):
            rel = f.relative_to(inc).as_posix()
            if rel == "c++" or rel.startswith("c++/"):
                continue
            if f.is_file() and rel not in want and not rel.startswith("bearssl"):
                f.unlink()
            elif f.is_dir() and not any(f.iterdir()):
                f.rmdir()
    for rel, data in want.items():
        dst = inc / rel
        if dst.exists() and dst.read_bytes() == data:
            continue
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(data)


def tree_digest(paths) -> str:
    h = hashlib.sha256()
    for base in paths:
        base = Path(base)
        files = [base] if base.is_file() else sorted(p for p in base.rglob("*") if p.is_file())
        for f in files:
            h.update(f.relative_to(ROOT).as_posix().encode())
            h.update(f.read_bytes())
    return h.hexdigest()


def compile_many(cc, jobs, label):
    """jobs: list of (src, obj, flags). Compiles in parallel; stops on error."""
    def one(job):
        src, obj, flags = job
        obj.parent.mkdir(parents=True, exist_ok=True)
        # Forward slashes: clang escapes the backslashes of a .S file's name
        # in its line markers, which -ffile-prefix-map then misses (1.0d).
        r = subprocess.run([cc] + flags + ["-c", Path(src).as_posix(), "-o", str(obj)], capture_output=True, text=True)
        return src, r
    failed = []
    with ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as ex:
        for src, r in ex.map(one, jobs):
            if r.returncode != 0:
                failed.append((src, r.stderr))
    if failed:
        for src, err in failed[:10]:
            print(f"error: {label}: {src}\n{err[:3000]}")
        sys.exit(f"error: {len(failed)} {label} source(s) failed to compile")


def archive(objs, out: Path):
    ar = env.llvm_tool("llvm-ar")
    if out.exists():
        out.unlink()
    # Response file: the object list is long on Windows command lines.
    rsp = out.with_suffix(".rsp")
    rsp.write_text("\n".join(str(o).replace("\\", "/") for o in objs))
    subprocess.run([ar, "rcs", str(out), "@" + str(rsp)], check=True)


def newlib_jobs(newlib: Path, objdir: Path, flags_of=list):
    """(libc jobs, libm jobs) as (src, obj, flags); flags_of maps each
    job's flag list (1.2: the position-independent shared-libc build)."""
    base = newlib / "newlib"
    jobs_c, jobs_m = [], []
    for d in LIBC_DIRS:
        for src in makefile_sources(base / "libc" / d):
            rel_s = src.relative_to(base).as_posix()
            if rel_s in EXCLUDE:
                continue
            obj = objdir / (rel_s.replace("/", "_") + ".o")
            jobs_c.append((src, obj, flags_of(target_flags(NEWLIB_DEFINES) + ["-I", src.parent.as_posix()] + FILE_FLAGS.get(rel_s, []))))
    for d in LIBM_DIRS:
        for src in makefile_sources(base / "libm" / d):
            rel_s = src.relative_to(base).as_posix()
            obj = objdir / (rel_s.replace("/", "_") + ".o")
            jobs_m.append((src, obj, flags_of(target_flags(NEWLIB_DEFINES) +
                           ["-I", src.parent.as_posix(), "-I", (base / "libm" / "common").as_posix()])))
    return jobs_c, jobs_m


def build_newlib():
    """Builds the sysroot (headers, libc.a, libm.a). Cached by content."""
    newlib = fetch_deps.source_dir("newlib")
    if not (newlib / ".verified").exists():
        sys.exit("error: newlib sources missing; run `make deps` (tools/fetch_deps.py)")
    cc = env.require("clang", env.clang())
    lib = SYSROOT / "lib"
    stamp = lib / "newlib.stamp"
    digest = hashlib.sha256((tree_digest([LIBC_DIR / "include", ROOT / "kernel/include/abi"]) +
                             (newlib / ".verified").read_text() + env.portable(" ".join(target_flags(NEWLIB_DEFINES))) +
                             repr(sorted(EXCLUDE)) + repr(HEADER_PATCHES) + repr(HEADER_REPLACEMENTS) + repr(FILE_FLAGS) + repr(sorted(TRUE_CONDS)) + env.toolchain_id() +
                             NEWLIB_CFG.read_text())
                            .encode()).hexdigest()
    if stamp.exists() and stamp.read_text() == digest and (lib / "libc.a").exists():
        return
    print(f"  NEWLIB {newlib.name}: headers")
    install_headers(newlib)
    objdir = BUILD / "newlib-obj"
    if objdir.exists():
        shutil.rmtree(objdir)
    jobs_c, jobs_m = newlib_jobs(newlib, objdir)
    print(f"  NEWLIB compiling {len(jobs_c)} libc and {len(jobs_m)} libm sources")
    compile_many(cc, jobs_c + jobs_m, "newlib")
    lib.mkdir(parents=True, exist_ok=True)
    archive([j[1] for j in jobs_c], lib / "libc.a")
    archive([j[1] for j in jobs_m], lib / "libm.a")
    stamp.write_text(digest)


def build_libaurora():
    """Aurora's libc layer: crt0.o and libaurora.a."""
    cc = env.require("clang", env.clang())
    lib = SYSROOT / "lib"
    srcs = sorted((LIBC_DIR / "src").glob("*.c")) + sorted((LIBC_DIR / "src").glob("*.S"))
    srcs = [s for s in srcs if s.name != "crt0.S"] + [ROOT / "kernel" / "lib" / "crc32.c"]
    flags = target_flags(["-std=gnu11", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Werror=implicit-function-declaration",
                          "-I", (LIBC_DIR / "src").as_posix()])
    digest = hashlib.sha256((tree_digest([LIBC_DIR, ROOT / "kernel/lib/crc32.c", ROOT / "kernel/include/abi"]) +
                             env.portable(" ".join(flags)) + (lib / "newlib.stamp").read_text()).encode()).hexdigest()
    stamp = lib / "aurora.stamp"
    if stamp.exists() and stamp.read_text() == digest and (lib / "libaurora.a").exists():
        return
    objdir = BUILD / "libaurora-obj"
    if objdir.exists():
        shutil.rmtree(objdir)
    jobs = [(s, objdir / (s.name + ".o"), flags + (["-I", (ROOT / "kernel/include").as_posix()] if s.name == "crc32.c" else []))
            for s in srcs]
    jobs.append((LIBC_DIR / "src" / "crt0.S", lib / "crt0.o", flags))
    print(f"  LIBC   Aurora libc layer ({len(jobs)} sources)")
    compile_many(cc, jobs, "libaurora")
    archive([j[1] for j in jobs if j[1].name != "crt0.o"], lib / "libaurora.a")
    stamp.write_text(digest)


def build_bearssl():
    """0.9g: BearSSL (TLS 1.2) as a static library in the sysroot. Compiled
    from its own src tree against newlib; its makefiles are never run."""
    br = fetch_deps.source_dir("bearssl")
    if not (br / ".verified").exists():
        sys.exit("error: BearSSL sources missing; run `make deps`")
    cc = env.require("clang", env.clang())
    lib = SYSROOT / "lib"
    inc = br / "inc"
    srcdir = br / "src"
    sources = sorted(p for p in srcdir.rglob("*.c"))
    flags = target_flags(["-std=gnu99", "-w", "-I", inc.as_posix(), "-I", srcdir.as_posix()])
    stamp = lib / "bearssl.stamp"
    # the flags carry the tree's paths: the stamp must not (1.0d repro)
    digest = hashlib.sha256(((br / ".verified").read_text() + env.portable(" ".join(flags)) +
                             repr([s.name for s in sources]) + (lib / "aurora.stamp").read_text()).encode()).hexdigest()
    if stamp.exists() and stamp.read_text() == digest and (lib / "libbearssl.a").exists():
        return inc
    objdir = BUILD / "bearssl-obj"
    if objdir.exists():
        shutil.rmtree(objdir)
    jobs = [(s, objdir / (s.stem + ".o"), flags) for s in sources]
    print(f"  BEARSSL compiling {len(jobs)} sources ({br.name})")
    compile_many(cc, jobs, "bearssl")
    # Also copy the public headers into the sysroot for user programs.
    for h in inc.glob("*.h"):
        shutil.copyfile(h, SYSROOT / "include" / h.name)
    archive([j[1] for j in jobs], lib / "libbearssl.a")
    stamp.write_text(digest)
    return inc


def ensure_sysroot():
    build_newlib()
    build_libaurora()
    build_bearssl()


USER_PROGRAM_FLAGS = ["-std=gnu11", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Werror=implicit-function-declaration",
                      "-Werror=return-type", "-Werror=incompatible-pointer-types", "-Werror=int-conversion"]


def link_program(objs, out: Path, script: Path):
    ld = env.require("ld.lld", env.lld())
    lib = SYSROOT / "lib"
    # 0.9b: static PIE (ET_DYN, only R_X86_64_RELATIVE relocations, no
    # text relocations); the kernel's loader applies them.
    extra = [str(lib / "libbearssl.a")] if (lib / "libbearssl.a").exists() else []
    if os.environ.get("AURORA_DYNAMIC_SYSTEM") and (lib / "libc.so").exists():
        # 1.2 measurement only (D-1.2-7): the system's programs linked against
        # libc.so instead, to see what shared libraries do to the image size
        # (build.py builds libc.so before the first program). Not a product
        # configuration: the shipped system programs stay static.
        return link_dynamic(objs, out, static_libs=extra)
    cmd = [ld, "-nostdlib", "-static", "-pie", "--no-dynamic-linker", "-z", "text", "-z", "norelro",
           "-z", "max-page-size=0x1000", "-z", "noexecstack", "--build-id=none", "--hash-style=sysv",
           "--gc-sections", "--no-undefined", "--strip-debug", "-T", str(script), "-o", str(out),
           str(lib / "crt0.o")] + [str(o) for o in objs] + [
           "--start-group", str(lib / "libaurora.a"), str(lib / "libc.a"), str(lib / "libm.a")] + extra + ["--end-group"]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        print(r.stdout + r.stderr)
        sys.exit(f"error: link failed for {out.name}")


# ---- 1.2: dynamic linking (D-1.2-1 .. D-1.2-6) -------------------------------

LD_SO = "/system/lib/ld.so"   # PT_INTERP of every dynamically linked program
DYN_LINK_FLAGS = ["-z", "text", "-z", "norelro", "-z", "max-page-size=0x1000", "-z", "noexecstack",
                  "--build-id=none", "--hash-style=sysv"]


def pic_flags(flags):
    """A static-PIE compile line made position independent for libc.so:
    -fPIC, and initial-exec TLS (static TLS laid out by ld.so, D-1.2-3)."""
    return ["-fPIC" if f == "-fPIE" else f for f in flags] + ["-ftls-model=initial-exec"]


def libaurora_jobs(objdir: Path, extra=()):
    srcs = sorted((LIBC_DIR / "src").glob("*.c")) + sorted((LIBC_DIR / "src").glob("*.S"))
    srcs = [s for s in srcs if s.name != "crt0.S"] + [ROOT / "kernel" / "lib" / "crc32.c"]
    flags = pic_flags(target_flags(["-std=gnu11", "-Wall", "-Wextra", "-Wno-unused-parameter",
                                    "-Werror=implicit-function-declaration", "-I", (LIBC_DIR / "src").as_posix()]
                                   + list(extra)))
    return [(s, objdir / (s.name + ".o"), flags + (["-I", (ROOT / "kernel/include").as_posix()] if s.name == "crc32.c" else []))
            for s in srcs]


def object_symbols(objs, rsp: Path) -> dict:
    """{object: (globals it defines, symbols it needs)} from llvm-nm; weak
    undefined references are not needs."""
    nm = env.llvm_tool("llvm-nm")
    rsp.write_text("\n".join(Path(o).as_posix() for o in objs))
    r = subprocess.run([nm, "-g", "-A", "@" + str(rsp)], capture_output=True, text=True, check=True)
    out = {Path(o).as_posix(): (set(), set()) for o in objs}
    for line in r.stdout.splitlines():
        f, _, rest = line.rpartition(": ")
        parts = rest.split()
        if f not in out or len(parts) < 2:
            continue
        kind, sym = parts[-2], parts[-1]
        if kind == "U":
            out[f][1].add(sym)
        elif kind not in ("w", "v"):
            out[f][0].add(sym)
    return out


# What libc.so may leave to the program (crt0.o and main).
PROGRAM_SYMBOLS = {"main", "__aurora_sigreturn", "__aurora_thread_entry"}


def _link(cmd, name):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        print(r.stdout + r.stderr)
        sys.exit(f"error: link failed for {name}")


def build_shared() -> dict:
    """/system/lib: the dynamic linker (user/ld, a static PIE the kernel
    loads and relocates) and the shared libc (newlib's libc and libm plus
    Aurora's layer, compiled again position independent), plus
    libc-bug.so: the same libc with one deliberate, known bug in
    getdelim/getline (AURORA_LIBC_TEST_BUG), shipped in test images only
    for the libc-update acceptance test (D-1.2-6). Returns {name: file}."""
    ensure_sysroot()
    cc = env.require("clang", env.clang())
    ld = env.require("ld.lld", env.lld())
    newlib = fetch_deps.source_dir("newlib")
    lib = SYSROOT / "lib"
    objdir = BUILD / "libc-pic-obj"
    jobs_c, jobs_m = newlib_jobs(newlib, objdir / "newlib", pic_flags)
    jobs_a = libaurora_jobs(objdir / "aurora")
    bug = [j for j in libaurora_jobs(objdir / "bug", ["-DAURORA_LIBC_TEST_BUG=1"]) if j[0].name == "misc.c"]
    ldflags = target_flags(["-std=gnu11", "-Wall", "-Wextra", "-Wno-unused-parameter", "-ffreestanding",
                            "-fno-builtin", "-mgeneral-regs-only", "-fvisibility=hidden",
                            "-Werror=implicit-function-declaration"])
    jobs_ld = [(ROOT / "user/ld/ld.c", objdir / "ld" / "ld.o", ldflags),
               (ROOT / "user/ld/entry.S", objdir / "ld" / "entry.o", ldflags)]
    every = jobs_c + jobs_m + jobs_a + bug + jobs_ld
    digest = hashlib.sha256((tree_digest([LIBC_DIR, ROOT / "user/ld", ROOT / "kernel/lib/crc32.c", ROOT / "tools/userland.py",
                                          ROOT / "kernel/include/abi"]) +
                             (lib / "newlib.stamp").read_text() + env.toolchain_id() +
                             env.portable(repr([(Path(j[0]).name, j[2]) for j in every]))).encode()).hexdigest()
    stamp = lib / "shared.stamp"
    out = {"ld.so": lib / "ld.so", "libc.so": lib / "libc.so", "libc-bug.so": lib / "libc-bug.so"}
    if stamp.exists() and stamp.read_text() == digest and all(p.exists() for p in out.values()):
        return out
    if objdir.exists():
        shutil.rmtree(objdir)
    print(f"  SHARED compiling {len(every)} sources position independent (libc.so, ld.so)")
    compile_many(cc, every, "shared libc")
    # As in the static link (libaurora.a before libc.a), Aurora's layer
    # overrides newlib: newlib objects defining one of its symbols stay out.
    # newlib's own duplicates (machine .S and C string functions) are
    # resolved the same way: the first object in archive order wins. Then,
    # as an archive only contributes the members a link needs, objects
    # whose references nothing defines (long-double complex functions,
    # compiler-rt helpers) stay out, repeated until nothing changes.
    syms = object_symbols([j[1] for j in jobs_a + jobs_c + jobs_m], objdir / "nm.rsp")
    taken = set().union(*(syms[j[1].as_posix()][0] for j in jobs_a))
    newlib_objs = []
    for j in jobs_c + jobs_m:
        mine = syms[j[1].as_posix()][0]
        if not mine & taken:
            newlib_objs.append(j[1])
            taken |= mine
    keep = [j[1] for j in jobs_a] + newlib_objs
    while True:
        have = set().union(*(syms[o.as_posix()][0] for o in keep)) | PROGRAM_SYMBOLS
        bad = [o for o in keep if not syms[o.as_posix()][1] <= have]
        if not bad:
            break
        for o in bad:
            if o in newlib_objs:
                newlib_objs.remove(o)
            else:
                sys.exit(f"error: libc.so: {o.name} needs {sorted(syms[o.as_posix()][1] - have)}")
        keep = [j[1] for j in jobs_a] + newlib_objs
    # Same as user/libc/shared-exclude.txt, which tools/selfhost/build.mk
    # reads (Aurora has no llvm-nm): the two builds must agree.
    left = "".join(j[1].name + "\n" for j in jobs_c + jobs_m if j[1] not in newlib_objs)
    (objdir / "left-out.txt").write_text(left)
    if left != (LIBC_DIR / "shared-exclude.txt").read_text():
        sys.exit(f"error: newlib objects left out of libc.so changed; update user/libc/shared-exclude.txt from "
                 f"{objdir / 'left-out.txt'}")
    for name, aurora in (("libc.so", [j[1] for j in jobs_a]),
                         ("libc-bug.so", [bug[0][1] if j[0].name == "misc.c" else j[1] for j in jobs_a])):
        rsp = objdir / (name + ".rsp")
        rsp.write_text("\n".join(o.as_posix() for o in newlib_objs + aurora))
        _link([ld, "-shared", "-soname", "libc.so"] + DYN_LINK_FLAGS + ["--strip-debug", "-o", str(out[name]),
              "@" + str(rsp)], name)
    _link([ld, "-nostdlib", "-static", "-pie", "--no-dynamic-linker", "-z", "text", "-z", "norelro",
           "-z", "max-page-size=0x1000", "-z", "noexecstack", "--build-id=none", "--no-undefined",
           "--strip-debug", "-T", str(ROOT / "user/linker.ld"), "-o", str(out["ld.so"])] +
          [str(j[1]) for j in jobs_ld], "ld.so")
    stamp.write_text(digest)
    return out


def link_dynamic(objs, out: Path, static_libs=(), shared_libs=()):
    """1.2: a dynamically linked PIE: PT_INTERP /system/lib/ld.so, DT_NEEDED
    libc.so (and shared_libs), lazily bound PLT. crt0.o is the same as for
    static programs."""
    ld = env.require("ld.lld", env.lld())
    lib = SYSROOT / "lib"
    _link([ld, "-nostdlib", "-pie", "--dynamic-linker", LD_SO] + DYN_LINK_FLAGS +
          ["--gc-sections", "--no-undefined", "--strip-debug", "-o", str(out), str(lib / "crt0.o")] +
          [str(o) for o in objs] + [str(x) for x in static_libs] + [str(x) for x in shared_libs] +
          [str(lib / "libc.so")], out.name)


def build_ports(variant: str) -> dict:
    """Third-party programs built against the sysroot: Lua 5.4 (0.6).
    Returns {name: elf}."""
    lua = fetch_deps.source_dir("lua")
    if not (lua / ".verified").exists():
        sys.exit("error: Lua sources missing; run `make deps` (tools/fetch_deps.py)")
    cc = env.require("clang", env.clang())
    objdir = BUILD / variant / "ports" / "lua"
    flags = target_flags(["-std=gnu99", "-DLUA_USE_POSIX", "-w"])
    stamp = objdir / "flags.txt"
    line = env.portable(" ".join(flags)) + (SYSROOT / "lib" / "aurora.stamp").read_text()
    force = not stamp.exists() or stamp.read_text() != line
    srcs = [f for f in sorted((lua / "src").glob("*.c")) if f.name != "luac.c"]
    jobs = []
    objs = []
    for src in srcs:
        obj = objdir / (src.stem + ".o")
        objs.append(obj)
        if force or not obj.exists() or obj.stat().st_mtime < src.stat().st_mtime:
            jobs.append((src, obj, flags))
    if jobs:
        print(f"  LUA    compiling {len(jobs)} sources ({lua.name})")
        compile_many(cc, jobs, "lua")
    objdir.mkdir(parents=True, exist_ok=True)
    stamp.write_text(line)
    elf = BUILD / variant / "user" / "lua"
    script = ROOT / "user" / "linker.ld"
    libs = [SYSROOT / "lib" / n for n in ("crt0.o", "libaurora.a", "libc.a", "libm.a")]
    if not elf.exists() or any(d.stat().st_mtime > elf.stat().st_mtime for d in objs + libs + [script]):
        print("  ULD    lua")
        link_program(objs, elf, script)
    out = {"lua": elf, "make": build_make(variant)}
    # 1.5: Dropbear's SSH client and key generator (tools/dropbear_port.py)
    import dropbear_port
    out.update(dropbear_port.build(variant, target_flags, compile_many, link_program, SYSROOT, archive))
    return out


# 1.1: GNU make (user/ports/make/config.h replaces configure). The same
# list is in tools/selfhost/build.mk.
MAKE_SOURCES = ["src/" + n + ".c" for n in (
    "ar arscan commands default dir expand file function getopt getopt1 guile hash implicit job load "
    "loadapi main misc output read remake rule shuffle signame strcache variable version vpath posixos "
    "remote-stub").split()] + ["lib/" + n + ".c" for n in "fnmatch glob getloadavg findprog-in concat-filename".split()]
MAKE_FLAGS = ["-std=gnu11", "-w", "-D_GNU_SOURCE", "-DHAVE_CONFIG_H",
              '-DLIBDIR="/system/lib"', '-DINCLUDEDIR="/system/include"', '-DLOCALEDIR="/system/share/locale"']


def build_make(variant: str) -> Path:
    mk = fetch_deps.source_dir("make")
    if not (mk / ".verified").exists():
        sys.exit("error: GNU make sources missing; run `make deps` (tools/fetch_deps.py)")
    cc = env.require("clang", env.clang())
    objdir = BUILD / variant / "ports" / "make"
    inc = objdir / "include"
    inc.mkdir(parents=True, exist_ok=True)
    for h in ("glob", "fnmatch"):  # what configure would generate from the .in.h
        data = (mk / "lib" / f"{h}.in.h").read_bytes()
        if not (inc / f"{h}.h").exists() or (inc / f"{h}.h").read_bytes() != data:
            (inc / f"{h}.h").write_bytes(data)
    flags = target_flags(MAKE_FLAGS + ["-I", (ROOT / "user/ports/make").as_posix(), "-I", inc.as_posix(),
                                       "-I", (mk / "src").as_posix(), "-I", (mk / "lib").as_posix()])
    stamp = objdir / "flags.txt"
    cfg = (ROOT / "user/ports/make/config.h").read_text()
    line = env.portable(" ".join(flags)) + (SYSROOT / "lib" / "aurora.stamp").read_text() + cfg
    force = not stamp.exists() or stamp.read_text() != line
    jobs, objs = [], []
    for s in MAKE_SOURCES:
        src = mk / s
        obj = objdir / (Path(s).stem + ".o")
        objs.append(obj)
        if force or not obj.exists() or obj.stat().st_mtime < src.stat().st_mtime:
            jobs.append((src, obj, flags))
    if jobs:
        print(f"  MAKE   compiling {len(jobs)} sources ({mk.name})")
        compile_many(cc, jobs, "make")
    stamp.write_text(line)
    elf = BUILD / variant / "user" / "make"
    script = ROOT / "user" / "linker.ld"
    libs = [SYSROOT / "lib" / n for n in ("crt0.o", "libaurora.a", "libc.a", "libm.a")]
    if not elf.exists() or any(d.stat().st_mtime > elf.stat().st_mtime for d in objs + libs + [script]):
        print("  ULD    make")
        link_program(objs, elf, script)
    return elf


def lua_test_files():
    """Lua's test suite files shipped in test images (0.6): (archive path, file)."""
    tests = fetch_deps.source_dir("lua-tests")
    out = []
    if (tests / ".verified").exists():
        for f in sorted(tests.rglob("*"), key=lambda p: p.relative_to(tests).as_posix().split("/")):
            if f.is_file() and f.name != ".verified" and f.suffix in (".lua", ".c", ".txt", ".md", ""):
                rel_p = f.relative_to(tests).as_posix()
                if all(part.replace(".", "").replace("_", "").replace("-", "").isalnum() for part in rel_p.split("/")):
                    out.append(("system/share/lua-tests/" + rel_p, f))
    return out


def port_files(gen: Path, abt, with_tests=True) -> dict:
    """Read-only data shipped in /system: the licenses of the code linked
    into user programs, and Lua's test suite (0.6). Returns {archive path:
    file}; the two licence extracts are written into `gen` by abt (1.1:
    the same tool builds them on Aurora)."""
    out = {}
    newlib = fetch_deps.source_dir("newlib")
    out["system/licenses/newlib-COPYING.NEWLIB"] = newlib / "COPYING.NEWLIB"
    # 0.9g: the CA bundle (updatable by replacing this file) and BearSSL's license.
    out["system/etc/cacert.pem"] = fetch_deps.file_dir("cacert") / "cacert.pem"
    out["system/licenses/bearssl-LICENSE.txt"] = fetch_deps.source_dir("bearssl") / "LICENSE.txt"
    abt("license-lua", fetch_deps.source_dir("lua") / "src" / "lua.h", gen / "lua-LICENSE.txt")
    out["system/licenses/lua-LICENSE.txt"] = gen / "lua-LICENSE.txt"
    # 0.7: TrueType fonts and the rasterizer's licence text.
    dejavu = fetch_deps.source_dir("dejavu")
    import cjkfont  # integration of 1.6/1.8: hints dropped, every glyph kept
    for font in ("DejaVuSans.ttf", "DejaVuSans-Bold.ttf", "DejaVuSansMono.ttf"):
        out["system/fonts/" + font] = cjkfont.unhinted(dejavu / "ttf" / font)
    out["system/licenses/dejavu-LICENSE.txt"] = dejavu / "LICENSE"
    import dropbear_port
    out["system/licenses/dropbear-LICENSE.txt"] = dropbear_port.license_text()
    abt("license-stb", fetch_deps.file_dir("stb_truetype") / "stb_truetype.h", gen / "stb_truetype-LICENSE.txt")
    out["system/licenses/stb_truetype-LICENSE.txt"] = gen / "stb_truetype-LICENSE.txt"
    out["system/licenses/make-COPYING"] = fetch_deps.source_dir("make") / "COPYING"  # 1.1: GNU make, GPL-3.0
    if with_tests:
        out.update(lua_test_files())
    return out
