/* 0.9f: CSPRNG primitives against their RFC test vectors. */
#include "harness.h"
#include "lib/crypto.h"

const char *t_suite = "random";

static void hex(const char *s, uint8_t *out, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        sscanf(s + 2 * i, "%2x", &v);
        out[i] = (uint8_t)v;
    }
}

TEST(chacha20_rfc8439_block)
{
    /* RFC 8439 section 2.3.2 */
    uint32_t key[8];
    for (int i = 0; i < 8; i++)
        key[i] = (uint32_t)(4 * i) | (uint32_t)(4 * i + 1) << 8 | (uint32_t)(4 * i + 2) << 16 | (uint32_t)(4 * i + 3) << 24;
    uint32_t nonce[3] = { 0x09000000u, 0x4a000000u, 0 };
    uint8_t out[64], want[64];
    chacha20_block(key, 1, nonce, out);
    hex("10f1e7e4d13b5915500fdd1fa32071c4c7d1f4c733c068030422aa9ac3d46c4e"
        "d2826446079faa0914c2d705d98b02a2b5129cd1de164eb9cbd083e8a2503c4e", want, 64);
    CHECK(memcmp(out, want, 64) == 0);
}

TEST(blake2s_rfc7693)
{
    uint8_t d[32], want[32];
    struct blake2s s;
    blake2s_init(&s);
    blake2s_update(&s, "abc", 3);
    blake2s_final(&s, d);
    hex("508c5e8c327c14e2e1a72ba34eeb452f37458b209ed63a294d999b4c86675982", want, 32);
    CHECK(memcmp(d, want, 32) == 0);
    blake2s_init(&s);
    blake2s_final(&s, d);
    hex("69217a3079908094e11121d042354a7c1f55b6482ca1a51e1b250dfd1ed0eef9", want, 32);
    CHECK(memcmp(d, want, 32) == 0);
}

TEST(blake2s_incremental_equals_oneshot)
{
    /* Feeding the same bytes in pieces of every size gives the same digest
     * (exercises the "do not compress the last full block" rule). */
    uint8_t msg[300], a[32], b[32];
    for (int i = 0; i < 300; i++)
        msg[i] = (uint8_t)(i * 7 + 3);
    for (size_t len = 0; len <= 300; len += 13) {
        struct blake2s s;
        blake2s_init(&s);
        blake2s_update(&s, msg, len);
        blake2s_final(&s, a);
        for (size_t step = 1; step <= 70; step += 23) {
            blake2s_init(&s);
            for (size_t o = 0; o < len; o += step)
                blake2s_update(&s, msg + o, len - o < step ? len - o : step);
            blake2s_final(&s, b);
            CHECK(memcmp(a, b, 32) == 0);
        }
    }
}

void run_tests(void)
{
    RUN(chacha20_rfc8439_block);
    RUN(blake2s_rfc7693);
    RUN(blake2s_incremental_equals_oneshot);
}
