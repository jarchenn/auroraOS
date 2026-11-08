/* 1.5: the network stack's single source of randomness (D-1.5-4).
 *
 * Every random value the stack uses goes through net_random_bytes(): TCP
 * initial sequence numbers (RFC 6528 asks for unpredictable ones), the
 * ephemeral ports (RFC 6056 algorithm 1: random), DNS query IDs and source
 * ports, and IPv6 temporary interface identifiers (RFC 8981).
 *
 * STOPGAP: until the 0.9 kernel CSPRNG (core/random.c, ChaCha20 seeded
 * from RDSEED/RDRAND/jitter/interrupts) is merged, this draws from
 * file_random64(), the 0.6 xorshift64* generator mixed with the TSC. It is
 * not cryptographically strong. On the merge, replace the body of
 * net_random_bytes() with random_bytes(buf, len) and nothing else changes. */
#include "net/net.h"
#include "core/file.h"
#include "lib.h"

void net_random_bytes(void *buf, size_t len)
{
    uint8_t *p = buf;
    while (len) {
        uint64_t x = file_random64();
        size_t n = len < 8 ? len : 8;
        memcpy(p, &x, n);
        p += n;
        len -= n;
    }
}

uint32_t net_random32(void)
{
    uint32_t v;
    net_random_bytes(&v, sizeof v);
    return v;
}
