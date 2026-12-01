/* 1.7: AES (FIPS-197), XTS-AES (IEEE 1619-2007), BLAKE2b (RFC 7693) and
 * Argon2id (RFC 9106) against published test vectors, plus the encrypted
 * block device and its header (fs/crypt.c). */
#include "harness.h"
#include "lib/aes.h"
#include "lib/argon2.h"
#include "fs/crypt.h"
#include "fs/pfs.h"
#include <stdlib.h>

const char *t_suite = "crypt";

static int hexval(char c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; }
static size_t unhex(const char *h, uint8_t *out)
{
    size_t n = 0;
    while (h[0] && h[1]) {
        out[n++] = (uint8_t)(hexval(h[0]) << 4 | hexval(h[1]));
        h += 2;
    }
    return n;
}
static bool eq_hex(const uint8_t *b, size_t n, const char *h)
{
    uint8_t want[1024];
    size_t m = unhex(h, want);
    return m == n && memcmp(b, want, n) == 0;
}

TEST(aes_fips197)
{
    /* FIPS-197 appendix C.1 (AES-128) and C.3 (AES-256). */
    uint8_t key[32], pt[16], ct[16], back[16];
    struct aes_key k;
    unhex("00112233445566778899aabbccddeeff", pt);
    unhex("000102030405060708090a0b0c0d0e0f", key);
    CHECK(aes_setkey(&k, key, 16));
    aes_encrypt(&k, pt, ct);
    CHECK(eq_hex(ct, 16, "69c4e0d86a7b0430d8cdb78070b4c55a"));
    aes_decrypt(&k, ct, back);
    CHECK(memcmp(back, pt, 16) == 0);
    unhex("000102030405060708090a0b0c0d0e0f1011121314151617", key);
    CHECK(aes_setkey(&k, key, 24));
    aes_encrypt(&k, pt, ct);
    CHECK(eq_hex(ct, 16, "dda97ca4864cdfe06eaf70a0ec0d7191"));
    aes_decrypt(&k, ct, back);
    CHECK(memcmp(back, pt, 16) == 0);
    unhex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", key);
    CHECK(aes_setkey(&k, key, 32));
    aes_encrypt(&k, pt, ct);
    CHECK(eq_hex(ct, 16, "8ea2b7ca516745bfeafc49904b496089"));
    aes_decrypt(&k, ct, back);
    CHECK(memcmp(back, pt, 16) == 0);
    CHECK(!aes_setkey(&k, key, 20));
}

TEST(xts_ieee1619)
{
    /* IEEE 1619-2007 annex B, vectors 1 and 2 (XTS-AES-128, 32 bytes). */
    uint8_t key[64], pt[64], ct[64], back[64], tw[16];
    struct xts_key x;
    memset(key, 0, 32);
    memset(pt, 0, 32);
    CHECK(xts_setkey(&x, key, 32));
    CHECK(xts_encrypt(&x, 0, pt, ct, 32));
    CHECK(eq_hex(ct, 32, "917cf69ebd68b2ec9b9fe9a3eadda692cd43d2f59598ed858c02c2652fbf922e"));
    memset(key, 0x11, 16);
    memset(key + 16, 0x22, 16);
    memset(pt, 0x44, 32);
    CHECK(xts_setkey(&x, key, 32));
    memset(tw, 0, 16);
    unhex("3333333333", tw);
    CHECK(xts_crypt_tweak(&x, tw, pt, ct, 32, true));
    CHECK(eq_hex(ct, 32, "c454185e6a16936e39334038acef838bfb186fff7480adc4289382ecd6d394f0"));
    CHECK(xts_encrypt(&x, 0x3333333333ull, pt, back, 32));
    CHECK(memcmp(back, ct, 32) == 0);
    CHECK(xts_decrypt(&x, 0x3333333333ull, ct, back, 32));
    CHECK(memcmp(back, pt, 32) == 0);
    /* XTS-AES-256 round trip over a 4 KiB unit; units differ. */
    for (int i = 0; i < 64; i++)
        key[i] = (uint8_t)(i * 7 + 1);
    CHECK(xts_setkey(&x, key, 64));
    static uint8_t a[4096], b[4096], c[4096], d[4096];
    for (int i = 0; i < 4096; i++)
        a[i] = (uint8_t)i;
    CHECK(xts_encrypt(&x, 5, a, b, 4096));
    CHECK(xts_encrypt(&x, 6, a, c, 4096));
    CHECK(memcmp(b, c, 4096) != 0);
    CHECK(memcmp(a, b, 4096) != 0);
    CHECK(xts_decrypt(&x, 5, b, d, 4096));
    CHECK(memcmp(a, d, 4096) == 0);
    CHECK(xts_decrypt(&x, 6, b, d, 4096));
    CHECK(memcmp(a, d, 4096) != 0);
    CHECK(!xts_encrypt(&x, 0, a, b, 15));
    CHECK(!xts_setkey(&x, key, 48));
}

TEST(blake2b_rfc7693)
{
    uint8_t out[64];
    blake2b(out, 64, "abc", 3);
    CHECK(eq_hex(out, 64,
                 "ba80a53f981c4d0d6a2797b69f12f6e94c212f14685ac4b74b12bb6fdbffa2d1"
                 "7d87c5392aab792dc252d5de4533cc9518d38aa8dbf1925ab92386edd4009923"));
    blake2b(out, 64, "", 0);
    CHECK(eq_hex(out, 64,
                 "786a02f742015903c6c6fd852552d272912f4740e15847618a86e217f71f5419"
                 "d25e1031afee585313896444934eb04b903a685b1448b755d56f701afe9be2ce"));
    /* Incremental updates across the 128-byte block boundary agree. */
    static uint8_t msg[300];
    for (int i = 0; i < 300; i++)
        msg[i] = (uint8_t)i;
    uint8_t one[32], inc[32];
    blake2b(one, 32, msg, 300);
    struct blake2b s;
    blake2b_init(&s, 32, NULL, 0);
    blake2b_update(&s, msg, 1);
    blake2b_update(&s, msg + 1, 127);
    blake2b_update(&s, msg + 128, 128);
    blake2b_update(&s, msg + 256, 44);
    blake2b_final(&s, inc);
    CHECK(memcmp(one, inc, 32) == 0);
}

static uint8_t *arena;
static uint64_t *host_block(void *ctx, uint32_t i)
{
    (void)ctx;
    return (uint64_t *)(arena + (size_t)i * 1024);
}

TEST(argon2id_rfc9106)
{
    /* RFC 9106 section 5.3. */
    uint8_t pwd[32], salt[16], secret[8], ad[12], tag[32];
    memset(pwd, 1, 32);
    memset(salt, 2, 16);
    memset(secret, 3, 8);
    memset(ad, 4, 12);
    struct argon2_params p = { 3, 32, 4, secret, 8, ad, 12 };
    arena = calloc(argon2_blocks(&p), 1024);
    struct argon2_mem m = { NULL, host_block };
    CHECK_EQ(argon2id(&p, pwd, 32, salt, 16, &m, tag, 32), ARGON2_OK);
    CHECK(eq_hex(tag, 32, "0d640df58d78766c08c037a34a8b53c9d01ef0452d75b65eb52520e96b01e659"));
    free(arena);
    /* Parameters Aurora uses for disks (single lane), a longer tag, and
     * the rejection of bad parameters. */
    struct argon2_params q = { 1, 64, 1, NULL, 0, NULL, 0 };
    arena = calloc(argon2_blocks(&q), 1024);
    uint8_t t1[96], t2[96];
    CHECK_EQ(argon2id(&q, (const uint8_t *)"pass", 4, salt, 16, &m, t1, 96), ARGON2_OK);
    CHECK_EQ(argon2id(&q, (const uint8_t *)"pass", 4, salt, 16, &m, t2, 96), ARGON2_OK);
    CHECK(memcmp(t1, t2, 96) == 0);
    CHECK_EQ(argon2id(&q, (const uint8_t *)"pasS", 4, salt, 16, &m, t2, 96), ARGON2_OK);
    CHECK(memcmp(t1, t2, 96) != 0);
    q.t_cost = 0;
    CHECK_EQ(argon2id(&q, (const uint8_t *)"pass", 4, salt, 16, &m, t2, 32), ARGON2_E_PARAM);
    q.t_cost = 1;
    CHECK_EQ(argon2id(&q, (const uint8_t *)"pass", 4, salt, 4, &m, t2, 32), ARGON2_E_PARAM);
    free(arena);
}

/* ---- encrypted block device -------------------------------------------------------- */

#define NBLK 96
static uint8_t disk[NBLK * 4096];
static int d_read(void *c, uint64_t b, void *buf)
{
    (void)c;
    if (b >= NBLK)
        return PFS_E_IO;
    memcpy(buf, disk + b * 4096, 4096);
    return 0;
}
static int d_write(void *c, uint64_t b, const void *buf)
{
    (void)c;
    if (b >= NBLK)
        return PFS_E_IO;
    memcpy(disk + b * 4096, buf, 4096);
    return 0;
}
static int d_flush(void *c) { (void)c; return 0; }
static struct pfs_blockdev raw = { NULL, NBLK, d_read, d_write, d_flush };

static uint8_t *karena;
static uint64_t *kblock(void *ctx, uint32_t i)
{
    (void)ctx;
    return (uint64_t *)(karena + (size_t)i * 1024);
}

static bool contains(const uint8_t *hay, size_t n, const char *needle)
{
    size_t k = strlen(needle);
    for (size_t i = 0; i + k <= n; i++)
        if (!memcmp(hay + i, needle, k))
            return true;
    return false;
}

static int count_files;
static int emit(void *ctx, const struct pfs_entry *e, const uint8_t *data)
{
    (void)ctx;
    if (e->type == 1 && e->size == 25 && !memcmp(data, "secret plaintext marker!!", 25))
        count_files++;
    return 0;
}

TEST(crypt_volume)
{
    memset(disk, 0, sizeof disk);
    struct crypt_params cp = { 1, 64, 1 };
    karena = calloc(64, 1024);
    struct argon2_mem m = { NULL, kblock };
    uint8_t salt[CRYPT_SALT], mk[CRYPT_MK];
    for (int i = 0; i < CRYPT_SALT; i++)
        salt[i] = (uint8_t)(0xA0 + i);
    for (int i = 0; i < CRYPT_MK; i++)
        mk[i] = (uint8_t)(i * 13 + 5);
    CHECK_EQ(crypt_probe(&raw), CRYPT_NONE);
    CHECK_EQ(crypt_format(&raw, "correct horse", 13, &cp, salt, mk, &m), CRYPT_OK);
    CHECK_EQ(crypt_probe(&raw), CRYPT_PRESENT);
    struct crypt_volume v;
    CHECK_EQ(crypt_open(&v, &raw, "wrong horse", 11, &m), CRYPT_E_PASS);
    CHECK_EQ(crypt_open(&v, &raw, "", 0, &m), CRYPT_E_PASS);
    CHECK_EQ(crypt_open(&v, &raw, "correct horse", 13, &m), CRYPT_OK);
    CHECK_EQ(v.dev.nblocks, NBLK - CRYPT_DATA_START);
    /* PFS on top: a file with a marker never appears in the raw blocks. */
    struct pfs fs;
    bool formatted = false;
    CHECK_EQ(pfs_mount(&fs, &v.dev, NULL, NULL, &formatted), PFS_OK);
    CHECK(formatted);
    struct pfs_entry e;
    memset(&e, 0, sizeof e);
    strcpy(e.path, "marker.txt");
    e.type = 1;
    e.size = 25;
    e.data = (const uint8_t *)"secret plaintext marker!!";
    e.dirty = true;
    e.mode = 0644;
    CHECK_EQ(pfs_commit(&fs, &e, 1), PFS_OK);
    pfs_unmount(&fs);
    CHECK(!contains(disk, sizeof disk, "secret plaintext"));
    CHECK(!contains(disk, sizeof disk, "AURPFS"));
    CHECK(!contains(disk, sizeof disk, "marker.txt"));
    crypt_close(&v);
    /* Reopen and read the file back. */
    CHECK_EQ(crypt_open(&v, &raw, "correct horse", 13, &m), CRYPT_OK);
    count_files = 0;
    CHECK_EQ(pfs_mount(&fs, &v.dev, emit, NULL, &formatted), PFS_OK);
    CHECK(!formatted);
    CHECK_EQ(count_files, 1);
    pfs_unmount(&fs);
    crypt_close(&v);
    /* One damaged copy: the other opens. Both damaged: refused, never
     * treated as blank. */
    disk[100] ^= 1;
    CHECK_EQ(crypt_probe(&raw), CRYPT_PRESENT);
    CHECK_EQ(crypt_open(&v, &raw, "correct horse", 13, &m), CRYPT_OK);
    crypt_close(&v);
    disk[4096 + 100] ^= 1;
    CHECK_EQ(crypt_probe(&raw), CRYPT_PRESENT);
    CHECK_EQ(crypt_open(&v, &raw, "correct horse", 13, &m), CRYPT_E_CORRUPT);
    disk[100] ^= 1;
    disk[4096 + 100] ^= 1;
    /* Absurd KDF parameters in a (CRC-valid) header are refused. */
    CHECK_EQ(crypt_check_params(&(struct crypt_params){ 0, 64, 1 }), false);
    CHECK_EQ(crypt_check_params(&(struct crypt_params){ 1, 1u << 30, 1 }), false);
    CHECK_EQ(crypt_check_params(&cp), true);
    free(karena);
}

void run_tests(void)
{
    RUN(aes_fips197);
    RUN(xts_ieee1619);
    RUN(blake2b_rfc7693);
    RUN(argon2id_rfc9106);
    RUN(crypt_volume);
}
