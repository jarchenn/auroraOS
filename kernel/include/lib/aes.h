#ifndef AURORA_AES_H
#define AURORA_AES_H
#include "types.h"

/* 1.7: AES (FIPS-197) and XTS-AES (IEEE 1619 / NIST SP 800-38E) for the
 * optional /home encryption (fs/crypt.c, D-1.7-6). Portable, table-free
 * S-box lookups by byte index; host-tested against FIPS-197 and IEEE 1619
 * vectors (tests/host/test_crypt.c). Not constant-time against cache
 * timing: the threat model is an offline disk (docs/decisions.md). */

struct aes_key {
    uint32_t rk[60]; /* expanded encryption key */
    uint32_t dk[60]; /* expanded decryption key (equivalent inverse cipher) */
    int rounds;      /* 10, 12 or 14 */
};

/* key_len: 16, 24 or 32 bytes. Returns false for any other length. */
bool aes_setkey(struct aes_key *k, const uint8_t *key, size_t key_len);
void aes_encrypt(const struct aes_key *k, const uint8_t in[16], uint8_t out[16]);
void aes_decrypt(const struct aes_key *k, const uint8_t in[16], uint8_t out[16]);

/* XTS: key = Key1 || Key2 (32 bytes for XTS-AES-128, 64 for XTS-AES-256).
 * A data unit is `len` bytes (a multiple of 16, at least 16; Aurora uses
 * 4096-byte blocks, so ciphertext stealing is not needed and not
 * implemented). `unit` is the data-unit sequence number (little-endian
 * 128-bit tweak with the high 64 bits zero). */
struct xts_key {
    struct aes_key k1, k2;
};
bool xts_setkey(struct xts_key *x, const uint8_t *key, size_t key_len);
bool xts_encrypt(const struct xts_key *x, uint64_t unit, const uint8_t *in, uint8_t *out, size_t len);
bool xts_decrypt(const struct xts_key *x, uint64_t unit, const uint8_t *in, uint8_t *out, size_t len);
/* Same, with the full 16-byte tweak value (for the IEEE vectors whose
 * sequence numbers exceed 64 bits). */
bool xts_crypt_tweak(const struct xts_key *x, const uint8_t tweak[16], const uint8_t *in, uint8_t *out, size_t len,
                     bool encrypt);

/* Overwrites key material (not optimised away). */
void secure_zero(void *p, size_t n);

#endif
