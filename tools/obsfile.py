"""Reader for the 1.8 trace/profile container (user/bin/obsfile.h).

The guest's `trace record` and `prof record` write it to a file or a raw
disk (the tests use a scratch NVMe disk, whose host image starts with the
container). Sector 0 is the header, records follow from byte 512."""
import struct
from pathlib import Path

TRACE_MAGIC = b"AURTRACE"
PROF_MAGIC = b"AURPROF1"

TRACE_TYPES = {1: "sched_switch", 2: "sched_wake", 3: "sys_enter", 4: "sys_exit", 5: "irq_enter",
               6: "irq_exit", 7: "page_fault", 8: "block_io", 9: "net_rx", 10: "net_tx", 11: "user_mark",
               12: "bench"}
KTID = 0x10000


def read_header(data: bytes):
    magic, version, rec_size, nrec, tsc_hz, ncpus, param = struct.unpack_from("<8sIIQQII", data, 0)
    arrays = struct.unpack_from("<48Q", data, 40)
    duration_ms, = struct.unpack_from("<Q", data, 40 + 48 * 8)
    return dict(magic=magic, version=version, rec_size=rec_size, nrec=nrec, tsc_hz=tsc_hz, ncpus=ncpus,
                param=param, written=list(arrays[0:16]), lost=list(arrays[16:32]), read=list(arrays[32:48]),
                duration_ms=duration_ms)


def load(path, want_magic):
    data = Path(path).read_bytes()
    h = read_header(data)
    if h["magic"] != want_magic:
        raise ValueError(f"{path}: no {want_magic.decode()} container (magic {h['magic']!r})")
    end = 512 + h["nrec"] * h["rec_size"]
    if end > len(data):
        raise ValueError(f"{path}: truncated ({len(data)} bytes, header says {end})")
    return h, data[512:end]


def trace_records(path):
    h, body = load(path, TRACE_MAGIC)
    if h["rec_size"] != 32:
        raise ValueError("unexpected trace record size %d" % h["rec_size"])
    recs = []
    for off in range(0, len(body), 32):
        tsc, typ, cpu, flags, pid, a, b = struct.unpack_from("<QHBBIQQ", body, off)
        recs.append(dict(tsc=tsc, type=typ, cpu=cpu, pid=pid, a=a, b=b))
    return h, recs


def prof_samples(path):
    h, body = load(path, PROF_MAGIC)
    if h["rec_size"] != 40:
        raise ValueError("unexpected sample size %d" % h["rec_size"])
    out = []
    for off in range(0, len(body), 40):
        rip, bias, pid, cpu, user, idle, _pad, comm = struct.unpack_from("<QQIBBBB16s", body, off)
        out.append(dict(rip=rip, load_bias=bias, pid=pid, cpu=cpu, user=bool(user), idle=bool(idle),
                        comm=comm.split(b"\0")[0].decode(errors="replace")))
    return h, out
