/* 1.5: the network stack's single source of randomness (D-1.5-4).
 *
 * Every random value the stack uses goes through net_random_bytes(): TCP
 * initial sequence numbers (RFC 6528 asks for unpredictable ones), the
 * ephemeral ports (RFC 6056 algorithm 1: random), DNS query IDs and source
 * ports, and IPv6 temporary interface identifiers (RFC 8981).
 *
 * Since the 1.5 merge onto 0.9 this is the kernel CSPRNG (core/random.c,
 * ChaCha20 seeded from RDSEED/RDRAND, jitter, interrupts and virtio-rng);
 * the 0.6 xorshift stopgap is gone. */
#include "net/net.h"
#include "core/random.h"
#include "lib.h"

void net_random_bytes(void *buf, size_t len)
{
    random_bytes(buf, len);
}

uint32_t net_random32(void)
{
    uint32_t v;
    net_random_bytes(&v, sizeof v);
    return v;
}
