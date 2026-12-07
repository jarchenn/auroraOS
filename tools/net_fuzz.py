#!/usr/bin/env python3
"""1.5: fuzz targets for the parsers of untrusted network input that 1.5 adds:

  ipv6          ip6_parse_hdr (header chain, extension headers, Fragment
                header), the ICMPv6/ND parser of the payload, address text
  icmpv6_nd     nd_parse / nd_parse_opts: RA (prefix, MTU, RDNSS), NS, NA
  tcp_options   tcp_parse_opts (MSS, window scale, SACK-permitted, SACK,
                timestamps) and the SACK scoreboard / out-of-order lists
  frag          fragment reassembly (IPv4 and IPv6 policy, net/frag.c)
  pfconf        the pf.conf parser and the rule/state engine
  net6_rx       the real receive path: stack.c + ipv6.c + tcp.c + frag.c +
                pf.c with stubbed kernel services (harness/net6_stubs.c)

The approach is 0.9's (tools/fuzz_build.py on roadmap-0.9, D-0.9-11), as
1.6 did it in tools/media_fuzz.py: each harness has the libFuzzer entry
point; with LLVM's clang and libFuzzer it is built with
-fsanitize=fuzzer,address,undefined, otherwise against the deterministic
mutation driver tools/fuzz/harness/driver_main.c (copied unchanged from
0.9) with ASan and UBSan.

Seeds are generated here (deterministic). Crashing inputs go to
tools/fuzz/findings/<name>/ and, minimized, into tools/fuzz/corpus/<name>/
as regression seeds.

Usage:
  python tools/net_fuzz.py run [--seconds N] [--only NAME...]
  python tools/net_fuzz.py ci                  # replay seeds + regression corpus
Results: build/test-results/net-fuzz-<cmd>.json
"""
import argparse
import json
import os
import struct
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import aurora_env as env  # noqa: E402

ROOT = env.ROOT
FUZZ = ROOT / "tools" / "fuzz"
HARNESS = FUZZ / "harness"
BUILD = env.BUILD / "fuzz-net"
OUT = env.BUILD / "test-results"

PORTABLE = ["kernel/net/proto.c", "kernel/net/proto6.c", "kernel/lib/format.c", "kernel/lib/string.c"]
STACK = PORTABLE + ["kernel/net/frag.c", "kernel/net/tcp_opt.c", "kernel/net/pf.c", "kernel/net/stack.c",
                    "kernel/net/ipv6.c", "kernel/net/tcp.c", "kernel/net/netrand.c"]
TARGETS = {
    "ipv6": ("fuzz_ipv6.c", PORTABLE),
    "icmpv6_nd": ("fuzz_icmpv6_nd.c", PORTABLE),
    "tcp_options": ("fuzz_tcp_options.c", PORTABLE + ["kernel/net/tcp_opt.c"]),
    "frag": ("fuzz_frag.c", PORTABLE + ["kernel/net/frag.c"]),
    "pfconf": ("fuzz_pfconf.c", PORTABLE + ["kernel/net/pf.c"]),
    "net6_rx": ("fuzz_net6_rx.c", STACK + ["tools/fuzz/harness/net6_stubs.c"]),
}


def llvm_clang():
    for d in env._WIN_LLVM:
        c = Path(d) / ("clang" + env.EXE)
        if c.exists():
            return str(c)
    return env._find(["clang"], env._WIN_LLVM)


def san_env():
    e = dict(os.environ)
    cc = llvm_clang()
    if cc and env.IS_WINDOWS:
        base = Path(cc).resolve().parent.parent / "lib" / "clang"
        for d in base.glob("*/lib/windows") if base.exists() else []:
            e["PATH"] = str(d) + os.pathsep + e.get("PATH", "")
    return e


def has_libfuzzer(cc):
    BUILD.mkdir(parents=True, exist_ok=True)
    probe = BUILD / "probe.c"
    probe.write_text("#include <stdint.h>\n#include <stddef.h>\n"
                     "int LLVMFuzzerTestOneInput(const uint8_t*d,size_t n){return 0;}\n")
    exe = BUILD / ("probe" + env.EXE)
    if subprocess.run([cc, "-fsanitize=fuzzer,address", str(probe), "-o", str(exe)], capture_output=True).returncode:
        return False
    return subprocess.run([str(exe), "-runs=1"], capture_output=True, env=san_env()).returncode == 0


def build_one(name, cc, libfuzzer):
    src, extra = TARGETS[name]
    exe = BUILD / (name + env.EXE)
    inc = ["-I", str(ROOT / "kernel/include"), "-I", str(ROOT / "kernel")]
    san = ["-fsanitize=fuzzer,address,undefined"] if libfuzzer else ["-fsanitize=address,undefined"]
    base = ["-g", "-O1", "-DAURORA_HOST=1", "-DAURORA_FUZZ=1", "-fno-omit-frame-pointer", "-w",
            '-DAURORA_VERSION="fuzz"', '-DAURORA_BUILD_ID="fuzz"', '-DAURORA_VARIANT="fuzz"']
    sources = [HARNESS / src] + [ROOT / e for e in extra]
    if not libfuzzer:
        sources.append(HARNESS / "driver_main.c")
    objdir = BUILD / ("obj-" + name)
    objdir.mkdir(parents=True, exist_ok=True)
    objs = []
    for s in sources:
        o = objdir / (s.parent.name + "_" + s.stem + ".o")
        r = subprocess.run([cc] + base + san + inc + ["-std=gnu11", "-c", str(s), "-o", str(o)],
                           capture_output=True, text=True)
        if r.returncode:
            print(f"  BUILD FAIL {name}: {s.name}\n{r.stderr[:3000]}")
            return None
        objs.append(o)
    r = subprocess.run([cc] + san + [str(o) for o in objs] + ["-o", str(exe)], capture_output=True, text=True)
    if r.returncode:
        print(f"  LINK FAIL {name}\n{r.stdout[:2000]}{r.stderr[:2000]}")
        return None
    print(f"  built {name}")
    return exe


# ---- seeds ----------------------------------------------------------------------------

def _n2():
    import network2_test as n2
    return n2


def _ip6(src, dst, nh, payload, hl=64):
    return struct.pack("!IHBB", 0x60000000, len(payload), nh, hl) + src + dst + payload


def _icmp6(src, dst, body):
    n2 = _n2()
    b = bytearray(body)
    b[2:4] = b"\0\0"
    ph = src + dst + struct.pack("!IxxxB", len(b), 58)
    b[2:4] = struct.pack("!H", n2.csum16(ph + bytes(b)))
    return bytes(b)


def _ra():
    import socket
    n2 = _n2()
    src = socket.inet_pton(socket.AF_INET6, "fe80::2")
    allnodes = socket.inet_pton(socket.AF_INET6, "ff02::1")
    pfx = struct.pack("!BBBBIII", 3, 4, 64, 0xC0, 86400, 14400, 0) + socket.inet_pton(socket.AF_INET6, "fec0::")
    mtu = struct.pack("!BBHI", 5, 1, 0, 1500)
    slla = b"\x01\x01" + bytes.fromhex("525500000202")
    rdnss = struct.pack("!BBHI", 25, 3, 0, 3600) + socket.inet_pton(socket.AF_INET6, "fec0::3")
    body = struct.pack("!BBHBBHII", 134, 0, 0, 64, 0, 1800, 0, 0) + pfx + mtu + slla + rdnss
    return src, allnodes, _icmp6(src, allnodes, body)


def _tcp4(sport, dport, seq, ack, flags, data=b"", opts=b"", window=65535):
    n2 = _n2()
    hl = 20 + len(opts)
    h = struct.pack("!HHIIBBHHH", sport, dport, seq, ack, (hl // 4) << 4, flags, window, 0, 0) + opts
    ph = n2.V4_SRC + n2.V4_DST + struct.pack("!BBH", 0, 6, len(h) + len(data))
    c = n2.csum16(ph + h + data)
    return h[:16] + struct.pack("!H", c) + h[18:] + data


def _ipv4(proto, payload, ident=1, frag=0x4000):
    n2 = _n2()
    h = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(payload), ident, frag, 64, proto, 0, n2.V4_SRC, n2.V4_DST)
    h = h[:10] + struct.pack("!H", n2.csum16(h)) + h[12:]
    return h + payload


def _eth(ethertype, payload):
    n2 = _n2()
    return n2.GUEST_MAC + n2.PEER_MAC + struct.pack("!H", ethertype) + payload


def _stream(opt, frames):
    out = bytes([opt])
    for f in frames:
        out += struct.pack("!H", len(f)) + f
    return out


def seeds(name):
    d = BUILD / "seeds" / name
    if d.exists() and any(d.iterdir()):
        return d
    d.mkdir(parents=True, exist_ok=True)
    n2 = _n2()
    files = {}
    src, dst, ra = _ra()
    if name in ("ipv6", "icmpv6_nd"):
        files["ra"] = _ip6(src, dst, 58, ra, 255) if name == "ipv6" else bytes([0x03]) + ra
        cases, _ = n2.crafted_cases()
        for cname, _, _, frames in cases:
            if cname.startswith("v6"):
                f = frames[0]
                files[cname] = f[14:] if name == "ipv6" else bytes([0x0b]) + f[54:]
        if name == "ipv6":
            hbh = bytes([17, 0, 1, 4, 0, 0, 0, 0])
            files["hbh-udp"] = _ip6(n2.PEER_LL, n2.GUEST_LL, 0, hbh + n2.udp6(n2.PEER_LL, n2.GUEST_LL, 1, 2, b"x"))
            files["text"] = b"fe80::5054:ff:fe12:3456"
    elif name == "tcp_options":
        files["linux-syn"] = b"\x12\x34\x56\x78" + bytes([2, 4, 5, 0xb4, 4, 2, 8, 10, 0, 0, 0, 1, 0, 0, 0, 0, 1, 3, 3, 7])
        sack = struct.pack("!BBBB", 1, 1, 5, 26) + struct.pack("!6I", 100, 200, 300, 400, 0xFFFFFF00, 16)
        files["sack"] = b"\xff\xff\xff\x00" + sack + bytes(range(40))
    elif name == "frag":
        rec = b""
        payload = bytes(range(256)) * 12
        for off, ln, more in ((0, 1480, 1), (1480, 1480, 1), (2960, 112, 0)):
            rec += struct.pack("!BBHH", more, 5, off, ln) + payload[off:off + ln]
        files["in-order"] = rec
        files["overlap"] = (struct.pack("!BBHH", 1, 6, 0, 16) + b"A" * 16 + struct.pack("!BBHH", 1, 6, 8, 16) +
                            b"B" * 16 + struct.pack("!BBHH", 0, 6, 24, 8) + b"C" * 8)
        files["v6-timeout"] = struct.pack("!BBHH", 3, 1, 0, 8) + b"D" * 8 + struct.pack("!BBHH", 0x22, 1, 8, 8) + b"E" * 8
    elif name == "pfconf":
        conf = (ROOT / "initramfs/system/etc/pf.conf").read_bytes()
        pkts = b""
        for i in range(8):
            pkts += bytes([i, 1, 2, 3, 4, 0x1b, 0x59, 0, 22, 2 if i % 2 else 0x12, 8, i, 0, 0, 0, 0])
        files["shipped"] = conf + b"\0" + pkts
        files["v6"] = b"pass in inet6 proto udp from fe80::/10 to any port 53:60 no state\nblock quick all\n\0" + pkts
    elif name == "net6_rx":
        iss = 0x12345678
        syn = _tcp4(40000, 7001, 1000, 0, 0x02, opts=bytes([2, 4, 5, 0xb4, 1, 3, 3, 7, 4, 2, 0, 0]))
        ack = _tcp4(40000, 7001, 1001, iss + 1, 0x10, window=1000)
        data = _tcp4(40000, 7001, 1001, iss + 1, 0x18, b"hello" * 100, window=1000)
        ooo = _tcp4(40000, 7001, 2001, iss + 1, 0x18, b"later" * 20, window=1000)
        sack = _tcp4(40000, 7001, 1501, iss + 1, 0x10, opts=struct.pack("!BBBBII", 1, 1, 5, 10, iss + 1, iss + 5),
                     window=1000)
        fin = _tcp4(40000, 7001, 1501, iss + 1, 0x11, window=1000)
        frames = [_eth(0x0800, _ipv4(6, s)) for s in (syn, ack, data, ooo, sack, fin)]
        files["tcp-v4-session"] = _stream(0, frames)
        files["tcp-v4-session-pf-timers"] = _stream(3, frames)
        files["ra-and-ns"] = _stream(2, [_eth(0x86DD, _ip6(src, dst, 58, ra, 255))])
        cases, _ = n2.crafted_cases()
        files["fragments"] = _stream(0, [f for _, _, _, fr in cases for f in fr])
        files["fragments-pf"] = _stream(1, [f for _, _, _, fr in cases[:4] for f in fr])
    for k, v in files.items():
        (d / k).write_bytes(v)
    return d


def corpus(name):
    c = FUZZ / "corpus" / name
    return c if c.exists() and any(c.iterdir()) else None


def run(exe, name, seconds, libfuzzer):
    sd = seeds(name)
    work = BUILD / "work" / name
    work.mkdir(parents=True, exist_ok=True)
    findings = FUZZ / "findings" / name
    findings.mkdir(parents=True, exist_ok=True)
    dirs = [str(work), str(sd)] + ([str(corpus(name))] if corpus(name) else [])
    t0 = time.time()
    if libfuzzer:
        cmd = [str(exe)] + dirs + [f"-max_total_time={seconds}", f"-artifact_prefix={findings}{os.sep}",
                                   "-print_final_stats=1", "-max_len=65536", "-rss_limit_mb=2048"]
    else:
        cmd = [str(exe), str(sd), str(seconds)]
    r = subprocess.run(cmd, capture_output=True, text=True, env=san_env())
    out = (r.stdout + r.stderr).strip().splitlines()
    execs = next((l for l in reversed(out) if "stat::number_of_executed_units" in l or "driver:" in l), "")
    ok = r.returncode == 0
    if not any(findings.iterdir()):
        findings.rmdir()
    return {"target": name, "result": "pass" if ok else "crash", "seconds": round(time.time() - t0, 1),
            "detail": execs.strip() or (out[-1] if out else ""), "tail": out[-12:] if not ok else []}


def replay(exe, name, libfuzzer):
    dirs = [seeds(name)] + ([corpus(name)] if corpus(name) else [])
    n = sum(1 for d in dirs for _ in d.iterdir())
    ok = True
    tail = []
    for d in dirs:
        cmd = [str(exe), str(d), "-runs=0"] if libfuzzer else [str(exe), str(d), "--replay"]
        r = subprocess.run(cmd, capture_output=True, text=True, env=san_env())
        ok &= r.returncode == 0
        if r.returncode:
            tail = (r.stdout + r.stderr).strip().splitlines()[-12:]
    return {"target": name, "result": "pass" if ok else "crash", "detail": f"replayed {n} inputs", "seconds": 0,
            "tail": tail}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cmd", choices=["run", "ci", "build"])
    ap.add_argument("--seconds", type=int, default=60)
    ap.add_argument("--only", nargs="*")
    a = ap.parse_args()
    cc = llvm_clang()
    lf = bool(cc) and has_libfuzzer(cc)
    if not lf:
        cc = env.host_cc()
    print(f"fuzzer: {'libFuzzer' if lf else 'deterministic mutation driver'} ({cc})")
    results = []
    for name in TARGETS:
        if a.only and name not in a.only:
            continue
        exe = build_one(name, cc, lf)
        if not exe:
            results.append({"target": name, "result": "build-fail", "detail": "", "seconds": 0})
            continue
        if a.cmd == "build":
            continue
        res = run(exe, name, a.seconds, lf) if a.cmd == "run" else replay(exe, name, lf)
        res["engine"] = "libFuzzer" if lf else "driver"
        results.append(res)
        print(f"  {name}: {res['result']} ({res['detail']}){' ' + str(res['seconds']) + ' s' if res['seconds'] else ''}")
        for line in res.get("tail", []):
            print("    " + line)
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / f"net-fuzz-{a.cmd}.json").write_text(json.dumps(results, indent=2))
    bad = [r for r in results if r["result"] != "pass"]
    print(f"net-fuzz {a.cmd}: {len(results) - len(bad)}/{len(results)} targets pass")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
