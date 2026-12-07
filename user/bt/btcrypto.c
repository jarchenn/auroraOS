/* Pairing cryptography (see btcrypto.h). AES and P-256 are BearSSL's
 * constant-time implementations (br_aes_ct, br_ec_p256_m31). */
#include "btcrypto.h"
#include "bearssl_block.h"
#include "bearssl_ec.h"

void bt_aes128(const uint8_t key[16], const uint8_t in[16], uint8_t out[16])
{
    br_aes_ct_cbcenc_keys k;
    uint8_t iv[16] = { 0 };
    br_aes_ct_cbcenc_init(&k, key, 16);
    memcpy(out, in, 16);
    br_aes_ct_cbcenc_run(&k, iv, out, 16); /* one CBC block with a zero IV = ECB */
}

static void shl1(const uint8_t in[16], uint8_t out[16])
{
    uint8_t carry = 0;
    for (int i = 15; i >= 0; i--) {
        uint8_t b = in[i];
        out[i] = (uint8_t)(b << 1 | carry);
        carry = b >> 7;
    }
}

void bt_aes_cmac(const uint8_t key[16], const uint8_t *msg, size_t len, uint8_t out[16])
{
    br_aes_ct_cbcenc_keys k;
    br_aes_ct_cbcenc_init(&k, key, 16);
    uint8_t l[16] = { 0 }, k1[16], k2[16], iv[16] = { 0 };
    br_aes_ct_cbcenc_run(&k, iv, l, 16);
    shl1(l, k1);
    if (l[0] & 0x80)
        k1[15] ^= 0x87;
    shl1(k1, k2);
    if (k1[0] & 0x80)
        k2[15] ^= 0x87;
    size_t n = len ? (len + 15) / 16 : 1;
    bool complete = len && len % 16 == 0;
    uint8_t x[16] = { 0 }, blk[16];
    for (size_t i = 0; i + 1 < n; i++) {
        for (int j = 0; j < 16; j++)
            x[j] ^= msg[i * 16 + (size_t)j];
        memset(iv, 0, 16);
        br_aes_ct_cbcenc_run(&k, iv, x, 16);
    }
    size_t rest = len - (n - 1) * 16;
    memset(blk, 0, 16);
    memcpy(blk, msg + (n - 1) * 16, rest);
    if (complete) {
        for (int j = 0; j < 16; j++)
            blk[j] ^= k1[j];
    } else {
        blk[rest] = 0x80;
        for (int j = 0; j < 16; j++)
            blk[j] ^= k2[j];
    }
    for (int j = 0; j < 16; j++)
        x[j] ^= blk[j];
    memset(iv, 0, 16);
    br_aes_ct_cbcenc_run(&k, iv, x, 16);
    memcpy(out, x, 16);
}

/* ---- P-256 ------------------------------------------------------------------------ */

static const uint8_t p256_n[32] = {
    0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xbc, 0xe6, 0xfa, 0xad, 0xa7, 0x17, 0x9e, 0x84, 0xf3, 0xb9, 0xca, 0xc2, 0xfc, 0x63, 0x25, 0x51,
};

const uint8_t bt_smp_debug_pub[64] = {
    0x20, 0xb0, 0x03, 0xd2, 0xf2, 0x97, 0xbe, 0x2c, 0x5e, 0x2c, 0x83, 0xa7, 0xe9, 0xf9, 0xa5, 0xb9,
    0xef, 0xf4, 0x91, 0x11, 0xac, 0xf4, 0xfd, 0xdb, 0xcc, 0x03, 0x01, 0x48, 0x0e, 0x35, 0x9d, 0xe6,
    0xdc, 0x80, 0x9c, 0x49, 0x65, 0x2a, 0xeb, 0x6d, 0x63, 0x32, 0x9a, 0xbf, 0x5a, 0x52, 0x15, 0x5c,
    0x76, 0x63, 0x45, 0xc2, 0x8f, 0xed, 0x30, 0x24, 0x74, 0x1c, 0x8e, 0xd0, 0x15, 0x89, 0xd2, 0x8b,
};

static bool scalar_ok(const uint8_t d[32])
{
    bool zero = true;
    for (int i = 0; i < 32; i++)
        zero &= d[i] == 0;
    if (zero)
        return false;
    for (int i = 0; i < 32; i++) { /* d < n */
        if (d[i] != p256_n[i])
            return d[i] < p256_n[i];
    }
    return false;
}

bool bt_p256_pub(const uint8_t priv[32], uint8_t pub[64])
{
    if (!scalar_ok(priv))
        return false;
    uint8_t r[65];
    if (br_ec_p256_m31.mulgen(r, priv, 32, BR_EC_secp256r1) != 65 || r[0] != 4)
        return false;
    memcpy(pub, r + 1, 64);
    return true;
}

bool bt_p256_keygen(bt_rand_fn rnd, void *ctx, uint8_t priv[32], uint8_t pub[64])
{
    for (int tries = 0; tries < 16; tries++) {
        rnd(ctx, priv, 32);
        if (bt_p256_pub(priv, pub))
            return true;
    }
    return false;
}

bool bt_p256_valid(const uint8_t pub[64])
{
    uint8_t g[65];
    g[0] = 4;
    memcpy(g + 1, pub, 64);
    static const uint8_t one[1] = { 1 };
    return br_ec_p256_m31.mul(g, 65, one, 1, BR_EC_secp256r1) == 1; /* decodes and checks the point */
}

bool bt_p256_ecdh(const uint8_t priv[32], const uint8_t peer[64], uint8_t dhkey[32])
{
    if (!scalar_ok(priv))
        return false;
    uint8_t g[65];
    g[0] = 4;
    memcpy(g + 1, peer, 64);
    if (br_ec_p256_m31.mul(g, 65, priv, 32, BR_EC_secp256r1) != 1)
        return false;
    memcpy(dhkey, g + 1, 32);
    return true;
}

/* ---- Security Manager functions ----------------------------------------------------- */

void bt_c1(const uint8_t k[16], const uint8_t r[16], const uint8_t preq[7], const uint8_t pres[7], uint8_t iat,
           const uint8_t ia[6], uint8_t rat, const uint8_t ra[6], uint8_t out[16])
{
    uint8_t p1[16], p2[16] = { 0 }, t[16];
    memcpy(p1, pres, 7);
    memcpy(p1 + 7, preq, 7);
    p1[14] = rat & 1;
    p1[15] = iat & 1;
    memcpy(p2 + 4, ia, 6);
    memcpy(p2 + 10, ra, 6);
    for (int i = 0; i < 16; i++)
        t[i] = r[i] ^ p1[i];
    bt_aes128(k, t, t);
    for (int i = 0; i < 16; i++)
        t[i] ^= p2[i];
    bt_aes128(k, t, out);
}

void bt_s1(const uint8_t k[16], const uint8_t r1[16], const uint8_t r2[16], uint8_t out[16])
{
    uint8_t r[16];
    memcpy(r, r1 + 8, 8);
    memcpy(r + 8, r2 + 8, 8);
    bt_aes128(k, r, out);
}

void bt_ah(const uint8_t irk[16], const uint8_t r[3], uint8_t out[3])
{
    uint8_t b[16] = { 0 }, e[16];
    memcpy(b + 13, r, 3);
    bt_aes128(irk, b, e);
    memcpy(out, e + 13, 3);
}

void bt_f4(const uint8_t u[32], const uint8_t v[32], const uint8_t x[16], uint8_t z, uint8_t out[16])
{
    uint8_t m[65];
    memcpy(m, u, 32);
    memcpy(m + 32, v, 32);
    m[64] = z;
    bt_aes_cmac(x, m, sizeof m, out);
}

static const uint8_t f5_salt[16] = { 0x6C, 0x88, 0x83, 0x91, 0xAA, 0xF5, 0xA5, 0x38,
                                     0x60, 0x37, 0x0B, 0xDB, 0x5A, 0x60, 0x83, 0xBE };

void bt_f5(const uint8_t w[32], const uint8_t n1[16], const uint8_t n2[16], const uint8_t a1[7], const uint8_t a2[7],
           uint8_t mackey[16], uint8_t ltk[16])
{
    uint8_t t[16], m[53];
    bt_aes_cmac(f5_salt, w, 32, t);
    m[1] = 'b';
    m[2] = 't';
    m[3] = 'l';
    m[4] = 'e';
    memcpy(m + 5, n1, 16);
    memcpy(m + 21, n2, 16);
    memcpy(m + 37, a1, 7);
    memcpy(m + 44, a2, 7);
    m[51] = 0x01;
    m[52] = 0x00;
    m[0] = 0;
    bt_aes_cmac(t, m, sizeof m, mackey);
    m[0] = 1;
    bt_aes_cmac(t, m, sizeof m, ltk);
}

void bt_f6(const uint8_t w[16], const uint8_t n1[16], const uint8_t n2[16], const uint8_t r[16], const uint8_t iocap[3],
           const uint8_t a1[7], const uint8_t a2[7], uint8_t out[16])
{
    uint8_t m[65];
    memcpy(m, n1, 16);
    memcpy(m + 16, n2, 16);
    memcpy(m + 32, r, 16);
    memcpy(m + 48, iocap, 3);
    memcpy(m + 51, a1, 7);
    memcpy(m + 58, a2, 7);
    bt_aes_cmac(w, m, sizeof m, out);
}

uint32_t bt_g2(const uint8_t u[32], const uint8_t v[32], const uint8_t x[16], const uint8_t y[16])
{
    uint8_t m[80], o[16];
    memcpy(m, u, 32);
    memcpy(m + 32, v, 32);
    memcpy(m + 64, y, 16);
    bt_aes_cmac(x, m, sizeof m, o);
    uint32_t val = (uint32_t)o[12] << 24 | (uint32_t)o[13] << 16 | (uint32_t)o[14] << 8 | o[15];
    return val % 1000000u;
}

bool bt_rpa_matches(const bt_addr_t *rpa, const uint8_t irk_le[16])
{
    if ((rpa->b[5] & 0xC0) != 0x40)
        return false;
    uint8_t irk[16], r[3], h[3];
    bt_rev(irk, irk_le, 16);
    r[0] = rpa->b[5];
    r[1] = rpa->b[4];
    r[2] = rpa->b[3];
    bt_ah(irk, r, h);
    return h[0] == rpa->b[2] && h[1] == rpa->b[1] && h[2] == rpa->b[0];
}

bool bt_ct_eq(const uint8_t *a, const uint8_t *b, size_t n)
{
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++)
        d |= a[i] ^ b[i];
    return d == 0;
}
