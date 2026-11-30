#!/usr/bin/env python3
"""Integration of 1.1: the Aurora toolchain package with its programs
relinked against the current sysroot.

clang, ld.lld and llvm-ar linked against 1.1's libaurora die at their first
instruction (a jump to address 0) on the merged kernel; linked again with
today's crt0.o, libaurora.a, libc.a and libm.a they run. This links them
again from an existing aurora-llvm build (objects and libraries, read only;
the commands are its build.ninja's) and writes a new package: the old
package with the three programs and the sysroot's crt0/libaurora/libc/libm
and headers replaced. Nothing is recompiled.

    python tools/selfhost/relink_toolchain.py AURORA_LLVM OLD_PACKAGE OLD_SYSROOT NEW_PACKAGE

AURORA_LLVM: the aurora-llvm build directory (tools/toolchain.py); OLD_SYSROOT:
the sysroot it was built against (libc++, libc++abi, the builtins and the
empty -lpthread archive come from there); the new C libraries and headers
come from this checkout's build/sysroot (tools/build.py builds it).
"""
import re
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import aurora_env as env  # noqa: E402

ROOT = env.ROOT
NEW_SYSROOT = env.BUILD / "sysroot"
PROGRAMS = {"clang": "clang", "lld": "ld.lld", "llvm-ar": "llvm-ar"}  # build target: package name


def main():
    if len(sys.argv) != 5:
        sys.exit(__doc__)
    b, old_pkg, old, new_pkg = map(Path, sys.argv[1:])
    old, new = old.resolve(), NEW_SYSROOT.resolve()
    text = (b / "build.ninja").read_text()
    if new_pkg.exists():
        shutil.rmtree(new_pkg)
    shutil.copytree(old_pkg, new_pkg)
    for t, name in PROGRAMS.items():
        m = re.search(r"^build bin/%s: \S+ (.*?)(?: \||$)" % re.escape(t), text, re.M)
        blk = text[m.end():text.index("\n\n", m.end())]
        var = dict(re.findall(r"^  (\w+) = (.*)$", blk, re.M))
        link_flags = [f for f in var["LINK_FLAGS"].split() if "dependency-file" not in f and f != "-Xlinker"]
        cmd = ([str(env.HOST_LLVM_BIN / ("clang++" + env.EXE)), "--target=x86_64-unknown-none-elf"]
               + var["FLAGS"].split() + link_flags
               + ["-nostdlib", "-fuse-ld=lld", "-L" + (old / "lib").as_posix(),
                  "-Wl,-static,-pie,--no-dynamic-linker,-z,text,-z,norelro,-z,max-page-size=0x1000,-z,noexecstack,"
                  "--build-id=none,--hash-style=sysv,--no-undefined",
                  "-Wl,-T," + (ROOT / "user/linker.ld").as_posix(), (new / "lib/crt0.o").as_posix()]
               + m.group(1).split() + ["-o", str((new_pkg / "bin" / name).resolve())]
               + var.get("LINK_LIBRARIES", "").split() + ["-Wl,--start-group"]
               + [(old / "lib" / n).as_posix() for n in ("libc++.a", "libc++abi.a")]
               + [(new / "lib" / n).as_posix() for n in ("libaurora.a", "libc.a", "libm.a")]
               + [(old / "lib/libclang_rt.builtins.a").as_posix(), "-Wl,--end-group"])
        print(f"  RELINK {name}")
        if subprocess.run(cmd, cwd=b).returncode:
            sys.exit(f"error: linking {name} failed")
    lib = new_pkg / "sysroot" / "lib"
    for n in ("crt0.o", "libaurora.a", "libc.a", "libm.a"):
        shutil.copyfile(new / "lib" / n, lib / n)
    shutil.rmtree(new_pkg / "sysroot" / "include")
    shutil.copytree(new / "include", new_pkg / "sysroot" / "include", ignore=shutil.ignore_patterns("c++"))
    print(f"wrote {new_pkg}")


if __name__ == "__main__":
    main()
