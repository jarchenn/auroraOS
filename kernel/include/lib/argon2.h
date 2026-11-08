#ifndef AURORA_ARGON2_H
#define AURORA_ARGON2_H
#include "types.h"

/* 1.7: BLAKE2b (RFC 7693) and Argon2id version 0x13 (RFC 9106), for the
 * passphrase of an encrypted /home (fs/crypt.c) and, later, 1.3's
 * password hashes. Portable; host-tested against the RFC vectors
 * (tests/host/test_crypt.c). */

struct blake2b {
    uint64_t h[8], t[2];
    uint8_t buf[128];
    size_t n, outlen;
};
/* outlen 1..64; key may be NULL (keylen 0) or up to 64 bytes. */
bool blake2b_init(struct blake2b *s, size_t outlen, const void *key, size_t keylen);
void blake2b_update(struct blake2b *s, const void *data, size_t len);
void blake2b_final(struct blake2b *s, uint8_t *out);
void blake2b(uint8_t *out, size_t outlen, const void *data, size_t len);

/* Argon2 memory: m_kib 1 KiB blocks, reachable through block(). The host
 * tests use one allocation; the kernel uses whole pages (fs/crypt_boot). */
struct argon2_mem {
    void *ctx;
    uint64_t *(*block)(void *ctx, uint32_t index); /* 128 words = 1 KiB */
};

struct argon2_params {
    uint32_t t_cost;      /* passes, >= 1 */
    uint32_t m_kib;       /* memory in KiB, >= 8 * lanes */
    uint32_t lanes;       /* parallelism, 1..16 (lanes are computed in turn) */
    const uint8_t *secret; size_t secret_len;
    const uint8_t *ad; size_t ad_len;
};

enum { ARGON2_OK = 0, ARGON2_E_PARAM = -1 };

/* Derives tag_len bytes (4..1024) from pwd and salt (>= 8 bytes). The
 * memory must hold at least argon2_blocks(p) blocks. */
uint32_t argon2_blocks(const struct argon2_params *p);
int argon2id(const struct argon2_params *p, const uint8_t *pwd, size_t pwd_len, const uint8_t *salt, size_t salt_len,
             const struct argon2_mem *mem, uint8_t *tag, size_t tag_len);

#endif
