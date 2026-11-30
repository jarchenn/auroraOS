#!/usr/bin/env python3
"""1.1: the compiler rebuilds itself on Aurora - the build description.

CMake configures LLVM only on the host (CMake does not run on Aurora). This
tool turns the host's CMake/Ninja build of the Aurora toolchain
(build/toolchain/aurora-llvm, `tools/toolchain.py aurora-llvm`) into a GNU
makefile with the same compile, archive and link commands, rewritten for
Aurora: /work/llvm/src is the pinned llvm-project source, /work/llvm/build
the build tree (commands run there, as under ninja), /work/llvm/sysroot the
host's sysroot (newlib, libaurora, libc++), /work/toolchain the clang, lld
and llvm-ar that the host cross-built. Generated headers (tablegen output,
configuration headers, CMake's precompiled-header stubs) are shipped as the
host made them; everything else is compiled and linked on Aurora, and the
objects and programs can be compared byte for byte with the host's.

    python tools/selfhost/llvm_rebuild.py TARGET... -o OUT.mk --files OUT.list [--objects N]
        TARGET   ninja outputs, e.g. bin/llvm-tblgen (compile + link) or bin/clang
        --objects N  only the first N compile edges of the targets' closure (a sample)
        OUT.list "archive-path=host-file" lines: what to ship besides the sources
"""
import argparse
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import aurora_env as env  # noqa: E402
import toolchain  # noqa: E402

BUILD = toolchain.TOOLCHAIN / "aurora-llvm"
SRC = toolchain.LLVM_SRC
G_SRC, G_BUILD, G_SYSROOT, G_TC = "/work/llvm/src", "/work/llvm/build", "/work/llvm/sysroot", toolchain.GUEST_TC


# ---- a small ninja reader (the subset CMake writes) -------------------------------------

def logical_lines(text):
    buf = ""
    for raw in text.splitlines():
        if buf:
            raw = raw.lstrip()
        n = len(raw) - len(raw.rstrip("$"))
        if n % 2 == 1:  # an odd number of trailing '$': line continuation
            buf += raw[:-1]
            continue
        yield buf + raw
        buf = ""


def split_paths(s):
    out, cur, i = [], "", 0
    while i < len(s):
        c = s[i]
        if c == "$" and i + 1 < len(s):
            nxt = s[i + 1]
            cur += {" ": " ", ":": ":", "$": "$"}.get(nxt, "$" + nxt)
            i += 2
            continue
        if c == " ":
            if cur:
                out.append(cur)
            cur = ""
        else:
            cur += c
        i += 1
    if cur:
        out.append(cur)
    return out


def parse(path: Path, rules, edges, base):
    lines = list(logical_lines(path.read_text(encoding="utf-8", errors="replace")))
    i = 0
    while i < len(lines):
        ln = lines[i]
        if ln.startswith("include "):
            parse(base / ln[8:].strip(), rules, edges, base)
        elif ln.startswith("rule "):
            r = {}
            while i + 1 < len(lines) and lines[i + 1].startswith("  "):
                i += 1
                k, _, v = lines[i].strip().partition(" = ")
                r[k] = v
            rules[ln[5:].strip()] = r
        elif ln.startswith("build "):
            body = ln[6:]
            colon = re.search(r"(?<!\$):", body)
            outs = [o for o in split_paths(body[:colon.start()]) if o != "|"]
            rule, _, deps = body[colon.end():].strip().partition(" ")
            order, implicit = [], []
            if "||" in deps:
                deps, _, o = deps.partition("||")
                order = split_paths(o.strip())
            if " | " in " " + deps + " ":
                deps, _, im = deps.partition("|")
                implicit = split_paths(im.strip())
            v = {}
            while i + 1 < len(lines) and lines[i + 1].startswith("  "):
                i += 1
                k, _, val = lines[i].strip().partition(" = ")
                v[k] = val
            e = {"outs": outs, "rule": rule, "ins": split_paths(deps.strip()), "implicit": implicit,
                 "order": order, "vars": v}
            for o in outs:
                edges[o] = e
        i += 1


# ---- rewriting for Aurora --------------------------------------------------------------------

def forms(p: Path):
    s = str(p)
    return sorted({s, s.replace("\\", "/"), s.replace("/", "\\")}, key=len, reverse=True)


REPLACE = []


def setup():
    hb = env.HOST_LLVM_BIN
    for name, to in (("clang++", "$(CC)"), ("clang", "$(CC)"), ("llvm-ar", "$(AR)"), ("llvm-ranlib", "$(AR) s")):
        for f in forms(hb / (name + env.EXE)):
            REPLACE.append((f, to))
    for f in forms(BUILD):
        REPLACE.append((f, G_BUILD))
    for f in forms(SRC):
        REPLACE.append((f, G_SRC))
    for f in forms(env.ROOT / "build" / "sysroot"):
        REPLACE.append((f, G_SYSROOT))
    for f in forms(env.ROOT / "user" / "linker.ld"):
        REPLACE.append((f, G_SYSROOT + "/lib/linker.ld"))


def guest(s: str) -> str:
    for a, b in REPLACE:
        s = s.replace(a, b)
    return s


def expand(s, v, depth=0):
    if depth > 5:
        return s
    out = re.sub(r"\$\{(\w+)\}|\$(\w+)", lambda m: v.get(m.group(1) or m.group(2), ""), s)
    return expand(out, v, depth + 1) if "$" in out and re.search(r"\$\{?\w", out) and out != s else out


def edge_command(e, rule, rsp_name):
    """The edge's command(s) for Aurora (list of shell-free commands) and the
    response file content, if any."""
    v = dict(rule)
    v.update(e["vars"])
    v["in"] = " ".join(e["ins"])
    v["out"] = " ".join(e["outs"])
    v["TARGET_FILE"] = e["vars"].get("TARGET_FILE", e["outs"][0])
    rsp = None
    if "rspfile" in rule:
        rsp = guest(expand(rule["rspfile_content"], v)).replace("\\", "/")
        v["RSP_FILE"] = rsp_name
    cmd = expand(rule["command"], v)
    cmd = re.sub(r'^\S*cmd\.exe /C "', "", cmd)
    if cmd.endswith('"'):
        cmd = cmd[:-1]
    parts = []
    for part in cmd.split(" && "):
        part = re.sub(r'^\S*cmd\.exe /C "', "", part.strip()).strip()  # post-build steps nest another cmd /C
        if not part or part == "cd ." or part.startswith("cd /D") or ":" == part or "cmake.exe" in part:
            continue
        parts.append(guest(part).replace("\\", "/"))
    return parts, rsp


def is_file(p: Path) -> bool:
    """Path.is_file, also for paths longer than Windows' MAX_PATH (which it
    would silently report as missing)."""
    if sys.platform == "win32" and len(str(p)) >= 250:
        p = Path("\\\\?\\" + str(p.resolve()).replace("/", "\\"))
    return p.is_file()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("targets", nargs="+")
    ap.add_argument("-o", "--out", required=True)
    ap.add_argument("--files", required=True)
    ap.add_argument("--objects", type=int, default=0, help="only the first N compiles (a sample); no links")
    a = ap.parse_args()
    setup()
    rules, edges = {}, {}
    parse(BUILD / "build.ninja", rules, edges, BUILD)
    seen, order = set(), []

    def visit(o):
        if o in seen:
            return
        seen.add(o)
        e = edges.get(o)
        if not e or e["rule"] == "phony":
            if e:
                for d in e["ins"] + e["implicit"]:
                    visit(d)
            return
        if not any(k in e["rule"] for k in ("_COMPILER__", "STATIC_LIBRARY_LINKER", "EXECUTABLE_LINKER")):
            return  # custom commands: their outputs are shipped
        for d in e["ins"] + e["implicit"] + e["order"]:
            visit(d)
        if e not in order:
            order.append(e)

    for t in a.targets:
        visit(t)
    if a.objects:
        compiles = [e for e in order if "_COMPILER__" in e["rule"]]
        pch = [e for e in compiles if e["outs"][0].endswith(".pch")]
        objs = [e for e in compiles if not e["outs"][0].endswith(".pch")]
        # an even spread over the closure (every library is represented)
        step = max(1, len(objs) // a.objects)
        objs = objs[::step][:a.objects]
        need = {i for e in objs for i in e["implicit"]}
        order = [e for e in pch if e["outs"][0] in need] + objs
    head = ["# Generated by tools/selfhost/llvm_rebuild.py from the host's CMake/Ninja build of the",
            "# Aurora toolchain: the host's commands with Aurora's paths. Run in /work/llvm/build. Do not edit.",
            f"TC := {G_TC}", "CC := $(TC)/bin/clang", "AR := $(TC)/bin/llvm-ar", "SHELL := /system/bin/sh",
            ".SUFFIXES:", ".DEFAULT_GOAL := all", ""]
    body, outs = [], []
    for n, e in enumerate(order):
        rule = rules[e["rule"]]
        rsp_name = f"aurora-rsp/{n}.rsp"
        cmds, rsp = edge_command(e, rule, rsp_name)
        out = e["outs"][0].replace("\\", "/")
        deps = [d.replace("\\", "/") for d in e["ins"] + e["implicit"]
                if d in edges and edges[d] in order or not (d in edges)]
        deps = [guest(d) if re.match(r"^[A-Za-z]\$?:", d) or re.match(r"^[A-Za-z]:", d) else d for d in deps]
        body.append(f"{out}: {' '.join(deps)}")
        body.append("\t@mkdir -p $(@D) aurora-rsp")
        if rsp is not None:
            body.append(f"\t$(file >{rsp_name},{rsp})")
        if "STATIC_LIBRARY_LINKER" in e["rule"]:
            # llvm-ar writes `<archive>.temp-archive-XXXXXXX.a` next to the archive; with a
            # long library name that exceeds Aurora's 63-character file names, so the
            # archive is made under a short name and renamed (same bytes)
            tmp = f"aurora-rsp/{n}.a"
            cmds = [f"rm -f {out} {tmp}"] + [c.replace(f" {out}", f" {tmp}") for c in cmds] + [f"mv {tmp} {out}"]
        if "EXECUTABLE_LINKER" in e["rule"]:
            # single-threaded lld, as in build.mk; the output is the same
            cmds = [c + " -Wl,--threads=1" if c.startswith(("$(CC)", G_TC)) else c for c in cmds]
        for c in cmds:
            body.append("\t" + c)
        body.append("")
        outs.append(out)
    head.insert(8, "all: " + " ".join(outs if a.objects else [t for t in a.targets]) + "\n")
    Path(a.out).write_text("\n".join(head + body) + "\n", encoding="utf-8", newline="\n")
    # What to ship: every file a compile reads (its inputs and, from ninja's
    # dependency log, every header it included), the generated headers, the
    # sysroot libraries the links use.
    ship = set()
    compile_outs = [e["outs"][0] for e in order if "_COMPILER__" in e["rule"]]
    for e in order:
        if "_COMPILER__" in e["rule"]:
            for d in e["ins"] + e["implicit"]:
                p = Path(d) if re.match(r"^[A-Za-z]:", d) else BUILD / d
                if is_file(p):
                    ship.add(p.resolve())
    import subprocess
    ninja = toolchain.ninja_bin()
    seen_dep = set()  # headers repeat across compiles: stat each once
    for i in range(0, len(compile_outs), 200):
        r = subprocess.run([str(ninja), "-C", str(BUILD), "-t", "deps"] + compile_outs[i:i + 200],
                           capture_output=True, text=True)
        deps_lines = []
        for line in r.stdout.splitlines():
            if not line.startswith(" ") and "#deps 0" in line:
                # ninja never read this compile's depfile (the host build was
                # stopped right after it): read the compiler's .d file instead
                d = BUILD.resolve() / (line.split(": #deps")[0] + ".d")
                if sys.platform == "win32":
                    d = Path("\\\\?\\" + str(d).replace("/", "\\"))  # longer than MAX_PATH
                if not d.is_file():
                    sys.exit(f"error: no dependency information for {line}")
                text = d.read_text(encoding="utf-8", errors="replace").replace("\\\n", " ")
                body = text.split(": ", 1)[1] if ": " in text else ""
                deps_lines += ["    " + x.replace("\\ ", " ") for x in re.split(r"(?<!\\)\s+", body) if x]
            else:
                deps_lines.append(line)
        for line in deps_lines:
            if line.startswith("    "):
                if line in seen_dep:
                    continue
                seen_dep.add(line)
                p = Path(line.strip())
                if not p.is_absolute():
                    p = BUILD / p
                if is_file(p):
                    ship.add(p.resolve())
    for p in BUILD.rglob("*"):
        if p.is_file() and (p.suffix in (".inc", ".h", ".def", ".gen") and "CMakeFiles" not in p.parts
                            or p.suffix in (".hxx", ".cxx") and "CMakeFiles" in p.parts):
            ship.add(p.resolve())
    sysroot = (env.ROOT / "build" / "sysroot").resolve()
    for p in (sysroot / "lib").iterdir():
        if p.is_file() and p.suffix in (".a", ".o"):
            ship.add(p)
    roots = [(BUILD.resolve(), "llvm/build"), (SRC.resolve(), "llvm/src"), (sysroot, "llvm/sysroot")]
    lines = []
    # never ship what the makefile builds (precompiled headers, objects,
    # libraries, programs): make must rebuild them on Aurora
    built = {(BUILD / o).resolve() for e in order for o in e["outs"]}
    in_build = BUILD.resolve()
    ship = {p for p in ship if p not in built and not (p.is_relative_to(in_build) and p.suffix in (".pch", ".o", ".a"))}
    # clang's own headers: the Aurora clang has the same ones (toolchain package)
    resdir = (env.HOST_LLVM_BIN.parent / "lib" / "clang").resolve()
    for p in sorted(ship):
        try:
            p.relative_to(resdir)
            continue
        except ValueError:
            pass
        for base, arc in roots:
            try:
                lines.append(f"{arc}/{p.relative_to(base).as_posix()}={p.as_posix()}")
                break
            except ValueError:
                continue
        else:
            sys.exit(f"error: {p} is outside the source, build and sysroot trees")
    lines.append(f"llvm/sysroot/lib/linker.ld={(env.ROOT / 'user/linker.ld').as_posix()}")
    with open(a.files, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    nc = len(compile_outs)
    print(f"{len(order)} edges: {nc} compiles, {len(order) - nc} archives/links; {len(lines)} files to ship")


if __name__ == "__main__":
    main()
