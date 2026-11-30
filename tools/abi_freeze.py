#!/usr/bin/env python3
"""Machine-checkable description of Aurora's stable interfaces (1.0b).

Reads the headers that define the user/kernel ABI and the IPC protocols,

  kernel/include/abi/aurora_abi.h   system calls, errno values, flags, structures
  user/gui/include/gui/proto.h      display-server protocol (windows, surfaces,
                                    clipboard, drag and drop, accessibility, login)
  user/bin/mixproto.h               audio-service protocol

compiles a probe program with the host C compiler that prints, for every
structure, its size, alignment and the offset and size of every member
(members of nested anonymous structures included), and the value of every
enum constant and integer macro, and writes them as a table of checks:

  tests/abi/abi-<VERSION>.h      (aurora_abi.h)
  tests/abi/proto-<VERSION>.h    (proto.h and mixproto.h)

Each line is one macro call, ABI_SIZE / ABI_ALIGN / ABI_OFF / ABI_CONST,
which turns into a _Static_assert where the table is included: in the
kernel (kernel/core/abi_frozen.c), in libc (user/libc/src/abi_check.c),
in the display protocol code (user/gui/common/proto.c) and in the host
test tests/host/test_abi.c. A frozen table is never regenerated: 1.x
releases add a new table for what they add. Changing or removing anything
a frozen table lists therefore fails the build.

  abi_freeze.py --write 1.0     write the 1.0 tables (done once, at the freeze)
  abi_freeze.py --check         every frozen line still holds (the probe's
                                current output contains it); lists what is
                                new since the newest table; run by `make test`
  abi_freeze.py --holes         structures with implicit padding
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import aurora_env as env  # noqa: E402

TABLES = ROOT / "tests" / "abi"
SETS = {
    "abi": [ROOT / "kernel/include/abi/aurora_abi.h"],
    "proto": [ROOT / "user/gui/include/gui/proto.h", ROOT / "user/bin/mixproto.h"],
}
# End-of-range markers grow when 1.x adds an entry, so they are not frozen
# (SYS_COUNT*, AURORA_HT_COUNT, AURORA_RLIMIT_COUNT, A11Y_NROLES); neither are the
# minor version numbers, which 1.x raises (AURORA_ABI_MINOR, AURORA_ABI_VERSION,
# PROTO_MINOR, PROTO_VERSION; the major numbers are frozen).
NOT_FROZEN = re.compile(r"^SYS_COUNT|_COUNT$|_NROLES$|_MINOR$|^AURORA_ABI_VERSION$|^PROTO_VERSION$")
# Members named spare*, reserved* or pad* are room: their offsets are not
# frozen (1.x may turn them into fields), the size of their structure is.
SPARE = re.compile(r"^(spare|reserved|pad)\w*$")
INCLUDES = [ROOT / "kernel/include/abi", ROOT / "user/gui/include", ROOT / "user/bin"]


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", " ", text)


def macros(text):
    out = []
    for m in re.finditer(r"^#define\s+([A-Za-z_]\w*)(\(?)[ \t]*([^\n]*)$", text, re.M):
        name, fn, val = m.group(1), m.group(2), m.group(3).strip()
        if fn or not val or val.startswith('"') or name.endswith("_H"):
            continue
        out.append(name)
    return out


def enums(text):
    out = []
    for m in re.finditer(r"\benum\s+\w*\s*\{(.*?)\}", text, re.S):
        for item in m.group(1).split(","):
            item = item.strip()
            if item:
                out.append(re.match(r"[A-Za-z_]\w*", item).group(0))
    return out


def split_top(body):
    """Splits a structure body into declarations at depth 0."""
    decls, depth, cur = [], 0, ""
    for ch in body:
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
        if ch == ";" and depth == 0:
            if cur.strip():
                decls.append(cur.strip())
            cur = ""
        else:
            cur += ch
    return decls


def members(body, prefix=""):
    """[(designator, flexible)] for a structure body."""
    out = []
    for d in split_top(body):
        d = re.sub(r"__attribute__\s*\(\(.*?\)\)", "", d).strip()
        m = re.match(r"(?:struct|union)\s*\{(.*)\}\s*(.*)$", d, re.S)
        if m:
            for decl in m.group(2).split(","):
                decl = decl.strip()
                name = re.match(r"\w+", decl).group(0)
                sub = name + ("[0]" if "[" in decl else "") + "."
                out.append((prefix + name, False))
                out += members(m.group(1), prefix + sub)
            continue
        # "type a, b[3], *c" -- the first declarator follows the type words
        words = re.match(r"((?:(?:const|unsigned|signed|struct|enum)\s+)*[A-Za-z_]\w*)\s+(.*)$", d, re.S)
        if not words:
            raise SystemExit(f"abi_freeze: cannot parse member {d!r}")
        for decl in words.group(2).split(","):
            decl = decl.strip().lstrip("*").strip()
            name = re.match(r"\w+", decl).group(0)
            out.append((prefix + name, decl.endswith("[]")))
    return out


def structs(text):
    out = {}
    for m in re.finditer(r"^struct\s+(\w+)\s*\{", text, re.M):
        i, depth = m.end(), 1
        while depth:
            depth += {"{": 1, "}": -1}.get(text[i], 0)
            i += 1
        out[m.group(1)] = members(text[m.end():i - 1])
    return out


def probe(files, keep_spare=False):
    cc = env.require("host-cc", env.host_cc())
    # no <stdio.h>: Windows' stdio defines SYS_OPEN
    lines = ["#include <stddef.h>", "#include <stdalign.h>", "int printf(const char *, ...);", "int puts(const char *);"]
    def inc(f):
        for d in INCLUDES:
            if d in f.parents:
                return f.relative_to(d).as_posix()
        return f.name
    lines += [f'#include "{inc(f)}"' for f in files]
    lines += ["int main(void) {"]
    for f in files:
        text = strip_comments(f.read_text(encoding="utf-8"))
        rel = f.relative_to(ROOT).as_posix()
        lines.append(f'puts("/* {rel} */");')
        for name, mem in structs(text).items():
            t = f"struct {name}"
            lines.append(f'printf("ABI_SIZE({name}, %llu)\\n", (unsigned long long)sizeof({t}));')
            lines.append(f'printf("ABI_ALIGN({name}, %llu)\\n", (unsigned long long)alignof({t}));')
            for des, flex in mem:
                if not keep_spare and SPARE.match(des.split(".")[-1]):
                    continue  # room that 1.x may give a meaning; the structure's size stays frozen
                if flex:
                    lines.append(f'printf("ABI_OFF0({name}, {des}, %llu)\\n", (unsigned long long)offsetof({t}, {des}));')
                else:
                    lines.append(f'printf("ABI_OFF({name}, {des}, %llu, %llu)\\n", (unsigned long long)offsetof({t}, {des}), '
                                 f'(unsigned long long)sizeof((({t} *)0)->{des}));')
        for name in enums(text) + macros(f.read_text(encoding="utf-8")):
            if NOT_FROZEN.search(name):
                continue
            lines.append(f'printf("ABI_CONST({name}, 0x%llxull)\\n", (unsigned long long)({name}));')
    lines += ["return 0;", "}"]
    with tempfile.TemporaryDirectory() as td:
        src = Path(td) / "abi_probe.c"
        exe = Path(td) / ("abi_probe" + env.EXE)
        src.write_text("\n".join(lines) + "\n")
        cmd = [cc, "-std=c11", "-w"] + [f"-I{p}" for p in INCLUDES] + [str(src), "-o", str(exe)]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            raise SystemExit("abi_freeze: probe did not compile:\n" + r.stderr[-4000:])
        return subprocess.run([str(exe)], capture_output=True, text=True, check=True).stdout.splitlines()


HEADER = """/* Frozen {what}, Aurora {ver} (1.0b). Generated once at the freeze by
 * tools/abi_freeze.py --write {ver}; never regenerate or edit it. Every line
 * must keep holding in every later 1.x build: the kernel, libc, the
 * display protocol code and tests/host/test_abi.c include this table and
 * fail to compile when a structure, member, number or constant it lists
 * changes or disappears. Additions go into a table of their own.
 *
 * ABI_SIZE(struct, bytes)                  sizeof
 * ABI_ALIGN(struct, bytes)                 alignment
 * ABI_OFF(struct, member, offset, bytes)   offsetof and member size
 * ABI_OFF0(struct, member, offset)         offsetof of a flexible array member
 * (members named spare*, reserved*, pad* are room for 1.x and not listed;
 * their structure's size is)
 * ABI_CONST(name, value)                   enum constant or integer macro
 */
#ifndef ABI_SIZE
#define ABI_SIZE(T, n) _Static_assert(sizeof(struct T) == (n), "ABI: sizeof(struct " #T ") changed");
#endif
#ifndef ABI_ALIGN
#define ABI_ALIGN(T, n) _Static_assert(_Alignof(struct T) == (n), "ABI: alignment of struct " #T " changed");
#endif
#ifndef ABI_OFF
#define ABI_OFF(T, f, o, n)                                                                            \\
    _Static_assert(__builtin_offsetof(struct T, f) == (o), "ABI: offset of " #T "." #f " changed");     \\
    _Static_assert(sizeof(((struct T *)0)->f) == (n), "ABI: size of " #T "." #f " changed");
#endif
#ifndef ABI_OFF0
#define ABI_OFF0(T, f, o) _Static_assert(__builtin_offsetof(struct T, f) == (o), "ABI: offset of " #T "." #f " changed");
#endif
#ifndef ABI_CONST
#define ABI_CONST(name, v) _Static_assert((unsigned long long)(name) == (v), "ABI: value of " #name " changed");
#endif
"""


def frozen_tables():
    return sorted(TABLES.glob("*-*.h"))


def cmd_write(ver):
    TABLES.mkdir(parents=True, exist_ok=True)
    for key, files in SETS.items():
        out = TABLES / f"{key}-{ver}.h"
        if out.exists():
            raise SystemExit(f"abi_freeze: {out.relative_to(ROOT)} exists; frozen tables are never rewritten")
        what = "system-call ABI" if key == "abi" else "IPC protocol layouts"
        # a later table lists only what the earlier ones do not (additions;
        # a grown structure's new ABI_SIZE line cannot happen: its old one is frozen)
        older = set()
        for t in TABLES.glob(f"{key}-*.h"):
            older |= set(t.read_text(encoding="utf-8").splitlines())
        body = [b for b in probe(files) if not b.startswith("ABI_") or b not in older]
        out.write_text(HEADER.format(what=what, ver=ver) + "\n".join(body) + "\n", encoding="utf-8", newline="\n")
        print(f"wrote {out.relative_to(ROOT)} ({sum(1 for b in body if b.startswith('ABI_'))} checks)")


def cmd_check(verbose):
    tables = frozen_tables()
    if not tables:
        raise SystemExit("abi_freeze: no frozen table in tests/abi")
    bad = 0
    current = {}
    for key, files in SETS.items():
        current[key] = set(probe(files))
    frozen_all = set()
    for t in tables:
        key = t.stem.split("-")[0]
        lines = [x for x in t.read_text(encoding="utf-8").splitlines() if x.startswith("ABI_")]
        frozen_all |= set(lines)
        missing = [x for x in lines if x not in current[key]]
        for x in missing:
            print(f"  CHANGED or REMOVED (frozen in {t.name}): {x}")
        bad += len(missing)
        print(f"{t.name}: {len(lines) - len(missing)}/{len(lines)} frozen checks hold")
    new = sorted(x for k in current for x in current[k] if x.startswith("ABI_") and x not in frozen_all)
    # a new member of an existing structure changes its ABI_SIZE line too;
    # that is caught above. New structures and constants are additions.
    print(f"additions since the newest table: {len(new)}")
    if verbose:
        for x in new:
            print("  + " + x)
    return 1 if bad else 0


def cmd_holes():
    for key, files in SETS.items():
        lines = probe(files, keep_spare=True)
        size, offs = {}, {}
        for x in lines:
            m = re.match(r"ABI_SIZE\((\w+), (\d+)\)", x)
            if m:
                size[m.group(1)] = int(m.group(2))
            m = re.match(r"ABI_OFF\((\w+), (\w+), (\d+), (\d+)\)", x)  # top-level members only
            if m:
                offs.setdefault(m.group(1), []).append((int(m.group(3)), int(m.group(4)), m.group(2)))
        for name, ms in offs.items():
            end, holes = 0, []
            for o, n, f in sorted(ms):
                if o > end:
                    holes.append(f"{o - end} B before {f}")
                end = max(end, o + n)
            if size[name] > end:
                holes.append(f"{size[name] - end} B at the end")
            if holes:
                print(f"{name}: " + ", ".join(holes))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--write", metavar="VERSION")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--holes", action="store_true")
    ap.add_argument("-v", "--verbose", action="store_true")
    a = ap.parse_args()
    if a.write:
        cmd_write(a.write)
        return 0
    if a.holes:
        cmd_holes()
        return 0
    return cmd_check(a.verbose)


if __name__ == "__main__":
    sys.exit(main())
