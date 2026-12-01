#ifndef AURORA_UPDATE_ED25519_H
#define AURORA_UPDATE_ED25519_H
#include <stddef.h>
#include <stdint.h>

/* 2.3: SHA-512 and Ed25519 signature verification (RFC 8032), the
 * algorithms of the 1.0d release key (`ssh-keygen -t ed25519`). Portable C,
 * no allocation; used by the updater, the host tests and the fuzz target.
 * Verification only: Aurora never holds a signing key. Not constant time
 * (it only handles public data). */

struct sha512 {
    uint64_t h[8];
    uint64_t len;
    uint8_t buf[128];
    size_t n;
};
void sha512_init(struct sha512 *s);
void sha512_update(struct sha512 *s, const void *data, size_t len);
void sha512_final(struct sha512 *s, uint8_t out[64]);
void sha512(const void *data, size_t len, uint8_t out[64]);

/* 1 if sig (R || S) is a valid signature of msg under the public key pk.
 * Rejects S >= L (RFC 8032 5.1.7) and keys that do not decode. */
int ed25519_verify(const uint8_t sig[64], const uint8_t *msg, size_t len, const uint8_t pk[32]);

#endif
