#!/usr/bin/env python3
"""Host-side report for the 1.8 sampling profiler (D-1.8-3).

    python tools/aurora_prof.py PROFILE [--variant test] [--top N] [--json OUT]

PROFILE is a container written by the guest's `prof record` (a file, or
the raw scratch-disk image it was recorded to). Kernel samples are
symbolized from build/<variant>/kernel.elf, user samples from the
program's ELF in build/<variant>/user (or user/gui), found by the process
name the kernel recorded, after subtracting the sample's load bias (0 for
the non-PIE programs of 0.6-0.8; 0.9's static PIEs record theirs).
Symbols come from each ELF's .symtab (FUNC symbols); nothing is
uploaded to or needed from the guest."""
import argparse
import bisect
import json
import struct
import sys
from collections import Counter, defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import aurora_env as env  # noqa: E402
import obsfile  # noqa: E402


class Symbols:
    """FUNC (and assembly NOTYPE) symbols of an ELF64 file, sorted by address."""

    def __init__(self, path):
        data = Path(path).read_bytes()
        if data[:4] != b"\x7fELF":
            raise ValueError(f"{path} is not an ELF file")
        shoff, = struct.unpack_from("<Q", data, 0x28)
        shentsize, shnum = struct.unpack_from("<HH", data, 0x3A)
        secs = [struct.unpack_from("<IIQQQQIIQQ", data, shoff + i * shentsize) for i in range(shnum)]
        syms = []
        for s in secs:
            if s[1] != 2:  # SHT_SYMTAB
                continue
            strtab = secs[s[6]]
            for i in range(1, s[5] // 24):
                name_off, info, _other, shndx, value, size = struct.unpack_from("<IBBHQQ", data, s[4] + i * 24)
                if (info & 0xF) not in (0, 2) or shndx == 0 or not value:  # FUNC or assembly labels (NOTYPE)
                    continue
                start = strtab[4] + name_off
                name = data[start:data.index(b"\0", start)].decode(errors="replace")
                syms.append((value, size, name))
        syms.sort()
        self.addrs = [s[0] for s in syms]
        self.syms = syms
        self.path = str(path)

    def lookup(self, addr):
        i = bisect.bisect_right(self.addrs, addr) - 1
        if i < 0:
            return None
        value, size, name = self.syms[i]
        if size and addr >= value + size:
            return None
        return name


def program_elf(build, comm):
    for d in (build / "user", build / "user" / "gui"):
        p = d / comm
        if comm and p.is_file():
            return p
    return None


def report(path, variant="test"):
    build = env.BUILD / variant
    h, samples = obsfile.prof_samples(path)
    ksyms = Symbols(build / "kernel.elf")
    usyms = {}
    funcs = Counter()                       # (comm, space, function) -> samples
    per_proc = defaultdict(Counter)         # comm -> function -> samples
    idle = unresolved = 0
    for s in samples:
        if s["idle"]:
            idle += 1
            continue
        if s["user"]:
            if s["comm"] not in usyms:
                p = program_elf(build, s["comm"])
                usyms[s["comm"]] = Symbols(p) if p else None
            st = usyms[s["comm"]]
            name = st.lookup(s["rip"] - s["load_bias"]) if st else None
            space = "user"
        else:
            name = ksyms.lookup(s["rip"])
            space = "kernel"
        if not name:
            unresolved += 1
            name = f"0x{s['rip']:x}"
        key = f"{name} [{space}]"
        funcs[(s["comm"] or "-", key)] += 1
        per_proc[s["comm"] or "-"][key] += 1
    total = len(samples)
    nmis = sum(h["written"])
    return dict(samples=total, idle=idle, unresolved=unresolved, rate_hz=h["param"], ncpus=h["ncpus"],
                duration_ms=h["duration_ms"], nmis=nmis, lost=sum(h["lost"]),
                nmis_per_cpu=h["written"][:h["ncpus"]],
                top=[dict(comm=c, function=f, samples=n) for (c, f), n in funcs.most_common()],
                per_process={c: [dict(function=f, samples=n) for f, n in cnt.most_common()]
                             for c, cnt in per_proc.items()})


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("profile")
    ap.add_argument("--variant", default="test")
    ap.add_argument("--top", type=int, default=20)
    ap.add_argument("--json")
    a = ap.parse_args()
    r = report(a.profile, a.variant)
    busy = r["samples"] - r["idle"]
    print(f"{r['samples']} samples ({r['idle']} idle, {busy} busy) over {r['duration_ms']} ms on {r['ncpus']} CPUs, "
          f"requested {r['rate_hz']} Hz, {r['lost']} lost, {r['unresolved']} unsymbolized")
    print(f"{'samples':>8} {'%busy':>6}  process          function")
    for t in r["top"][:a.top]:
        print(f"{t['samples']:8d} {100.0 * t['samples'] / max(busy, 1):6.1f}  {t['comm']:<16} {t['function']}")
    if a.json:
        Path(a.json).write_text(json.dumps(r, indent=1))


if __name__ == "__main__":
    main()
