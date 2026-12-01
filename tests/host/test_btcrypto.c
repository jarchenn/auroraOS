/* 2.1c: pairing cryptography (user/bt/btcrypto.c on BearSSL) against the
 * Bluetooth Core specification's sample data (Vol 3 Part H Appendix D;
 * Vol 2 Part G 7.1.2 for P-256), FIPS-197 and RFC 4493. */
#include "harness.h"
#include "btcrypto.h"

const char *t_suite = "btcrypto";

static void hex(const char *s, uint8_t *out, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        while (*s == ' ')
            s++;
        unsigned v;
        sscanf(s, "%2x", &v);
        out[i] = (uint8_t)v;
        s += 2;
    }
}

#define EXPECT_HEX(got, n, str)                                                                                     \
    do {                                                                                                            \
        uint8_t _e[64];                                                                                             \
        hex(str, _e, n);                                                                                            \
        CHECK(memcmp(got, _e, n) == 0);                                                                             \
    } while (0)

TEST(aes_fips197)
{
    uint8_t k[16], p[16], o[16];
    hex("000102030405060708090a0b0c0d0e0f", k, 16);
    hex("00112233445566778899aabbccddeeff", p, 16);
    bt_aes128(k, p, o);
    EXPECT_HEX(o, 16, "69c4e0d86a7b0430d8cdb78070b4c55a");
}

TEST(cmac_rfc4493)
{
    uint8_t k[16], m[64], o[16];
    hex("2b7e151628aed2a6abf7158809cf4f3c", k, 16);
    hex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411e5fbc1191a0a52ef"
        "f69f2445df4f9b17ad2b417be66c3710", m, 64);
    bt_aes_cmac(k, m, 0, o);
    EXPECT_HEX(o, 16, "bb1d6929e95937287fa37d129b756746");
    bt_aes_cmac(k, m, 16, o);
    EXPECT_HEX(o, 16, "070a16b46b4d4144f79bdd9dd04a287c");
    bt_aes_cmac(k, m, 40, o);
    EXPECT_HEX(o, 16, "dfa66747de9ae63030ca32611497c827");
    bt_aes_cmac(k, m, 64, o);
    EXPECT_HEX(o, 16, "51f0bebf7e3b9d92fc49741779363cfe");
}

/* Core spec Vol 2 Part G 7.1.2.1/7.1.2.2: P-256 data sets 1 and 2. */
TEST(p256_sample_data)
{
    uint8_t a[32], b[32], pa[64], pb[64], d1[32], d2[32];
    hex("3f49f6d4a3c55f3874c9b3e3d2103f504aff607beb40b7995899b8a6cd3c1abd", a, 32);
    hex("55188b3d32f6bb9a900afcfbeed4e72a59cb9ac2f19d7cfb6b4fdd49f47fc5fd", b, 32);
    CHECK(bt_p256_pub(a, pa));
    CHECK(bt_p256_pub(b, pb));
    EXPECT_HEX(pa, 64, "20b003d2f297be2c5e2c83a7e9f9a5b9eff49111acf4fddbcc0301480e359de6"
                       "dc809c49652aeb6d63329abf5a52155c766345c28fed3024741c8ed01589d28b");
    EXPECT_HEX(pb, 64, "1ea1f0f01faf1d9609592284f19e4c0047b58afd8615a69f559077b22faaa190"
                       "4c55f33e429dad377356703a9ab85160472d1130e28e36765f89aff915b1214a");
    CHECK(bt_p256_ecdh(a, pb, d1));
    CHECK(bt_p256_ecdh(b, pa, d2));
    EXPECT_HEX(d1, 32, "ec0234a357c8ad05341010a60a397d9b99796b13b4f866f1868d34f373bfa698");
    CHECK(memcmp(d1, d2, 32) == 0);
    CHECK(memcmp(pa, bt_smp_debug_pub, 64) == 0); /* data set 1's A is the debug key */
    /* data set 2 */
    hex("06a516693c9aa31a6084545d0c5db641b48572b97203ddffb7ac73f7d0457663", a, 32);
    hex("529aa0670d72cd6497502ed473502b037e8803b5c60829a5a3caa219505530ba", b, 32);
    CHECK(bt_p256_pub(a, pa));
    CHECK(bt_p256_pub(b, pb));
    EXPECT_HEX(pa, 32, "2c31a47b5779809ef44cb5eaaf5c3e43d5f8faad4a8794cb987e9b03745c78dd");
    EXPECT_HEX(pb, 32, "f465e43ff23d3f1b9dc7dfc04da8758184dbc966204796eccf0d6cf5e16500cc");
    CHECK(bt_p256_ecdh(a, pb, d1));
    EXPECT_HEX(d1, 32, "ab85843a2f6d883f62e5684b38e307335fe6e1945ecd19604105c6f23221eb69");
}

TEST(p256_rejects_bad_input)
{
    uint8_t a[32], pa[64], d[32], zero[32] = { 0 };
    hex("3f49f6d4a3c55f3874c9b3e3d2103f504aff607beb40b7995899b8a6cd3c1abd", a, 32);
    CHECK(bt_p256_pub(a, pa));
    CHECK(bt_p256_valid(pa));
    uint8_t off[64];
    memcpy(off, pa, 64);
    off[63] ^= 1; /* not on the curve */
    CHECK(!bt_p256_valid(off));
    CHECK(!bt_p256_ecdh(a, off, d));
    uint8_t allzero[64] = { 0 };
    CHECK(!bt_p256_valid(allzero));
    CHECK(!bt_p256_pub(zero, pa));             /* scalar 0 */
    uint8_t n[32];
    hex("ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551", n, 32);
    CHECK(!bt_p256_pub(n, pa));                /* scalar n */
    n[31] -= 1;
    CHECK(bt_p256_pub(n, pa));                 /* n - 1 is fine */
}

TEST(smp_functions_sample_data)
{
    uint8_t u[32], v[32], x[16], y[16], o[16], w[32], n1[16], n2[16], a1[7], a2[7], mk[16], ltk[16], r[16], io[3];
    hex("20b003d2f297be2c5e2c83a7e9f9a5b9eff49111acf4fddbcc0301480e359de6", u, 32);
    hex("55188b3d32f6bb9a900afcfbeed4e72a59cb9ac2f19d7cfb6b4fdd49f47fc5fd", v, 32);
    hex("d5cb8454d177733effffb2ec712baeab", x, 16);
    hex("a6e8e7cc25a75f6e216583f7ff3dc4cf", y, 16);
    bt_f4(u, v, x, 0, o);
    EXPECT_HEX(o, 16, "f2c916f107a9bd1cf1eda1bea974872d");
    hex("ec0234a357c8ad05341010a60a397d9b99796b13b4f866f1868d34f373bfa698", w, 32);
    memcpy(n1, x, 16);
    memcpy(n2, y, 16);
    hex("0056123737bfce", a1, 7);
    hex("00a713702dcfc1", a2, 7);
    bt_f5(w, n1, n2, a1, a2, mk, ltk);
    EXPECT_HEX(mk, 16, "2965f176a1084a02fd3f6a20ce636e20");
    EXPECT_HEX(ltk, 16, "6986791169d7cd23980522b594750a38");
    hex("12a3343bb453bb5408da42d20c2d0fc8", r, 16);
    hex("010102", io, 3);
    bt_f6(mk, n1, n2, r, io, a1, a2, o);
    EXPECT_HEX(o, 16, "e3c473989cd0e8c5d26c0b09da958f61");
    CHECK_EQ(bt_g2(u, v, x, y), 0x2f9ed5ba % 1000000);
    uint8_t irk[16], pr[3], h3[3];
    hex("ec0234a357c8ad05341010a60a397d9b", irk, 16);
    hex("708194", pr, 3);
    bt_ah(irk, pr, h3);
    EXPECT_HEX(h3, 3, "0dfbaa");
}

TEST(legacy_c1_s1_sample_data)
{
    uint8_t k[16] = { 0 }, r[16], preq[7], pres[7], ia[6], ra[6], o[16], r1[16], r2[16];
    hex("5783D52156AD6F0E6388274EC6702EE0", r, 16);
    hex("07071000000101", preq, 7);
    hex("05000800000302", pres, 7);
    hex("A1A2A3A4A5A6", ia, 6);
    hex("B1B2B3B4B5B6", ra, 6);
    bt_c1(k, r, preq, pres, 1, ia, 0, ra, o);
    EXPECT_HEX(o, 16, "1e1e3fef878988ead2a74dc5bef13b86");
    hex("000F0E0D0C0B0A091122334455667788", r1, 16);
    hex("010203040506070899AABBCCDDEEFF00", r2, 16);
    bt_s1(k, r1, r2, o);
    EXPECT_HEX(o, 16, "9a1fe1f0e8b0f49b5b4216ae796da062");
}

TEST(resolvable_private_address)
{
    /* IRK and prand from the ah sample: address = prand || hash, HCI order. */
    uint8_t irk_be[16], irk_le[16];
    hex("ec0234a357c8ad05341010a60a397d9b", irk_be, 16);
    bt_rev(irk_le, irk_be, 16);
    bt_addr_t a = { { 0xaa, 0xfb, 0x0d, 0x94, 0x81, 0x70 } };
    CHECK(bt_rpa_matches(&a, irk_le));
    a.b[0] ^= 1;
    CHECK(!bt_rpa_matches(&a, irk_le));
    bt_addr_t s = { { 0xaa, 0xfb, 0x0d, 0x94, 0x81, 0xF0 } }; /* static random: not resolvable */
    CHECK(!bt_rpa_matches(&s, irk_le));
}

TEST(constant_time_compare)
{
    uint8_t a[16] = { 1, 2, 3 }, b[16] = { 1, 2, 3 };
    CHECK(bt_ct_eq(a, b, 16));
    b[15] = 9;
    CHECK(!bt_ct_eq(a, b, 16));
}

void run_tests(void)
{
    RUN(aes_fips197);
    RUN(cmac_rfc4493);
    RUN(p256_sample_data);
    RUN(p256_rejects_bad_input);
    RUN(smp_functions_sample_data);
    RUN(legacy_c1_s1_sample_data);
    RUN(resolvable_private_address);
    RUN(constant_time_compare);
}
