#!/usr/bin/env python3
"""Aurora 1.1 toolchain: LLVM 23.1.5 (clang, lld, llvm-ar) for the host and
for Aurora itself, built from the pinned, hash-verified llvm-project source.

    python tools/toolchain.py fetch        download + verify llvm-project (and cmake/ninja on Windows)
    python tools/toolchain.py host-llvm    build/host-llvm: host clang/lld with '/' as path separator
    python tools/toolchain.py builtins     compiler-rt builtins for Aurora -> sysroot
    python tools/toolchain.py runtimes     libc++ + libc++abi for Aurora -> sysroot
    python tools/toolchain.py aurora-llvm  clang, ld.lld, llvm-ar ... as Aurora programs
    python tools/toolchain.py package      build/toolchain/package, what /work/toolchain holds on Aurora
    python tools/toolchain.py all          everything above, in order

The host compiler (D-1.1-2) is the same LLVM release the project pins
(23.1.5), configured with LLVM_WINDOWS_PREFER_FORWARD_SLASH so that a
Windows host writes the same paths into debug information as Aurora does,
and with the upstream repository/revision so its version string equals the
release build's. The Aurora toolchain (D-1.1-3) is cross-compiled with it
against the Aurora sysroot (newlib + libaurora + libc++), statically, as
position-independent executables like every other Aurora program.

Only CMake and Ninja run here, on the host. Nothing downloaded is executed
except the pinned CMake/Ninja release binaries on Windows (hash-verified).
"""
import hashlib
import io
import os
import shutil
import subprocess
import sys
import tarfile
import urllib.request
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import aurora_env as env  # noqa: E402
import fetch_deps  # noqa: E402
import userland  # noqa: E402

ROOT = env.ROOT
TP = ROOT / "third_party"
BUILD = ROOT / "build"
LLVM_VERSION = "23.1.5"
LLVM_REVISION = "392dfff97d29b59d77e5cac6d4b6ef2585fe7117"  # tag llvmorg-23.1.5
LLVM_SRC = TP / f"llvm-project-{LLVM_VERSION}.src"
TOOLCHAIN = BUILD / "toolchain"
AURORA_TC = TOOLCHAIN / "aurora"          # what goes into the guest
SYSROOT = userland.SYSROOT

PINS = {
    # SHA-256 as published by GitHub for the release assets (checked on 2026-11-08).
    "llvm-project": ("https://github.com/llvm/llvm-project/releases/download/"
                     f"llvmorg-{LLVM_VERSION}/llvm-project-{LLVM_VERSION}.src.tar.xz",
                     "fb50b1eac93ddeb3aa8dab4cfe324dff74f4a9c2bdee6160c9e36188f8d06a6e"),
    "cmake": ("https://github.com/Kitware/CMake/releases/download/v4.4.5/cmake-4.4.5-windows-x86_64.zip",
              "326c826486d46a23cf9d5a1c9ee3a567d427bdd02c4a34071937a2a675cff004"),
    "ninja": ("https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-win.zip",
              "07fc8261b42b20e71d1720b39068c2e14ffcee6396b76fb7a795fb460b78dc65"),
}
# Parts of llvm-project that are unpacked (tests and benchmarks are not).
LLVM_PARTS = ("llvm", "clang", "lld", "cmake", "third-party", "libcxx", "libcxxabi", "libunwind",
              "runtimes", "libc", "compiler-rt")
LLVM_SKIP = ("/test/", "/unittests/", "/benchmarks/")


def say(msg):
    print(msg, flush=True)


def run(cmd, cwd=None, env_extra=None):
    e = dict(os.environ)
    if env_extra:
        e.update(env_extra)
    say("  $ " + " ".join(str(c) for c in cmd))
    r = subprocess.run([str(c) for c in cmd], cwd=cwd, env=e)
    if r.returncode != 0:
        sys.exit(f"error: command failed ({r.returncode})")


def download(name):
    url, digest = PINS[name]
    dl = TP / "dl"
    dl.mkdir(parents=True, exist_ok=True)
    out = dl / url.rsplit("/", 1)[1]
    if name == "ninja":
        out = dl / "ninja-win-1.13.2.zip"
    if out.exists() and hashlib.sha256(out.read_bytes()).hexdigest() == digest:
        return out
    say(f"{name}: downloading {url}")
    req = urllib.request.Request(url, headers={"User-Agent": "aurora-os-build"})
    with urllib.request.urlopen(req, timeout=600) as r:
        data = r.read()
    got = hashlib.sha256(data).hexdigest()
    if got != digest:
        sys.exit(f"error: {name}: SHA-256 {got}, expected {digest}")
    out.write_bytes(data)
    say(f"{name}: verified sha256 {digest[:16]}...")
    return out


def fetch():
    stamp = LLVM_SRC / ".verified"
    if not (stamp.exists() and stamp.read_text().strip() == PINS["llvm-project"][1]):
        arc = download("llvm-project")
        say(f"llvm-project: unpacking {', '.join(LLVM_PARTS)} (without tests)")
        top = f"llvm-project-{LLVM_VERSION}.src"
        with tarfile.open(arc, "r:xz") as tf:
            for m in tf:
                parts = m.name.split("/")
                if m.name.startswith("/") or ".." in parts or parts[0] != top:
                    sys.exit(f"error: unsafe path in llvm-project: {m.name}")
                if len(parts) < 2 or parts[1] not in LLVM_PARTS or any(s in m.name + "/" for s in LLVM_SKIP):
                    continue
                if m.issym() or m.islnk():
                    continue
                out = TP / m.name
                if m.isdir():
                    out.mkdir(parents=True, exist_ok=True)
                elif m.isfile():
                    out.parent.mkdir(parents=True, exist_ok=True)
                    out.write_bytes(tf.extractfile(m).read())
        stamp.write_text(PINS["llvm-project"][1] + "\n")
    if env.IS_WINDOWS:
        for name, d in (("cmake", TP / "cmake-4.4.5-windows-x86_64"), ("ninja", TP / "ninja-1.13.2")):
            if (d / ".verified").exists():
                continue
            arc = download(name)
            with zipfile.ZipFile(arc) as zf:
                for n in zf.namelist():
                    if n.startswith("/") or ".." in n.split("/"):
                        sys.exit(f"error: unsafe path in {name}: {n}")
                zf.extractall(TP if name == "cmake" else d)
            (d / ".verified").write_text(PINS[name][1] + "\n")


def cmake_bin():
    if env.IS_WINDOWS:
        return TP / "cmake-4.4.5-windows-x86_64" / "bin" / "cmake.exe"
    return shutil.which("cmake") or sys.exit("error: cmake not found")


def ninja_bin():
    if env.IS_WINDOWS:
        return TP / "ninja-1.13.2" / "ninja.exe"
    return shutil.which("ninja") or sys.exit("error: ninja not found")


def host_cxx():
    """A host C/C++ compiler pair for building the host LLVM."""
    cc = env.host_cc()
    if not cc:
        sys.exit("error: no host C compiler")
    d = Path(cc).parent
    for cxx in ("x86_64-w64-mingw32-clang++", "clang++", "c++", "g++"):
        p = d / (cxx + env.EXE)
        if p.exists():
            return cc, str(p)
    return cc, shutil.which("clang++") or shutil.which("c++")


def path_env():
    return {"PATH": os.pathsep.join([str(Path(ninja_bin()).parent), str(Path(host_cxx()[0]).parent),
                                     os.environ.get("PATH", "")])}


COMMON_LLVM = [
    "-DCMAKE_BUILD_TYPE=Release",
    "-DLLVM_TARGETS_TO_BUILD=X86",
    "-DLLVM_INCLUDE_TESTS=OFF", "-DLLVM_INCLUDE_BENCHMARKS=OFF", "-DLLVM_INCLUDE_EXAMPLES=OFF",
    "-DLLVM_INCLUDE_DOCS=OFF",
    "-DLLVM_ENABLE_ZLIB=OFF", "-DLLVM_ENABLE_ZSTD=OFF", "-DLLVM_ENABLE_LIBXML2=OFF",
    "-DCLANG_ENABLE_STATIC_ANALYZER=OFF", "-DCLANG_ENABLE_ARCMT=OFF",
    f"-DLLVM_FORCE_VC_REPOSITORY=https://github.com/llvm/llvm-project",
    f"-DLLVM_FORCE_VC_REVISION={LLVM_REVISION}",
]


def host_llvm():
    fetch()
    cc, cxx = host_cxx()
    b = BUILD / "host-llvm"
    b.mkdir(parents=True, exist_ok=True)
    if not (b / "build.ninja").exists():
        run([cmake_bin(), "-G", "Ninja", LLVM_SRC / "llvm", f"-DCMAKE_C_COMPILER={cc}", f"-DCMAKE_CXX_COMPILER={cxx}",
             "-DCMAKE_EXE_LINKER_FLAGS=-static", "-DLLVM_ENABLE_PROJECTS=clang;lld",
             "-DLLVM_WINDOWS_PREFER_FORWARD_SLASH=ON"] + COMMON_LLVM, cwd=b, env_extra=path_env())
    run([ninja_bin(), "llvm-tblgen", "clang-tblgen", "llvm-min-tblgen", "clang", "lld", "llvm-ar",
         "llvm-ranlib", "llvm-objcopy", "llvm-strings", "llvm-objdump", "llvm-nm"], cwd=b, env_extra=path_env())


def hbin(name):
    return env.HOST_LLVM_BIN / (name + env.EXE)


# ---- compiler-rt builtins ---------------------------------------------------------

def cmake_list(text, name):
    i = text.index(f"set({name}\n")
    body = text[i + len(name) + 5:text.index(")", i)]
    return [w for w in body.split() if not w.startswith("${") and not w.startswith("#")]


def builtins():
    userland.ensure_sysroot()
    src = LLVM_SRC / "compiler-rt" / "lib" / "builtins"
    text = (src / "CMakeLists.txt").read_text()
    generic = cmake_list(text, "GENERIC_SOURCES") + cmake_list(text, "GENERIC_TF_SOURCES") + \
        cmake_list(text, "x86_80_BIT_SOURCES")
    arch = ["cpu_model/x86.c", "i386/fp_mode.c", "x86_64/floatdidf.c", "x86_64/floatdisf.c",
            "x86_64/floatundidf.S", "x86_64/floatundisf.S", "x86_64/floatdixf.c", "x86_64/floatundixf.S"]
    overridden = {Path(a).stem for a in arch}
    files = [g for g in generic if Path(g).stem not in overridden and g != "apple_versioning.c"] + arch
    seen = []
    for f in files:
        if f not in seen:
            seen.append(f)
    objdir = TOOLCHAIN / "builtins-obj"
    if objdir.exists():
        shutil.rmtree(objdir)
    objdir.mkdir(parents=True)
    flags = userland.target_flags(["-std=c11", "-w", "-fno-builtin", "-fvisibility=hidden",
                                   "-DCOMPILER_RT_HAS_FLOAT16", "-I", src.as_posix()])
    jobs = [(src / f, objdir / (f.replace("/", "_") + ".o"), flags) for f in seen]
    say(f"  BUILTINS compiling {len(jobs)} compiler-rt sources")
    userland.compile_many(str(hbin("clang")), jobs, "compiler-rt builtins")
    userland.archive([j[1] for j in jobs], SYSROOT / "lib" / "libclang_rt.builtins.a")
    # Ports link -lpthread, -ldl, -lrt out of habit: everything is in libc
    # and libaurora on Aurora, so these are empty archives.
    for name in ("pthread", "dl", "rt"):
        out = SYSROOT / "lib" / f"lib{name}.a"
        if out.exists():
            out.unlink()
        run([hbin("llvm-ar"), "rcs", out])


# ---- libc++ ------------------------------------------------------------------------

def toolchain_defs(cxx_runtime):
    return [f"-DCMAKE_TOOLCHAIN_FILE={(ROOT / 'tools/toolchain/aurora.cmake').as_posix()}",
            f"-DAURORA_SYSROOT={SYSROOT.as_posix()}",
            f"-DAURORA_LDSCRIPT={(ROOT / 'user/linker.ld').as_posix()}",
            f"-DAURORA_LLVM_BIN={env.HOST_LLVM_BIN.as_posix()}",
            f"-DAURORA_CXX_RUNTIME={'ON' if cxx_runtime else 'OFF'}"]


def runtimes():
    b = TOOLCHAIN / "runtimes"
    b.mkdir(parents=True, exist_ok=True)
    defs = toolchain_defs(False) + [
        "-DCMAKE_BUILD_TYPE=Release",
        f"-DCMAKE_INSTALL_PREFIX={SYSROOT.as_posix()}",
        "-DLLVM_ENABLE_RUNTIMES=libcxx;libcxxabi", "-DRUNTIMES_USE_LIBC=newlib",
        "-DLIBCXX_ENABLE_SHARED=OFF", "-DLIBCXX_ENABLE_STATIC=ON",
        "-DLIBCXX_ENABLE_EXCEPTIONS=OFF", "-DLIBCXX_ENABLE_RTTI=ON",
        "-DLIBCXX_HAS_PTHREAD_API=ON", "-DLIBCXX_ENABLE_THREADS=ON",
        "-DLIBCXX_ENABLE_FILESYSTEM=ON",
        # newlib's ctype masks are signed chars; libc++'s regex tables narrow
        # them (std::regex is unused by LLVM; D-1.1-3).
        "-DAURORA_EXTRA_CXXFLAGS=-Wno-c++11-narrowing", "-DLIBCXX_ENABLE_RANDOM_DEVICE=ON",
        "-DLIBCXX_ENABLE_LOCALIZATION=ON", "-DLIBCXX_ENABLE_WIDE_CHARACTERS=ON",
        "-DLIBCXX_ENABLE_TIME_ZONE_DATABASE=OFF",
        "-DLIBCXX_INCLUDE_BENCHMARKS=OFF", "-DLIBCXX_INCLUDE_TESTS=OFF",
        "-DLIBCXX_CXX_ABI=libcxxabi", "-DLIBCXX_ENABLE_STATIC_ABI_LIBRARY=OFF",
        "-DLIBCXX_USE_COMPILER_RT=ON", "-DLIBCXXABI_USE_COMPILER_RT=ON",
        "-DLIBCXX_SHARED_OUTPUT_NAME=c++-shared", "-DLIBCXXABI_SHARED_OUTPUT_NAME=c++abi-shared",
        "-DLIBCXXABI_ENABLE_SHARED=OFF", "-DLIBCXXABI_ENABLE_STATIC=ON",
        "-DLIBCXXABI_ENABLE_EXCEPTIONS=OFF", "-DLIBCXXABI_ENABLE_THREADS=ON",
        "-DLIBCXXABI_HAS_PTHREAD_API=ON", "-DLIBCXXABI_USE_LLVM_UNWINDER=OFF",
        "-DLIBCXXABI_INCLUDE_TESTS=OFF", "-DLIBCXXABI_BAREMETAL=OFF",
        "-DLIBCXX_INSTALL_INCLUDE_DIR=include/c++/v1", "-DLIBCXX_INSTALL_LIBRARY_DIR=lib",
        "-DLIBCXXABI_INSTALL_LIBRARY_DIR=lib",
    ]
    if not (b / "build.ninja").exists():
        run([cmake_bin(), "-G", "Ninja", LLVM_SRC / "runtimes"] + defs, cwd=b, env_extra=path_env())
    run([ninja_bin(), "install-cxx", "install-cxxabi"], cwd=b, env_extra=path_env())


# ---- LLVM for Aurora --------------------------------------------------------------

AURORA_TOOLS = ["clang", "lld", "llvm-ar", "llvm-tblgen", "clang-tblgen", "llvm-min-tblgen", "clang-resource-headers"]


def aurora_llvm():
    b = TOOLCHAIN / "aurora-llvm"
    b.mkdir(parents=True, exist_ok=True)
    defs = toolchain_defs(True) + COMMON_LLVM + [
        "-DLLVM_ENABLE_PROJECTS=clang;lld",
        f"-DLLVM_NATIVE_TOOL_DIR={env.HOST_LLVM_BIN.as_posix()}",
        "-DLLVM_TABLEGEN=" + hbin("llvm-tblgen").as_posix(),
        "-DCLANG_TABLEGEN=" + hbin("clang-tblgen").as_posix(),
        "-DLLVM_HOST_TRIPLE=x86_64-unknown-none-elf",
        "-DLLVM_DEFAULT_TARGET_TRIPLE=x86_64-unknown-none-elf",
        "-DLLVM_ENABLE_THREADS=ON", "-DLLVM_ENABLE_PIC=OFF", "-DLLVM_BUILD_STATIC=ON",
        "-DLLVM_ENABLE_PLUGINS=OFF", "-DLLVM_ENABLE_TERMINFO=OFF", "-DLLVM_ENABLE_LIBEDIT=OFF",
        "-DLLVM_ENABLE_LIBPFM=OFF", "-DLLVM_ENABLE_BACKTRACES=OFF", "-DLLVM_ENABLE_CRASH_OVERRIDES=OFF",
        "-DLLVM_ENABLE_UNWIND_TABLES=OFF", "-DLLVM_ENABLE_EH=OFF", "-DLLVM_ENABLE_RTTI=OFF",
        "-DLLVM_BUILD_TOOLS=OFF", "-DLLVM_BUILD_UTILS=OFF", "-DCLANG_BUILD_TOOLS=OFF",
        "-DCLANG_ENABLE_OBJC_REWRITER=OFF", "-DCLANG_PLUGIN_SUPPORT=OFF",
        "-DCLANG_DEFAULT_LINKER=lld", "-DCLANG_DEFAULT_RTLIB=compiler-rt",
        "-DHAVE_CXX_ATOMICS_WITHOUT_LIB=ON", "-DHAVE_CXX_ATOMICS64_WITHOUT_LIB=ON",
        "-DLLVM_ENABLE_PER_TARGET_RUNTIME_DIR=OFF",
    ]
    if not (b / "build.ninja").exists():
        run([cmake_bin(), "-G", "Ninja", LLVM_SRC / "llvm"] + defs, cwd=b, env_extra=path_env())
    jobs = os.environ.get("AURORA_TOOLCHAIN_JOBS")
    run([ninja_bin()] + (["-j", jobs] if jobs else []) + AURORA_TOOLS, cwd=b, env_extra=path_env())


# ---- the package that goes into /work/toolchain on Aurora ------------------------------

PACKAGE = TOOLCHAIN / "package"
GUEST_TC = "/work/toolchain"  # where tools/selfhost_test.py unpacks it


def package():
    """build/toolchain/package: bin/{clang,ld.lld,llvm-ar} (Aurora programs),
    clang's resource headers, a sysroot for native tools (abt, limine), the
    clang configuration file for that sysroot and config.mk for build.mk."""
    b = TOOLCHAIN / "aurora-llvm" / "bin"
    if PACKAGE.exists():
        shutil.rmtree(PACKAGE)
    (PACKAGE / "bin").mkdir(parents=True)
    # clang++ and ld.lld are the same programs under other names on most
    # systems; Aurora has no links, so they are copies (LLVM picks its
    # personality from argv[0]).
    for src, dst in (("clang", "clang"), ("lld", "ld.lld"), ("llvm-ar", "llvm-ar")):
        shutil.copyfile(b / src, PACKAGE / "bin" / dst)
    res = TOOLCHAIN / "aurora-llvm" / "lib" / "clang" / LLVM_VERSION.split(".")[0] / "include"
    if not res.exists():
        sys.exit(f"error: {res} missing (build the clang-resource-headers target)")
    shutil.copytree(res, PACKAGE / "lib" / "clang" / LLVM_VERSION.split(".")[0] / "include")
    sr = PACKAGE / "sysroot"
    shutil.copytree(SYSROOT / "include", sr / "include", ignore=shutil.ignore_patterns("c++"))
    (sr / "lib").mkdir(parents=True)
    for n in ("crt0.o", "libaurora.a", "libc.a", "libm.a", "libclang_rt.builtins.a"):
        shutil.copyfile(SYSROOT / "lib" / n, sr / "lib" / n)
    shutil.copyfile(ROOT / "user" / "linker.ld", sr / "lib" / "linker.ld")
    t = GUEST_TC
    cfg = "\n".join([
        "# clang configuration for native Aurora programs (tools/toolchain.py package)",
        "--target=x86_64-unknown-none-elf", "-D__aurora__", "-fPIE", "-fno-stack-protector",
        "-nostdlibinc", f"-isystem {t}/sysroot/include", "-nostdlib", "-fuse-ld=lld",
        "-Wl,-static,-pie,--no-dynamic-linker,-z,text,-z,norelro,-z,max-page-size=0x1000,-z,noexecstack,"
        f"--build-id=none,--hash-style=sysv,-T,{t}/sysroot/lib/linker.ld",
        f"{t}/sysroot/lib/crt0.o",
        f"-Wl,--start-group,{t}/sysroot/lib/libaurora.a,{t}/sysroot/lib/libc.a,{t}/sysroot/lib/libm.a,"
        f"{t}/sysroot/lib/libclang_rt.builtins.a,--end-group", ""])
    (PACKAGE / "native.cfg").write_bytes(cfg.encode())
    mk = "\n".join([
        "# build.mk settings for the Aurora toolchain (tools/toolchain.py package)",
        f"CLANG := {t}/bin/clang", f"LLD := {t}/bin/ld.lld", f"LLVM_AR := {t}/bin/llvm-ar",
        f"HOSTCC := {t}/bin/clang --config={t}/native.cfg", "SHELL := /system/bin/sh", ""])
    (PACKAGE / "config.mk").write_bytes(mk.encode())
    size = sum(p.stat().st_size for p in PACKAGE.rglob("*") if p.is_file())
    say(f"  PACKAGE {PACKAGE} ({size / 1e6:.1f} MB)")


def main():
    cmds = {"fetch": fetch, "host-llvm": host_llvm, "builtins": builtins, "runtimes": runtimes,
            "aurora-llvm": aurora_llvm, "package": package}
    if len(sys.argv) != 2 or (sys.argv[1] not in cmds and sys.argv[1] != "all"):
        sys.exit(__doc__)
    if sys.argv[1] == "all":
        for name in ("fetch", "host-llvm", "builtins", "runtimes", "aurora-llvm", "package"):
            cmds[name]()
    else:
        cmds[sys.argv[1]]()


if __name__ == "__main__":
    main()
