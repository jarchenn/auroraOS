"""1.5: the Dropbear SSH port (D-1.5-10).

Dropbear 2026.94 (tools/fetch_deps.py, SHA-256 from the release's
SHA256SUM) is compiled from its sources directly, like newlib and Lua: the
object lists come from its own Makefile.in files (Dropbear's, libtomcrypt's
and libtommath's); its configure script is never run. Aurora supplies
config.h and localoptions.h (user/ports/dropbear) and generates
default_options_guard.h the way Dropbear's ifndef_wrapper.sh does.

Built: dbclient (the SSH client) and dropbearkey; since the SSH server
work (D-SSH-1) also dropbear (the server) and scp. Every object is compiled
with both DROPBEAR_SERVER and DROPBEAR_CLIENT, as Dropbear's Makefile does
when it builds both. The server's pty code is Aurora's own
(user/ports/dropbear/sshpty.c) and its password check goes to the kernel
(aurora_port.c, tools/patches/dropbear-2026.94.py). Randomness: Dropbear
seeds its PRNG from getrandom() (HAVE_GETRANDOM), Aurora's SYS_GETRANDOM,
which since the merge with 0.9 is the kernel CSPRNG (blocks until seeded).
"""
import re
import subprocess
import sys
from pathlib import Path

import aurora_env as env
import fetch_deps

ROOT = env.ROOT
PORT_DIR = ROOT / "user" / "ports" / "dropbear"

COMMON = ["dbutil", "buffer", "dbhelpers", "dss", "bignum", "signkey", "rsa", "dbrandom", "queue", "atomicio",
          "compat", "fake-rfc2553", "ltc_prng", "ecc", "ecdsa", "sk-ecdsa", "crypto_desc", "curve25519", "ed25519",
          "sk-ed25519", "dbmalloc", "dbctype", "gensignkey", "gendss", "genrsa", "gened25519"]
CLISVR = ["common-session", "packet", "common-algo", "common-kex", "common-channel", "common-chansession",
          "termcodes", "loginrec", "tcp-accept", "listener", "process-packet", "dh_groups", "common-runopts",
          "circbuffer", "list", "netio", "chachapoly", "gcm", "kex-x25519", "kex-dh", "kex-ecdh", "kex-pqhybrid",
          "sntrup761", "mlkem768"]
CLI = ["cli-main", "cli-auth", "cli-authpasswd", "cli-kex", "cli-session", "cli-runopts", "cli-chansession",
       "cli-authpubkey", "cli-tcpfwd", "cli-channel", "cli-authinteract", "cli-agentfwd", "cli-readconf"]
KEY = ["dropbearkey"]
SVR = ["svr-kex", "svr-auth", "svr-authpasswd", "svr-authpubkey", "svr-authpubkeyoptions", "svr-session",
       "svr-service", "svr-chansession", "svr-runopts", "svr-agentfwd", "svr-main", "svr-x11fwd", "svr-forward",
       "svr-tcpfwd", "svr-streamfwd", "svr-authpam"]
PORT_SVR = ["sshpty", "aurora_port"]  # Aurora's own sources (PORT_DIR)
SCP = ["scp", "progressmeter", "atomicio", "scpmisc", "compat", "dbctype"]


def makefile_objects(mk: Path):
    """The OBJECTS= list of a Makefile.in (continuation lines joined)."""
    text = mk.read_text(errors="replace").replace("\\\n", " ")
    m = re.search(r"^OBJECTS\s*=(.*)$", text, re.M)
    if not m:
        sys.exit(f"error: no OBJECTS in {mk}")
    return [o for o in m.group(1).split() if o.endswith(".o")]


def guard_header(default_options: Path) -> str:
    """default_options_guard.h: every '#define X Y' wrapped in #ifndef X
    (Dropbear's src/ifndef_wrapper.sh, in Python)."""
    out = []
    for line in default_options.read_text(errors="replace").splitlines():
        m = re.match(r"^( *#define ([^ ]+) .*)$", line)
        if m:
            out += [f"#ifndef {m.group(2)}", m.group(1), "#endif"]
        else:
            out.append(line)
    return "\n".join(out) + "\n"


def build(variant: str, target_flags, compile_many, link_program, sysroot: Path, archive=None) -> dict:
    src_root = fetch_deps.source_dir("dropbear")
    if not (src_root / ".verified").exists():
        sys.exit("error: Dropbear sources missing; run `make deps` (tools/fetch_deps.py)")
    cc = env.require("clang", env.clang())
    objdir = env.BUILD / variant / "ports" / "dropbear"
    gen = objdir / "gen"
    gen.mkdir(parents=True, exist_ok=True)
    guard = guard_header(src_root / "src" / "default_options.h")
    gp = gen / "default_options_guard.h"
    if not gp.exists() or gp.read_text() != guard:
        gp.write_text(guard)
    src = src_root / "src"
    ltc = src_root / "libtomcrypt"
    ltm = src_root / "libtommath"
    inc = ["-include", (PORT_DIR / "aurora_compat.h").as_posix(), "-I", str(PORT_DIR), "-I", str(gen),
           "-I", str(src), "-I", str(ltc / "src" / "headers"), "-I", str(ltm)]
    # MP_32BIT: 32-bit libtommath digits, so no 128-bit division helper
    # (__udivti3) is needed; the libc has no compiler-rt builtins.
    base = target_flags(["-std=gnu99", "-w", "-DDROPBEAR_CLIENT", "-DDROPBEAR_SERVER", "-DLOCALOPTIONS_H_EXISTS", "-D_GNU_SOURCE",
                         "-DMP_32BIT"] + inc)
    ltc_flags = base + ["-DLTC_SOURCE", "-DLTM_DESC", "-DUSE_LTM"]
    stamp = objdir / "flags.txt"
    deps = sorted(PORT_DIR.glob("*.h")) + sorted(PORT_DIR.glob("*.c"))
    line = " ".join(base) + "".join(p.read_text() for p in deps) + (sysroot / "lib" / "aurora.stamp").read_text() + guard
    force = not stamp.exists() or stamp.read_text() != line
    jobs, ltc_objs, ltm_objs, objs = [], [], [], {}

    def want(srcf: Path, obj: Path, flags):
        if force or not obj.exists() or obj.stat().st_mtime < srcf.stat().st_mtime:
            jobs.append((srcf, obj, flags))
        return obj

    for o in makefile_objects(ltc / "Makefile.in"):
        rel = o[:-2]
        if rel == "src/ciphers/aes/aes_enc":
            ltc_objs.append(want(ltc / "src/ciphers/aes/aes.c", objdir / "ltc" / (rel.replace("/", "_") + ".o"),
                                 ltc_flags + ["-DENCRYPT_ONLY"]))
            continue
        ltc_objs.append(want(ltc / (rel + ".c"), objdir / "ltc" / (rel.replace("/", "_") + ".o"), ltc_flags))
    for o in makefile_objects(ltm / "Makefile.in"):
        ltm_objs.append(want(ltm / (o[:-2] + ".c"), objdir / "ltm" / o, base))
    for name in sorted(set(COMMON + CLISVR + CLI + KEY + SVR + SCP)):
        objs[name] = want(src / (name + ".c"), objdir / "db" / (name + ".o"), base)
    for name in PORT_SVR:
        objs[name] = want(PORT_DIR / (name + ".c"), objdir / "db" / (name + ".o"), base)
    objs["dbselftest"] = want(PORT_DIR / "dbselftest.c", objdir / "db" / "dbselftest.o", base)
    if jobs:
        print(f"  DROPBEAR compiling {len(jobs)} sources ({src_root.name})")
        compile_many(cc, jobs, "dropbear")
    stamp.write_text(line)
    # Archives keep the link command short (Windows' command-line limit).
    libs = []
    for name, group in (("libtomcrypt.a", ltc_objs), ("libtommath.a", ltm_objs)):
        a = objdir / name
        if not a.exists() or any(o.stat().st_mtime > a.stat().st_mtime for o in group):
            archive(group, a)
        libs.append(a)
    script = ROOT / "user" / "linker.ld"
    syslibs = [sysroot / "lib" / n for n in ("crt0.o", "libaurora.a", "libc.a", "libm.a")]
    out = {}
    for prog, names in (("dbclient", COMMON + CLISVR + CLI), ("dropbearkey", COMMON + KEY),
                        ("dbselftest", COMMON + ["dbselftest"]), ("dropbear", COMMON + CLISVR + SVR + PORT_SVR),
                        ("scp", SCP + ["aurora_port"])):
        elf = env.BUILD / variant / "user" / prog
        pobjs = [objs[n] for n in names] + libs
        if not elf.exists() or any(d.stat().st_mtime > elf.stat().st_mtime for d in pobjs + syslibs + [script]):
            print(f"  ULD    {prog}")
            link_program(pobjs, elf, script)
        out[prog] = elf
    return out


def license_text() -> bytes:
    root = fetch_deps.source_dir("dropbear")
    parts = [b"Dropbear SSH 2026.94 (https://matt.ucc.asn.au/dropbear/dropbear.html): dropbear, dbclient,\n"
             b"dropbearkey, scp, dbselftest, with its bundled libtomcrypt and libtommath.\n\n", (root / "LICENSE").read_bytes()]
    for lib in ("libtomcrypt", "libtommath"):
        parts += [f"\n\n----- {lib}/LICENSE -----\n\n".encode(), (root / lib / "LICENSE").read_bytes()]
    return b"".join(parts)
