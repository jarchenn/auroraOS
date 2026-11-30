/* SBC encoder (2.2): see sbc.h. Steps per frame (A2DP 1.3 appendix B):
 * polyphase analysis (12.5.1, figure 12.4), scale factors, joint-stereo
 * decision per subband, bit allocation (12.6.3), quantization (12.6.4),
 * packing and the CRC (12.6.2). */
#include "sbc.h"
#include <string.h>

/* The specification's analysis window for 8 subbands (table 12.23 with the
 * sign of every second block of 16 taps folded in, as figure 12.4 uses it)
 * in Q30: round(C[i] * 2^30). tools/sbc_ref.py recomputes it from the
 * table's decimal values and must agree. */
static const int32_t sbc_c8[80] = {
    0, 168122, 368569, 595519, 884677, 1223985, 1585274, 1915252,
    2160181, 2258852, 2141627, 1735771, 968681, -191991, -1771385, -3755063,
    6076836, 8621515, 11229669, 13687238, 15733030, 17077392, 17417002, 16448018,
    13891192, 9510749, 3139712, -5278279, -15720018, -28035265, -41956610, -57109432,
    73013309, 89104205, 104770779, 119396536, 132354301, 143091576, 151132925, 156111160,
    157791803, 156111160, 151132925, 143091576, 132354301, 119396536, 104770779, 89104205,
    -73013309, -57109432, -41956610, -28035265, -15720018, -5278279, 3139712, 9510749,
    13891192, 16448018, 17417002, 17077392, 15733030, 13687238, 11229669, 8621515,
    -6076836, -3755063, -1771385, -191991, 968681, 1735771, 2141627, 2258852,
    2160181, 1915252, 1585274, 1223985, 884677, 595519, 368569, 168122,
};

/* M[k][i] = cos((k + 0.5)(i - 4) pi / 8) in Q30. */
static const int32_t sbc_m8[8][16] = {
    { 759250125, 892783698, 992008094, 1053110176, 1073741824, 1053110176, 992008094, 892783698, 759250125,
      596538995, 410903207, 209476638, 0, -209476638, -410903207, -596538995 },
    { -759250125, -209476638, 410903207, 892783698, 1073741824, 892783698, 410903207, -209476638, -759250125,
      -1053110176, -992008094, -596538995, 0, 596538995, 992008094, 1053110176 },
    { -759250125, -1053110176, -410903207, 596538995, 1073741824, 596538995, -410903207, -1053110176, -759250125,
      209476638, 992008094, 892783698, 0, -892783698, -992008094, -209476638 },
    { 759250125, -596538995, -992008094, 209476638, 1073741824, 209476638, -992008094, -596538995, 759250125,
      892783698, -410903207, -1053110176, 0, 1053110176, 410903207, -892783698 },
    { 759250125, 596538995, -992008094, -209476638, 1073741824, -209476638, -992008094, 596538995, 759250125,
      -892783698, -410903207, 1053110176, 0, -1053110176, 410903207, 892783698 },
    { -759250125, 1053110176, -410903207, -596538995, 1073741824, -596538995, -410903207, 1053110176, -759250125,
      -209476638, 992008094, -892783698, 0, 892783698, -992008094, 209476638 },
    { -759250125, 209476638, 410903207, -892783698, 1073741824, -892783698, 410903207, 209476638, -759250125,
      1053110176, -992008094, 596538995, 0, -596538995, 992008094, -1053110176 },
    { 759250125, -892783698, 992008094, -1053110176, 1073741824, -1053110176, 992008094, -892783698, 759250125,
      -596538995, 410903207, -209476638, 0, 209476638, -410903207, 596538995 },
};

/* Loudness offsets for 8 subbands (table 12.20), by sampling frequency code. */
static const int8_t loud8[4][8] = {
    { -2, 0, 0, 0, 0, 0, 0, 1 },
    { -3, 0, 0, 0, 0, 0, 1, 2 },
    { -4, 0, 0, 0, 0, 0, 1, 2 },
    { -4, 0, 0, 0, 0, 0, 1, 2 },
};

/* Arithmetic shift right with rounding (floor of (v + 2^(s-1)) / 2^s). The
 * C standard leaves >> of a negative value implementation defined; every
 * compiler Aurora uses shifts arithmetically, and this helper spells the
 * floor out so the result does not depend on it. */
static inline int64_t rshr(int64_t v, int s)
{
    v += (int64_t)1 << (s - 1);
    return v >= 0 ? v >> s : -((-v + ((int64_t)1 << s) - 1) >> s);
}

static inline int32_t floor_half(int32_t v) { return v >= 0 ? v / 2 : -((-v + 1) / 2); }

int sbc_cfg_valid(const struct sbc_cfg *c)
{
    if (c->freq > 3 || (c->blocks != 4 && c->blocks != 8 && c->blocks != 12 && c->blocks != 16))
        return 0;
    if (c->subbands != 8 || (c->mode != SBC_MODE_STEREO && c->mode != SBC_MODE_JOINT) || c->alloc > 1)
        return 0;
    return c->bitpool >= 2 && c->bitpool <= 250;
}

int sbc_frame_length(const struct sbc_cfg *c)
{
    if (!sbc_cfg_valid(c))
        return 0;
    int join = c->mode == SBC_MODE_JOINT ? c->subbands : 0;
    return 4 + (4 * c->subbands * 2) / 8 + (join + c->blocks * c->bitpool + 7) / 8;
}

uint8_t sbc_crc8(const uint8_t *data, size_t bits)
{
    uint8_t crc = 0x0F;
    for (size_t i = 0; i < bits; i++) {
        int bit = data[i >> 3] >> (7 - (i & 7)) & 1;
        int top = crc >> 7 & 1;
        crc = (uint8_t)(crc << 1);
        if (top ^ bit)
            crc ^= 0x1D;
    }
    return crc;
}

void sbc_bit_alloc(const struct sbc_cfg *c, const uint8_t sf[2][8], int bits[2][8])
{
    int need[2][8], nsb = c->subbands, nch = 2;
    int maxneed = 0;
    for (int ch = 0; ch < nch; ch++)
        for (int sb = 0; sb < nsb; sb++) {
            int n;
            if (c->alloc == SBC_ALLOC_SNR) {
                n = sf[ch][sb];
            } else if (sf[ch][sb] == 0) {
                n = -5;
            } else {
                int loud = sf[ch][sb] - loud8[c->freq & 3][sb];
                n = loud > 0 ? loud / 2 : loud;
            }
            need[ch][sb] = n;
            if (n > maxneed)
                maxneed = n;
        }
    /* stereo and joint stereo: one pool shared by both channels */
    int bitcount = 0, slicecount = 0, bitslice = maxneed + 1;
    do {
        bitslice--;
        bitcount += slicecount;
        slicecount = 0;
        for (int ch = 0; ch < nch; ch++)
            for (int sb = 0; sb < nsb; sb++) {
                if (need[ch][sb] > bitslice + 1 && need[ch][sb] < bitslice + 16)
                    slicecount++;
                else if (need[ch][sb] == bitslice + 1)
                    slicecount += 2;
            }
    } while (bitcount + slicecount < c->bitpool);
    if (bitcount + slicecount == c->bitpool) {
        bitcount += slicecount;
        bitslice--;
    }
    for (int ch = 0; ch < nch; ch++)
        for (int sb = 0; sb < nsb; sb++) {
            if (need[ch][sb] < bitslice + 2)
                bits[ch][sb] = 0;
            else
                bits[ch][sb] = need[ch][sb] - bitslice < 16 ? need[ch][sb] - bitslice : 16;
        }
    int ch = 0, sb = 0;
    while (bitcount < c->bitpool && sb < nsb) {
        if (bits[ch][sb] >= 2 && bits[ch][sb] < 16) {
            bits[ch][sb]++;
            bitcount++;
        } else if (need[ch][sb] == bitslice + 1 && c->bitpool > bitcount + 1) {
            bits[ch][sb] = 2;
            bitcount += 2;
        }
        if (ch == 1) {
            ch = 0;
            sb++;
        } else {
            ch = 1;
        }
    }
    ch = 0;
    sb = 0;
    while (bitcount < c->bitpool && sb < nsb) {
        if (bits[ch][sb] < 16) {
            bits[ch][sb]++;
            bitcount++;
        }
        if (ch == 1) {
            ch = 0;
            sb++;
        } else {
            ch = 1;
        }
    }
}

int sbc_parse_header(const uint8_t *d, size_t n, struct sbc_cfg *c)
{
    if (n < 4 || d[0] != SBC_SYNC)
        return -1;
    static const uint8_t blk[4] = { 4, 8, 12, 16 };
    c->freq = d[1] >> 6;
    c->blocks = blk[d[1] >> 4 & 3];
    c->mode = d[1] >> 2 & 3;
    c->alloc = d[1] >> 1 & 1;
    c->subbands = (d[1] & 1) ? 8 : 4;
    c->bitpool = d[2];
    int len = sbc_frame_length(c);
    return len > 0 ? len : -1;
}

void sbc_enc_init(struct sbc_enc *e, const struct sbc_cfg *cfg)
{
    memset(e, 0, sizeof *e);
    e->cfg = *cfg;
    e->channels = 2;
}

/* Subband scale factor: the smallest sf with |s| < 2^(sf+1) for every block
 * (in Q8: 2^(sf+9)), at most 15. */
static uint8_t scale_factor(int32_t maxabs)
{
    uint8_t sf = 0;
    while (sf < 15 && maxabs >= ((int32_t)1 << (sf + 9)))
        sf++;
    return sf;
}

struct bitw {
    uint8_t *p;
    size_t cap, bit;
    int overflow;
};

static void put_bits(struct bitw *w, uint32_t v, int n)
{
    for (int i = n - 1; i >= 0; i--) {
        size_t byte = w->bit >> 3;
        if (byte >= w->cap) {
            w->overflow = 1;
            return;
        }
        if (v >> i & 1)
            w->p[byte] |= (uint8_t)(0x80 >> (w->bit & 7));
        w->bit++;
    }
}

int sbc_encode(struct sbc_enc *e, const int16_t *pcm, uint8_t *out, size_t cap)
{
    const struct sbc_cfg *c = &e->cfg;
    int len = sbc_frame_length(c);
    if (len <= 0 || (size_t)len > cap)
        return -1;
    int nb = c->blocks, nsb = c->subbands;
    static int32_t s[16][2][8]; /* subband samples, Q8 (not reentrant: one encoder runs at a time) */
    /* 1. analysis, block by block */
    for (int blk = 0; blk < nb; blk++)
        for (int ch = 0; ch < 2; ch++) {
            int32_t *x = e->x[ch];
            memmove(x + 8, x, 72 * sizeof x[0]);
            for (int i = 0; i < 8; i++)
                x[7 - i] = pcm[(blk * 8 + i) * 2 + ch];
            int64_t y[16];
            for (int i = 0; i < 16; i++) {
                int64_t acc = 0;
                for (int j = 0; j < 5; j++)
                    acc += (int64_t)sbc_c8[i + 16 * j] * x[i + 16 * j];
                y[i] = rshr(acc, 22);
            }
            for (int k = 0; k < 8; k++) {
                int64_t acc = 0;
                for (int i = 0; i < 16; i++)
                    acc += (int64_t)sbc_m8[k][i] * y[i];
                s[blk][ch][k] = (int32_t)rshr(acc, 30);
            }
        }
    /* 2. scale factors, joint stereo */
    uint8_t sf[2][8];
    uint8_t join = 0;
    for (int sb = 0; sb < nsb; sb++) {
        int32_t m[2] = { 0, 0 };
        for (int blk = 0; blk < nb; blk++)
            for (int ch = 0; ch < 2; ch++) {
                int32_t v = s[blk][ch][sb] < 0 ? -s[blk][ch][sb] : s[blk][ch][sb];
                if (v > m[ch])
                    m[ch] = v;
            }
        sf[0][sb] = scale_factor(m[0]);
        sf[1][sb] = scale_factor(m[1]);
        if (c->mode == SBC_MODE_JOINT && sb < nsb - 1) {
            int32_t mm = 0, ms = 0;
            for (int blk = 0; blk < nb; blk++) {
                int32_t mid = floor_half(s[blk][0][sb] + s[blk][1][sb]);
                int32_t side = floor_half(s[blk][0][sb] - s[blk][1][sb]);
                if ((mid < 0 ? -mid : mid) > mm)
                    mm = mid < 0 ? -mid : mid;
                if ((side < 0 ? -side : side) > ms)
                    ms = side < 0 ? -side : side;
            }
            uint8_t sm = scale_factor(mm), ss = scale_factor(ms);
            if (sm + ss < sf[0][sb] + sf[1][sb]) {
                join |= (uint8_t)(0x80 >> sb);
                sf[0][sb] = sm;
                sf[1][sb] = ss;
                for (int blk = 0; blk < nb; blk++) {
                    int32_t l = s[blk][0][sb], r = s[blk][1][sb];
                    s[blk][0][sb] = floor_half(l + r);
                    s[blk][1][sb] = floor_half(l - r);
                }
                e->joint_bands++;
            }
        }
    }
    /* 3. bit allocation */
    int bits[2][8];
    sbc_bit_alloc(c, (const uint8_t(*)[8])sf, bits);
    /* 4. header, join flags, scale factors, CRC */
    memset(out, 0, (size_t)len);
    static const uint8_t blkcode[17] = { [4] = 0, [8] = 1, [12] = 2, [16] = 3 };
    out[0] = SBC_SYNC;
    out[1] = (uint8_t)(c->freq << 6 | blkcode[nb] << 4 | c->mode << 2 | c->alloc << 1 | (nsb == 8));
    out[2] = c->bitpool;
    struct bitw w = { out, (size_t)len, 32, 0 };
    if (c->mode == SBC_MODE_JOINT)
        put_bits(&w, join, nsb); /* the last subband's bit is always 0 (RFA) */
    for (int ch = 0; ch < 2; ch++)
        for (int sb = 0; sb < nsb; sb++)
            put_bits(&w, sf[ch][sb], 4);
    /* CRC: header bytes 1 and 2, then the join flags and scale factors */
    {
        uint8_t tmp[2 + 1 + 8];
        size_t crcbits = 16 + (w.bit - 32);
        tmp[0] = out[1];
        tmp[1] = out[2];
        memcpy(tmp + 2, out + 4, (w.bit - 32 + 7) / 8);
        out[3] = sbc_crc8(tmp, crcbits);
    }
    /* 5. quantized samples */
    for (int blk = 0; blk < nb; blk++)
        for (int ch = 0; ch < 2; ch++)
            for (int sb = 0; sb < nsb; sb++) {
                int b = bits[ch][sb];
                if (!b)
                    continue;
                int64_t levels = ((int64_t)1 << b) - 1;
                int32_t sfv = (int32_t)1 << (sf[ch][sb] + 9);
                int32_t v = s[blk][ch][sb];
                if (v >= sfv)
                    v = sfv - 1;
                if (v <= -sfv)
                    v = -sfv + 1;
                uint32_t q = (uint32_t)(((int64_t)(v + sfv) * levels) >> (sf[ch][sb] + 10));
                put_bits(&w, q, b);
            }
    if (w.overflow)
        return -1;
    e->frames++;
    return len;
}
