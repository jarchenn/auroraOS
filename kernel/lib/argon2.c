/* BLAKE2b (RFC 7693) and Argon2id v1.3 (RFC 9106), see lib/argon2.h.
 * The Argon2 structure follows the RFC's description and the reference
 * implementation's order of operations (lanes computed one after the
 * other within each slice). Portable; little-endian hosts only (x86-64). */
#include "lib/argon2.h"
#include "lib/aes.h" /* secure_zero */
#include "lib.h"

/* ---- BLAKE2b -------------------------------------------------------------------- */

static const uint64_t iv[8] = {
    0x6a09e667f3bcc908ull, 0xbb67ae8584caa73bull, 0x3c6ef372fe94f82bull, 0xa54ff53a5f1d36f1ull,
    0x510e527fade682d1ull, 0x9b05688c2b3e6c1full, 0x1f83d9abfb41bd6bull, 0x5be0cd19137e2179ull,
};

static const uint8_t sigma[12][16] = {
    { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 },
    { 14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3 },
    { 11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4 },
    { 7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8 },
    { 9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13 },
    { 2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9 },
    { 12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11 },
    { 13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10 },
    { 6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5 },
    { 10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0 },
    { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 },
    { 14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3 },
};

static uint64_t rotr64(uint64_t x, unsigned n) { return (x >> n) | (x << (64 - n)); }
static uint64_t ld64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--)
        v = v << 8 | p[i];
    return v;
}
static void st32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static void compress(struct blake2b *s, const uint8_t *block, bool last)
{
    uint64_t m[16], v[16];
    for (int i = 0; i < 16; i++)
        m[i] = ld64(block + 8 * i);
    for (int i = 0; i < 8; i++) {
        v[i] = s->h[i];
        v[i + 8] = iv[i];
    }
    v[12] ^= s->t[0];
    v[13] ^= s->t[1];
    if (last)
        v[14] = ~v[14];
#define B2G(a, b, c, d, x, y)                  \
    do {                                       \
        v[a] = v[a] + v[b] + (x);              \
        v[d] = rotr64(v[d] ^ v[a], 32);        \
        v[c] = v[c] + v[d];                    \
        v[b] = rotr64(v[b] ^ v[c], 24);        \
        v[a] = v[a] + v[b] + (y);              \
        v[d] = rotr64(v[d] ^ v[a], 16);        \
        v[c] = v[c] + v[d];                    \
        v[b] = rotr64(v[b] ^ v[c], 63);        \
    } while (0)
    for (int r = 0; r < 12; r++) {
        const uint8_t *z = sigma[r];
        B2G(0, 4, 8, 12, m[z[0]], m[z[1]]);
        B2G(1, 5, 9, 13, m[z[2]], m[z[3]]);
        B2G(2, 6, 10, 14, m[z[4]], m[z[5]]);
        B2G(3, 7, 11, 15, m[z[6]], m[z[7]]);
        B2G(0, 5, 10, 15, m[z[8]], m[z[9]]);
        B2G(1, 6, 11, 12, m[z[10]], m[z[11]]);
        B2G(2, 7, 8, 13, m[z[12]], m[z[13]]);
        B2G(3, 4, 9, 14, m[z[14]], m[z[15]]);
    }
#undef B2G
    for (int i = 0; i < 8; i++)
        s->h[i] ^= v[i] ^ v[i + 8];
}

bool blake2b_init(struct blake2b *s, size_t outlen, const void *key, size_t keylen)
{
    if (!outlen || outlen > 64 || keylen > 64)
        return false;
    memset(s, 0, sizeof *s);
    for (int i = 0; i < 8; i++)
        s->h[i] = iv[i];
    s->h[0] ^= 0x01010000ull ^ ((uint64_t)keylen << 8) ^ outlen;
    s->outlen = outlen;
    if (keylen) {
        uint8_t blk[128];
        memset(blk, 0, sizeof blk);
        memcpy(blk, key, keylen);
        blake2b_update(s, blk, 128);
        secure_zero(blk, sizeof blk);
    }
    return true;
}

void blake2b_update(struct blake2b *s, const void *data, size_t len)
{
    const uint8_t *in = data;
    while (len) {
        if (s->n == 128) {
            s->t[0] += 128;
            if (s->t[0] < 128)
                s->t[1]++;
            compress(s, s->buf, false);
            s->n = 0;
        }
        size_t take = 128 - s->n;
        if (take > len)
            take = len;
        memcpy(s->buf + s->n, in, take);
        s->n += take;
        in += take;
        len -= take;
    }
}

void blake2b_final(struct blake2b *s, uint8_t *out)
{
    s->t[0] += s->n;
    if (s->t[0] < s->n)
        s->t[1]++;
    memset(s->buf + s->n, 0, 128 - s->n);
    compress(s, s->buf, true);
    uint8_t full[64];
    for (int i = 0; i < 8; i++)
        for (int k = 0; k < 8; k++)
            full[8 * i + k] = (uint8_t)(s->h[i] >> (8 * k));
    memcpy(out, full, s->outlen);
    secure_zero(full, sizeof full);
    secure_zero(s, sizeof *s);
}

void blake2b(uint8_t *out, size_t outlen, const void *data, size_t len)
{
    struct blake2b s;
    blake2b_init(&s, outlen, NULL, 0);
    blake2b_update(&s, data, len);
    blake2b_final(&s, out);
}

/* H' (RFC 9106 section 3.3): variable-length hash. */
static void blake2b_long(uint8_t *out, size_t outlen, const uint8_t *in, size_t inlen)
{
    uint8_t lenb[4];
    st32(lenb, (uint32_t)outlen);
    struct blake2b s;
    if (outlen <= 64) {
        blake2b_init(&s, outlen, NULL, 0);
        blake2b_update(&s, lenb, 4);
        blake2b_update(&s, in, inlen);
        blake2b_final(&s, out);
        return;
    }
    uint8_t v[64], w[64];
    blake2b_init(&s, 64, NULL, 0);
    blake2b_update(&s, lenb, 4);
    blake2b_update(&s, in, inlen);
    blake2b_final(&s, v);
    memcpy(out, v, 32);
    out += 32;
    size_t left = outlen - 32;
    while (left > 64) {
        memcpy(w, v, 64);
        blake2b(v, 64, w, 64);
        memcpy(out, v, 32);
        out += 32;
        left -= 32;
    }
    memcpy(w, v, 64);
    blake2b(v, left, w, 64);
    memcpy(out, v, left);
    secure_zero(v, sizeof v);
    secure_zero(w, sizeof w);
}

/* ---- Argon2id --------------------------------------------------------------------- */

#define QW 128 /* 64-bit words per 1 KiB block */
#define SYNC 4

static uint64_t fblamka(uint64_t x, uint64_t y)
{
    return x + y + 2 * ((x & 0xFFFFFFFFull) * (y & 0xFFFFFFFFull));
}

#define AG(a, b, c, d)                  \
    do {                                \
        a = fblamka(a, b);              \
        d = rotr64(d ^ a, 32);          \
        c = fblamka(c, d);              \
        b = rotr64(b ^ c, 24);          \
        a = fblamka(a, b);              \
        d = rotr64(d ^ a, 16);          \
        c = fblamka(c, d);              \
        b = rotr64(b ^ c, 63);          \
    } while (0)

static void round_nomsg(uint64_t *v0, uint64_t *v1, uint64_t *v2, uint64_t *v3, uint64_t *v4, uint64_t *v5,
                        uint64_t *v6, uint64_t *v7, uint64_t *v8, uint64_t *v9, uint64_t *v10, uint64_t *v11,
                        uint64_t *v12, uint64_t *v13, uint64_t *v14, uint64_t *v15)
{
    AG(*v0, *v4, *v8, *v12);
    AG(*v1, *v5, *v9, *v13);
    AG(*v2, *v6, *v10, *v14);
    AG(*v3, *v7, *v11, *v15);
    AG(*v0, *v5, *v10, *v15);
    AG(*v1, *v6, *v11, *v12);
    AG(*v2, *v7, *v8, *v13);
    AG(*v3, *v4, *v9, *v14);
}

/* next = G(prev, ref) (xor next when with_xor). */
static void fill_block(const uint64_t *prev, const uint64_t *ref, uint64_t *next, bool with_xor)
{
    uint64_t r[QW], tmp[QW];
    for (int i = 0; i < QW; i++) {
        r[i] = ref[i] ^ prev[i];
        tmp[i] = r[i] ^ (with_xor ? next[i] : 0);
    }
    for (int i = 0; i < 8; i++) {
        uint64_t *q = r + 16 * i;
        round_nomsg(&q[0], &q[1], &q[2], &q[3], &q[4], &q[5], &q[6], &q[7], &q[8], &q[9], &q[10], &q[11], &q[12],
                    &q[13], &q[14], &q[15]);
    }
    for (int i = 0; i < 8; i++) {
        uint64_t *q = r + 2 * i;
        round_nomsg(&q[0], &q[1], &q[16], &q[17], &q[32], &q[33], &q[48], &q[49], &q[64], &q[65], &q[80], &q[81],
                    &q[96], &q[97], &q[112], &q[113]);
    }
    for (int i = 0; i < QW; i++)
        next[i] = tmp[i] ^ r[i];
}

struct inst {
    const struct argon2_mem *mem;
    uint32_t passes, lanes, lane_len, seg_len, mblocks;
};

static uint64_t *blk(const struct inst *in, uint32_t lane, uint32_t idx)
{
    return in->mem->block(in->mem->ctx, lane * in->lane_len + idx);
}

static void next_addresses(uint64_t *addr, uint64_t *input, const uint64_t *zero)
{
    input[6]++;
    fill_block(zero, input, addr, false);
    fill_block(zero, addr, addr, false);
}

static uint32_t index_alpha(const struct inst *in, uint32_t pass, uint32_t slice, uint32_t index, uint32_t rand32,
                            bool same_lane)
{
    uint32_t area;
    if (pass == 0) {
        if (slice == 0)
            area = index - 1;
        else if (same_lane)
            area = slice * in->seg_len + index - 1;
        else
            area = slice * in->seg_len + (index == 0 ? (uint32_t)-1 : 0);
    } else {
        if (same_lane)
            area = in->lane_len - in->seg_len + index - 1;
        else
            area = in->lane_len - in->seg_len + (index == 0 ? (uint32_t)-1 : 0);
    }
    uint64_t rel = rand32;
    rel = rel * rel >> 32;
    rel = area - 1 - ((uint64_t)area * rel >> 32);
    uint32_t start = 0;
    if (pass != 0)
        start = slice == SYNC - 1 ? 0 : (slice + 1) * in->seg_len;
    return (uint32_t)((start + rel) % in->lane_len);
}

static void fill_segment(const struct inst *in, uint32_t pass, uint32_t lane, uint32_t slice, uint64_t *addr,
                         uint64_t *input, uint64_t *zero)
{
    bool indep = pass == 0 && slice < SYNC / 2; /* Argon2id */
    if (indep) {
        memset(zero, 0, QW * 8);
        memset(input, 0, QW * 8);
        input[0] = pass;
        input[1] = lane;
        input[2] = slice;
        input[3] = in->mblocks;
        input[4] = in->passes;
        input[5] = 2; /* Argon2id */
    }
    uint32_t start = 0;
    if (pass == 0 && slice == 0) {
        start = 2;
        if (indep)
            next_addresses(addr, input, zero);
    }
    uint32_t cur = slice * in->seg_len + start; /* index within the lane */
    for (uint32_t i = start; i < in->seg_len; i++, cur++) {
        uint32_t prev = cur == 0 ? in->lane_len - 1 : cur - 1;
        uint64_t pr;
        if (indep) {
            if (i % QW == 0)
                next_addresses(addr, input, zero);
            pr = addr[i % QW];
        } else {
            pr = blk(in, lane, prev)[0];
        }
        uint32_t ref_lane = (uint32_t)((pr >> 32) % in->lanes);
        if (pass == 0 && slice == 0)
            ref_lane = lane;
        uint32_t ref = index_alpha(in, pass, slice, i, (uint32_t)pr, ref_lane == lane);
        fill_block(blk(in, lane, prev), blk(in, ref_lane, ref), blk(in, lane, cur), pass != 0);
    }
}

uint32_t argon2_blocks(const struct argon2_params *p)
{
    uint32_t lanes = p->lanes ? p->lanes : 1;
    uint32_t m = p->m_kib;
    if (m < 2 * SYNC * lanes)
        m = 2 * SYNC * lanes;
    return (m / (lanes * SYNC)) * lanes * SYNC;
}

int argon2id(const struct argon2_params *p, const uint8_t *pwd, size_t pwd_len, const uint8_t *salt, size_t salt_len,
             const struct argon2_mem *mem, uint8_t *tag, size_t tag_len)
{
    if (!p->t_cost || !p->lanes || p->lanes > 16 || p->m_kib < 8 * p->lanes || salt_len < 8 || tag_len < 4 ||
        tag_len > 1024 || !mem || !mem->block)
        return ARGON2_E_PARAM;
    struct inst in;
    in.mem = mem;
    in.passes = p->t_cost;
    in.lanes = p->lanes;
    in.mblocks = argon2_blocks(p);
    in.seg_len = in.mblocks / (p->lanes * SYNC);
    in.lane_len = in.seg_len * SYNC;
    /* H0 */
    uint8_t h0[72], w[4];
    struct blake2b s;
    blake2b_init(&s, 64, NULL, 0);
#define U32(v) do { st32(w, (uint32_t)(v)); blake2b_update(&s, w, 4); } while (0)
    U32(p->lanes);
    U32(tag_len);
    U32(p->m_kib);
    U32(p->t_cost);
    U32(0x13);
    U32(2);
    U32(pwd_len);
    blake2b_update(&s, pwd, pwd_len);
    U32(salt_len);
    blake2b_update(&s, salt, salt_len);
    U32(p->secret_len);
    if (p->secret_len)
        blake2b_update(&s, p->secret, p->secret_len);
    U32(p->ad_len);
    if (p->ad_len)
        blake2b_update(&s, p->ad, p->ad_len);
#undef U32
    blake2b_final(&s, h0);
    uint8_t bytes[1024];
    for (uint32_t l = 0; l < p->lanes; l++)
        for (uint32_t k = 0; k < 2; k++) {
            st32(h0 + 64, k);
            st32(h0 + 68, l);
            blake2b_long(bytes, 1024, h0, 72);
            uint64_t *b = blk(&in, l, k);
            for (int i = 0; i < QW; i++)
                b[i] = ld64(bytes + 8 * i);
        }
    secure_zero(h0, sizeof h0);
    uint64_t addr[QW], input[QW], zero[QW];
    for (uint32_t pass = 0; pass < in.passes; pass++)
        for (uint32_t slice = 0; slice < SYNC; slice++)
            for (uint32_t l = 0; l < p->lanes; l++)
                fill_segment(&in, pass, l, slice, addr, input, zero);
    /* Final block: xor of the last column. */
    uint64_t fin[QW];
    memcpy(fin, blk(&in, 0, in.lane_len - 1), sizeof fin);
    for (uint32_t l = 1; l < p->lanes; l++) {
        const uint64_t *b = blk(&in, l, in.lane_len - 1);
        for (int i = 0; i < QW; i++)
            fin[i] ^= b[i];
    }
    for (int i = 0; i < QW; i++)
        for (int k = 0; k < 8; k++)
            bytes[8 * i + k] = (uint8_t)(fin[i] >> (8 * k));
    blake2b_long(tag, tag_len, bytes, 1024);
    secure_zero(bytes, sizeof bytes);
    secure_zero(fin, sizeof fin);
    secure_zero(addr, sizeof addr);
    /* Wipe the memory: it held values derived from the passphrase. */
    for (uint32_t i = 0; i < in.mblocks; i++)
        secure_zero(mem->block(mem->ctx, i), 1024);
    return ARGON2_OK;
}
