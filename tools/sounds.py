"""Deterministic test sound for the 0.8h audio test (installed as
/system/share/sounds/test.wav). The same samples are recomputed by
tools/hardware_test.py to find them in QEMU's wav capture."""
import math
import struct

RATE = 48000


def test_samples(seconds=1.0):
    """Stereo int16 frames: left a sweep from 200 Hz to 2 kHz, right 523 Hz,
    with a short amplitude ramp at both ends. The low 3 bits of both
    channels carry a hash of the frame number, so no stretch of the signal
    repeats (the test locates captured frames by content)."""
    n = int(RATE * seconds)
    out = []
    phase = 0.0
    for i in range(n):
        ramp = min(1.0, i / 2400, (n - 1 - i) / 2400)
        f = 200 + 1800 * i / n
        phase += 2 * math.pi * f / RATE
        l = int(12000 * ramp * math.sin(phase))
        r = int(9000 * ramp * math.sin(2 * math.pi * 523 * i / RATE + 1.0))
        h = (i * 2654435761) & 0xFFFFFFFF
        l = (l & ~7) | (h >> 13 & 7)
        r = (r & ~7) | (h >> 21 & 7)
        out.append((l, r))
    return out


def wav_bytes(frames, rate=RATE, channels=2):
    data = b"".join(struct.pack("<hh", l, r) for l, r in frames)
    fmt = struct.pack("<HHIIHH", 1, channels, rate, rate * channels * 2, channels * 2, 16)
    return (b"RIFF" + struct.pack("<I", 4 + 8 + len(fmt) + 8 + len(data)) + b"WAVE" +
            b"fmt " + struct.pack("<I", len(fmt)) + fmt + b"data" + struct.pack("<I", len(data)) + data)


def test_wav():
    return wav_bytes(test_samples())


def read_wav(path):
    """Returns (rate, channels, bits, frames as list of tuples) of a PCM WAV."""
    data = open(path, "rb").read()
    if data[:4] != b"RIFF" or data[8:12] != b"WAVE":
        raise ValueError("not a WAV file")
    pos, fmt, pcm = 12, None, None
    while pos + 8 <= len(data):
        cid, size = data[pos:pos + 4], struct.unpack_from("<I", data, pos + 4)[0]
        body = data[pos + 8:pos + 8 + size]
        if cid == b"fmt ":
            fmt = struct.unpack_from("<HHIIHH", body)
        elif cid == b"data":
            # QEMU's wav backend fills in the sizes only when it exits
            # cleanly; a capture from a killed QEMU has size 0.
            if size == 0 or pos + 8 + size > len(data):
                body = data[pos + 8:]
                size = len(body)
            pcm = body
        pos += 8 + size + (size & 1)
    if not fmt or pcm is None:
        raise ValueError("WAV without fmt or data")
    _, ch, rate, _, _, bits = fmt
    if bits != 16:
        raise ValueError("only 16-bit PCM")
    count = len(pcm) // (2 * ch)
    vals = struct.unpack_from("<%dh" % (count * ch), pcm)
    frames = [tuple(vals[i * ch:(i + 1) * ch]) for i in range(count)]
    return rate, ch, bits, frames
