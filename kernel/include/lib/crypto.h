#ifndef AURORA_CRYPTO_H
#define AURORA_CRYPTO_H
#include "types.h"

/* 0.9f primitives for the kernel CSPRNG (portable, host-tested against the
 * RFC test vectors in tests/host/test_random.c). */

/* ChaCha20 block function (RFC 8439 section 2.3): 64 bytes of key stream
 * for a 256-bit key, 32-bit block counter and 96-bit nonce. */
void chacha20_block(const uint32_t key[8], uint32_t counter, const uint32_t nonce[3], uint8_t out[64]);

/* BLAKE2s-256 (RFC 7693), unkeyed. */
struct blake2s {
    uint32_t h[8], t[2];
    uint8_t buf[64];
    size_t n;
};
void blake2s_init(struct blake2s *s);
void blake2s_update(struct blake2s *s, const void *data, size_t len);
void blake2s_final(struct blake2s *s, uint8_t out[32]);

#endif
