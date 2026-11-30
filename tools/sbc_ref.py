#!/usr/bin/env python3
"""Reference SBC codec for the 2.2 tests (A2DP 1.3 specification, appendix
B). Pure Python, written from the specification independently of the C
encoder in user/bt/sbc.c, used by the simulated A2DP sink (tools/btsim.py)
and tools/btaudio_test.py.

* Decoder (``decode``): the specification's decoding process -- header and
  CRC check (12.6.2), bit allocation (12.6.3), reconstruction of the
  subband samples (12.6.4), joint-stereo undo, and the synthesis filter
  bank (12.5.2, figure 12.5) in double precision, rounded to 16-bit PCM.
  Only 8 subbands (what Aurora sends; the 4-subband window is not needed).
* Reference encoder (``Encoder``): the encoding process of the
  specification with its analysis filter (12.5.1, figure 12.4) evaluated in
  fixed point exactly as D-2.2-3 defines it (window and cosines rounded to
  Q30 from the specification's decimal values, 64-bit products, subband
  samples in Q8). The spec leaves encoder arithmetic open; this fixes one,
  so "the source PCM run through a reference encode" is a single byte
  sequence the C encoder must reproduce.

The bit-exact criterion of the CI (docs/testing.md, 2.2): the PCM the sink
decodes from the frames it received is equal, sample for sample, to the PCM
decoded from Encoder(source) -- and the frames themselves are byte
identical. A separate check (``snr``) shows the codec is right, not merely
consistent: decode(Encoder(x)) is close to x."""
import math
import struct

SYNC = 0x9C
FREQS = (16000, 32000, 44100, 48000)
BLOCKS = (4, 8, 12, 16)
MONO, DUAL, STEREO, JOINT = 0, 1, 2, 3
LOUDNESS, SNR = 0, 1

# Table 12.23 (analysis window for 8 subbands), first half; the window is
# symmetric about tap 40 once the sign of taps 16..31 (and 48..63) is
# taken out, as figure 12.4 applies it.
_PROTO8_HALF = [
    0.00000000E+00, 1.56575398E-04, 3.43256425E-04, 5.54620202E-04,
    8.23919506E-04, 1.13992507E-03, 1.47640169E-03, 1.78371725E-03,
    2.01182542E-03, 2.10371989E-03, 1.99454554E-03, 1.61656283E-03,
    9.02154502E-04, -1.78805361E-04, -1.64973098E-03, -3.49717454E-03,
    5.65949473E-03, 8.02941163E-03, 1.04584443E-02, 1.27472335E-02,
    1.46525263E-02, 1.59045603E-02, 1.62208471E-02, 1.53184106E-02,
    1.29371806E-02, 8.85757540E-03, 2.92408442E-03, -4.91578024E-03,
    -1.46404076E-02, -2.61098752E-02, -3.90751381E-02, -5.31873032E-02,
    6.79989431E-02, 8.29847578E-02, 9.75753918E-02, 1.11196689E-01,
    1.23264548E-01, 1.33264415E-01, 1.40753505E-01, 1.45389847E-01,
    1.46955068E-01,
]


def _window8():
    p = [0.0] * 80
    for n in range(41):
        p[n] = -_PROTO8_HALF[n] if 16 <= n < 32 else _PROTO8_HALF[n]
    for k in range(1, 40):
        p[40 + k] = p[40 - k]
    return [p[n] * (-1) ** (n // 16) for n in range(80)]


C8 = _window8()
LOUD8 = ((-2, 0, 0, 0, 0, 0, 0, 1), (-3, 0, 0, 0, 0, 0, 1, 2), (-4, 0, 0, 0, 0, 0, 1, 2), (-4, 0, 0, 0, 0, 0, 1, 2))


class Config:
    def __init__(self, freq=3, blocks=16, mode=JOINT, alloc=LOUDNESS, subbands=8, bitpool=51):
        self.freq, self.blocks, self.mode, self.alloc, self.subbands, self.bitpool = \
            freq, blocks, mode, alloc, subbands, bitpool

    @property
    def channels(self):
        return 1 if self.mode == MONO else 2

    def frame_length(self):
        nsb, nch = self.subbands, self.channels
        if self.mode in (MONO, DUAL):
            return 4 + (4 * nsb * nch) // 8 + (self.blocks * nch * self.bitpool + 7) // 8
        join = nsb if self.mode == JOINT else 0
        return 4 + (4 * nsb * nch) // 8 + (join + self.blocks * self.bitpool + 7) // 8

    def __repr__(self):
        return (f"SBC {FREQS[self.freq]} Hz, {self.blocks} blocks, {self.subbands} subbands, "
                f"{('mono', 'dual', 'stereo', 'joint stereo')[self.mode]}, "
                f"{('loudness', 'SNR')[self.alloc]}, bitpool {self.bitpool}")


def crc8(bits):
    """CRC-8 (x^8+x^4+x^3+x^2+1, initial 0x0F) over a list of bits."""
    crc = 0x0F
    for b in bits:
        top = (crc >> 7) & 1
        crc = (crc << 1) & 0xFF
        if top ^ b:
            crc ^= 0x1D
    return crc


def bit_allocation(cfg, sf):
    """12.6.3; sf[ch][sb] -> bits[ch][sb]."""
    nsb = cfg.subbands
    chans = range(cfg.channels)

    def needs(chs):
        need = {}
        for ch in chs:
            for sb in range(nsb):
                if cfg.alloc == SNR:
                    need[ch, sb] = sf[ch][sb]
                elif sf[ch][sb] == 0:
                    need[ch, sb] = -5
                else:
                    loud = sf[ch][sb] - LOUD8[cfg.freq][sb]
                    need[ch, sb] = loud // 2 if loud > 0 else loud
        return need

    def allocate(chs, need):
        bits = {}
        maxneed = max(need.values())
        bitcount, slicecount, bitslice = 0, 0, maxneed + 1
        while True:
            bitslice -= 1
            bitcount += slicecount
            slicecount = 0
            for v in need.values():
                if bitslice + 1 < v < bitslice + 16:
                    slicecount += 1
                elif v == bitslice + 1:
                    slicecount += 2
            if bitcount + slicecount >= cfg.bitpool:
                break
        if bitcount + slicecount == cfg.bitpool:
            bitcount += slicecount
            bitslice -= 1
        for k, v in need.items():
            bits[k] = 0 if v < bitslice + 2 else min(v - bitslice, 16)
        order = [(ch, sb) for sb in range(nsb) for ch in chs]
        for k in order:
            if bitcount >= cfg.bitpool:
                break
            if 2 <= bits[k] < 16:
                bits[k] += 1
                bitcount += 1
            elif need[k] == bitslice + 1 and cfg.bitpool > bitcount + 1:
                bits[k] = 2
                bitcount += 2
        for k in order:
            if bitcount >= cfg.bitpool:
                break
            if bits[k] < 16:
                bits[k] += 1
                bitcount += 1
        return bits

    if cfg.mode in (STEREO, JOINT):
        bits = allocate(list(chans), needs(chans))
    else:
        bits = {}
        for ch in chans:
            bits.update(allocate([ch], needs([ch])))
    return [[bits[ch, sb] for sb in range(nsb)] for ch in chans]


class BitReader:
    def __init__(self, data, pos=0):
        self.data, self.pos = data, pos

    def get(self, n):
        v = 0
        for _ in range(n):
            byte = self.pos >> 3
            if byte >= len(self.data):
                raise ValueError("frame truncated")
            v = (v << 1) | ((self.data[byte] >> (7 - (self.pos & 7))) & 1)
            self.pos += 1
        return v


def parse_header(d):
    if len(d) < 4 or d[0] != SYNC:
        raise ValueError(f"no SBC syncword ({d[:1].hex()})")
    cfg = Config(freq=d[1] >> 6, blocks=BLOCKS[(d[1] >> 4) & 3], mode=(d[1] >> 2) & 3, alloc=(d[1] >> 1) & 1,
                 subbands=8 if d[1] & 1 else 4, bitpool=d[2])
    return cfg


def parse_frame(d):
    """Parses and CRC-checks one frame; returns (cfg, join, sf, samples, length)."""
    cfg = parse_header(d)
    if cfg.subbands != 8:
        raise ValueError("4-subband frames are not supported by this reference")
    n = cfg.frame_length()
    if len(d) < n:
        raise ValueError("frame truncated")
    r = BitReader(d, 32)
    crcbits = [(d[1] >> (7 - i)) & 1 for i in range(8)] + [(d[2] >> (7 - i)) & 1 for i in range(8)]
    start = r.pos
    join = [0] * 8
    if cfg.mode == JOINT:
        for sb in range(8):
            join[sb] = r.get(1)
    sf = [[r.get(4) for _ in range(8)] for _ in range(cfg.channels)]
    end = r.pos
    crcbits += [(d[i >> 3] >> (7 - (i & 7))) & 1 for i in range(start, end)]
    if crc8(crcbits) != d[3]:
        raise ValueError(f"CRC mismatch: frame says {d[3]:#04x}, computed {crc8(crcbits):#04x}")
    bits = bit_allocation(cfg, sf)
    samples = [[[0] * 8 for _ in range(cfg.channels)] for _ in range(cfg.blocks)]
    for blk in range(cfg.blocks):
        for ch in range(cfg.channels):
            for sb in range(8):
                if bits[ch][sb]:
                    samples[blk][ch][sb] = r.get(bits[ch][sb])
    return cfg, join, sf, bits, samples, n


_N8 = [[math.cos((i + 0.5) * (k + 4) * math.pi / 8) for i in range(8)] for k in range(16)]
_D8 = [-8 * c for c in C8]


class Decoder:
    def __init__(self):
        self.v = None

    def frame(self, d):
        """Decodes one frame; returns (interleaved int16 list, frame length)."""
        cfg, join, sf, bits, q, n = parse_frame(d)
        nch = cfg.channels
        if self.v is None or len(self.v) != nch:
            self.v = [[0.0] * 160 for _ in range(nch)]
        out = [0] * (cfg.blocks * 8 * nch)
        for blk in range(cfg.blocks):
            sbs = []
            for ch in range(nch):
                row = []
                for sb in range(8):
                    b = bits[ch][sb]
                    if b == 0:
                        row.append(0.0)
                        continue
                    levels = (1 << b) - 1
                    scale = 2.0 ** (sf[ch][sb] + 1)
                    row.append(scale * ((q[blk][ch][sb] * 2 + 1) / levels - 1))
                sbs.append(row)
            if cfg.mode == JOINT:
                for sb in range(8):
                    if join[sb]:
                        m, s = sbs[0][sb], sbs[1][sb]
                        sbs[0][sb], sbs[1][sb] = m + s, m - s
            for ch in range(nch):
                v = self.v[ch]
                v[16:] = v[:144]
                s = sbs[ch]
                for k in range(16):
                    nk = _N8[k]
                    v[k] = sum(nk[i] * s[i] for i in range(8))
                u = [0.0] * 80
                for i in range(5):
                    for j in range(8):
                        u[i * 16 + j] = v[i * 32 + j]
                        u[i * 16 + 8 + j] = v[i * 32 + 24 + j]
                w = [u[i] * _D8[i] for i in range(80)]
                for j in range(8):
                    x = sum(w[j + 8 * i] for i in range(10))
                    x = int(math.floor(x + 0.5))
                    out[(blk * 8 + j) * nch + ch] = max(-32768, min(32767, x))
        return out, n


def decode(stream):
    """Decodes concatenated frames; returns interleaved int16 PCM."""
    dec, pos, pcm = Decoder(), 0, []
    while pos < len(stream):
        s, n = dec.frame(stream[pos:])
        pcm += s
        pos += n
    return pcm


def split_frames(stream):
    """Splits concatenated frames (headers and CRCs checked)."""
    out, pos = [], 0
    while pos < len(stream):
        cfg = parse_header(stream[pos:pos + 4])
        n = cfg.frame_length()
        parse_frame(stream[pos:pos + n])
        out.append(stream[pos:pos + n])
        pos += n
    return out


# ---- the reference encoder (fixed point, D-2.2-3) ------------------------------------

CQ = [int(round(c * (1 << 30))) for c in C8]
MQ = [[int(round(math.cos((k + 0.5) * (i - 4) * math.pi / 8) * (1 << 30))) for i in range(16)] for k in range(8)]


def _rshr(v, s):
    return (v + (1 << (s - 1))) >> s      # Python's >> is a floor: the definition


class BitWriter:
    def __init__(self):
        self.bits = []

    def put(self, v, n):
        for i in range(n - 1, -1, -1):
            self.bits.append((v >> i) & 1)

    def tobytes(self, length):
        b = bytearray(length)
        for i, bit in enumerate(self.bits):
            if bit:
                b[i >> 3] |= 0x80 >> (i & 7)
        return bytes(b)


class Encoder:
    """Stereo / joint stereo, 8 subbands (what Aurora negotiates)."""

    def __init__(self, cfg):
        assert cfg.subbands == 8 and cfg.mode in (STEREO, JOINT)
        self.cfg = cfg
        self.x = [[0] * 80, [0] * 80]

    @staticmethod
    def _sf(m):
        sf = 0
        while sf < 15 and m >= (1 << (sf + 9)):
            sf += 1
        return sf

    def frame(self, pcm):
        """pcm: blocks*8 interleaved (L, R) pairs as a flat list of ints."""
        cfg = self.cfg
        nb = cfg.blocks
        s = [[[0] * 8 for _ in range(2)] for _ in range(nb)]
        for blk in range(nb):
            for ch in range(2):
                x = self.x[ch]
                x[8:] = x[:72]
                for i in range(8):
                    x[7 - i] = pcm[(blk * 8 + i) * 2 + ch]
                y = [_rshr(sum(CQ[i + 16 * j] * x[i + 16 * j] for j in range(5)), 22) for i in range(16)]
                for k in range(8):
                    s[blk][ch][k] = _rshr(sum(MQ[k][i] * y[i] for i in range(16)), 30)
        sf = [[0] * 8, [0] * 8]
        join = [0] * 8
        for sb in range(8):
            for ch in range(2):
                sf[ch][sb] = self._sf(max(abs(s[b][ch][sb]) for b in range(nb)))
            if cfg.mode == JOINT and sb < 7:
                mid = [(s[b][0][sb] + s[b][1][sb]) >> 1 for b in range(nb)]
                side = [(s[b][0][sb] - s[b][1][sb]) >> 1 for b in range(nb)]
                sm, ss = self._sf(max(abs(v) for v in mid)), self._sf(max(abs(v) for v in side))
                if sm + ss < sf[0][sb] + sf[1][sb]:
                    join[sb] = 1
                    sf[0][sb], sf[1][sb] = sm, ss
                    for b in range(nb):
                        s[b][0][sb], s[b][1][sb] = mid[b], side[b]
        bits = bit_allocation(cfg, sf)
        w = BitWriter()
        hdr = [SYNC, (cfg.freq << 6) | (BLOCKS.index(nb) << 4) | (cfg.mode << 2) | (cfg.alloc << 1) | 1,
               cfg.bitpool]
        w.put(hdr[0], 8)
        w.put(hdr[1], 8)
        w.put(hdr[2], 8)
        w.put(0, 8)   # CRC, filled in below
        crc_from = len(w.bits)
        if cfg.mode == JOINT:
            for sb in range(8):
                w.put(join[sb], 1)
        for ch in range(2):
            for sb in range(8):
                w.put(sf[ch][sb], 4)
        crcbits = [(hdr[1] >> (7 - i)) & 1 for i in range(8)] + [(hdr[2] >> (7 - i)) & 1 for i in range(8)] + \
            w.bits[crc_from:]
        crc = crc8(crcbits)
        for i in range(8):
            w.bits[24 + i] = (crc >> (7 - i)) & 1
        for blk in range(nb):
            for ch in range(2):
                for sb in range(8):
                    b = bits[ch][sb]
                    if not b:
                        continue
                    levels = (1 << b) - 1
                    sfv = 1 << (sf[ch][sb] + 9)
                    v = max(-sfv + 1, min(sfv - 1, s[blk][ch][sb]))
                    w.put(((v + sfv) * levels) >> (sf[ch][sb] + 10), b)
        return w.tobytes(cfg.frame_length())

    def encode(self, pcm):
        """Whole frames of interleaved stereo PCM; a partial last frame is
        padded with zeros (as Aurora's encoder pads the end of a stream)."""
        step = self.cfg.blocks * 8 * 2
        if len(pcm) % step:
            pcm = list(pcm) + [0] * (step - len(pcm) % step)
        return b"".join(self.frame(pcm[i:i + step]) for i in range(0, len(pcm), step))


def snr(ref, test, delay=73 * 2, skip=1024):
    """SNR in dB of test (decoded, delayed by the filter bank's 73 samples)
    against ref, both interleaved stereo."""
    num = den = 0.0
    for i in range(skip, len(ref) - delay - skip):
        r, t = ref[i], test[i + delay]
        num += r * r
        den += (r - t) * (r - t)
    return 99.0 if den == 0 else 10 * math.log10(num / den)


def fnv1a64(data):
    h = 0xCBF29CE484222325
    for b in data:
        h = ((h ^ b) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def test_signal(n):
    """Integer-only stereo test signal (shared with tests/host/test_btaudio.c):
    triangle waves plus LCG noise, full scale peaks."""
    out, seed = [], 1
    for i in range(n):
        seed = (seed * 1103515245 + 12345) & 0xFFFFFFFF
        noise = ((seed >> 16) & 0x3FF) - 512
        tl = (i * 300) % 96000
        tl = tl if tl < 48000 else 96000 - tl
        tr = (i * 77) % 20000
        tr = tr if tr < 10000 else 20000 - tr
        l = (tl - 24000) + noise
        r = (tr - 5000) * 3 - noise * 4
        out += [max(-32768, min(32767, l)), max(-32768, min(32767, r))]
    return out


def pcm_from_wav_frames(frames):
    out = []
    for l, r in frames:
        out += [l, r]
    return out


if __name__ == "__main__":   # self-check: python tools/sbc_ref.py
    import sys
    from pathlib import Path
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import sounds
    src = pcm_from_wav_frames(sounds.test_samples(0.25))
    enc = Encoder(Config())
    stream = enc.encode(src)
    dec = decode(stream)
    print(f"{Config()}: {len(stream)} bytes in {len(split_frames(stream))} frames, "
          f"fnv1a64(first 40 frames) {fnv1a64(stream[:40 * Config().frame_length()]):#018x}, "
          f"SNR {snr(src, dec):.1f} dB")
    for bp, mode, alloc, blocks in ((51, JOINT, LOUDNESS, 16), (35, STEREO, SNR, 8), (2, JOINT, SNR, 4),
                                    (250, STEREO, LOUDNESS, 16)):
        cfg = Config(blocks=blocks, mode=mode, alloc=alloc, bitpool=bp)
        sig = test_signal(cfg.blocks * 8 * 30)
        st = Encoder(cfg).encode(sig)
        print(f"test_signal {cfg}: fnv1a64 {fnv1a64(st):#018x} ({len(st)} bytes), SNR {snr(sig, decode(st)):.1f} dB")
