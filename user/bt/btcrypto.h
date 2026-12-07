/* Pairing cryptography (2.1c): AES-128 and P-256 from BearSSL (the 0.9g
 * crypto library), AES-CMAC (RFC 4493) on top, and the Security Manager
 * functions of the Core spec Vol 3 Part H 2.2.
 *
 * Byte order: every function here takes and returns MSB-first values, as
 * the specification writes them; SMP PDUs carry the same fields
 * little-endian, and smp.c reverses at the PDU boundary. P-256 coordinates
 * are 32-byte big-endian. */
#ifndef AURORA_BTCRYPTO_H
#define AURORA_BTCRYPTO_H
#include "bt.h"

void bt_aes128(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
void bt_aes_cmac(const uint8_t key[16], const uint8_t *msg, size_t len, uint8_t out[16]);

/* P-256. priv: 32-byte scalar in [1, n-1]; pub: x||y (64 bytes).
 * bt_p256_keygen draws the scalar from rnd (32 bytes per attempt). */
typedef void (*bt_rand_fn)(void *ctx, uint8_t *buf, size_t n);
bool bt_p256_keygen(bt_rand_fn rnd, void *ctx, uint8_t priv[32], uint8_t pub[64]);
bool bt_p256_pub(const uint8_t priv[32], uint8_t pub[64]);
/* Returns false if peer is not a point on the curve. */
bool bt_p256_ecdh(const uint8_t priv[32], const uint8_t peer[64], uint8_t dhkey[32]);
bool bt_p256_valid(const uint8_t pub[64]);

/* The Security Manager's debug public key (Vol 3 Part H 2.3.5.6.1); a peer
 * presenting it in normal operation is refused. */
extern const uint8_t bt_smp_debug_pub[64];

/* LE legacy pairing. preq/pres: the 7-octet PDUs as MSB-first values (that
 * is, reversed PDU bytes); ia/ra: addresses MSB-first; iat/rat: 0/1. */
void bt_c1(const uint8_t k[16], const uint8_t r[16], const uint8_t preq[7], const uint8_t pres[7], uint8_t iat,
           const uint8_t ia[6], uint8_t rat, const uint8_t ra[6], uint8_t out[16]);
void bt_s1(const uint8_t k[16], const uint8_t r1[16], const uint8_t r2[16], uint8_t out[16]);
/* Random address hash (resolvable private addresses). */
void bt_ah(const uint8_t irk[16], const uint8_t r[3], uint8_t out[3]);
/* LE Secure Connections. a1/a2: 7 octets (type || address MSB-first). */
void bt_f4(const uint8_t u[32], const uint8_t v[32], const uint8_t x[16], uint8_t z, uint8_t out[16]);
void bt_f5(const uint8_t w[32], const uint8_t n1[16], const uint8_t n2[16], const uint8_t a1[7], const uint8_t a2[7],
           uint8_t mackey[16], uint8_t ltk[16]);
void bt_f6(const uint8_t w[16], const uint8_t n1[16], const uint8_t n2[16], const uint8_t r[16], const uint8_t iocap[3],
           const uint8_t a1[7], const uint8_t a2[7], uint8_t out[16]);
uint32_t bt_g2(const uint8_t u[32], const uint8_t v[32], const uint8_t x[16], const uint8_t y[16]);

/* Resolves a resolvable private address (HCI byte order) against an IRK
 * in PDU byte order (little-endian, as an Identity Information PDU and the
 * bond store carry it). */
bool bt_rpa_matches(const bt_addr_t *rpa, const uint8_t irk[16]);

/* Constant-time comparison. */
bool bt_ct_eq(const uint8_t *a, const uint8_t *b, size_t n);

#endif
