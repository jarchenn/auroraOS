#ifndef AURORA_RANDOM_H
#define AURORA_RANDOM_H
#include "types.h"

/* 0.9f kernel CSPRNG (core/random.c, docs/decisions.md D-0.9-8).
 *
 * Entropy goes into a BLAKE2s pool with a conservative estimate of its
 * entropy; once the estimate reaches 256 bits the pool is hashed into a
 * ChaCha20 key ("seeded"). Output uses fast key erasure: every request
 * first replaces the key with fresh key stream, so earlier output cannot
 * be recomputed from a later state.
 *
 * Sources: RDSEED (credited fully), RDRAND (credited only without
 * RDSEED), CPU timing jitter at boot (1 bit per 64 samples), interrupt
 * timing (1 bit per 64 interrupts, folded from a per-CPU fast pool) and
 * virtio-rng (credited fully). */

void random_init(void);                  /* after the timer and CPU detection */
void random_add_interrupt(uint64_t v);   /* IRQ context, lock-free fast path */
void random_add_device(const void *data, size_t len, unsigned credit_bits, unsigned source_bit);
void random_bytes(void *out, size_t len); /* never blocks (like /dev/urandom) */
uint64_t random_u64(void);
uint64_t random_below(uint64_t n);       /* uniform in [0, n), n > 0 */
bool random_seeded(void);
/* 0 once seeded; AE_AGAIN (nonblock) or AE_INTR (signal) otherwise. */
int random_wait_seeded(bool nonblock);

struct aurora_harden_status;
void random_status(struct aurora_harden_status *s);
/* Test builds: forget the seed and stop trusting CPU/virtio sources, so
 * the next seed must come from interrupt timing. */
void random_test_unseed(void);

#define RANDOM_SRC_RDSEED 1u
#define RANDOM_SRC_RDRAND 2u
#define RANDOM_SRC_JITTER 4u
#define RANDOM_SRC_IRQ 8u
#define RANDOM_SRC_VIRTIO 16u

#endif
