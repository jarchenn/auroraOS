/* 1.5: IP fragment reassembly (kernel/net/frag.c): every order of a
 * datagram's fragments, duplicates, overlaps (different and equal bytes),
 * oversized and misaligned fragments, conflicting ends, poisoning,
 * timeouts, eviction and a random stress run against a model. */
#include "harness.h"
#include "net/frag.h"
#include "net/proto.h"
#include "lib.h"
#include <stdlib.h>

const char *t_suite = "frag";

static struct reasm_table T;
static uint8_t data[65536];

static struct reasm_key key(uint32_t id, bool v6)
{
    struct reasm_key k;
    memset(&k, 0, sizeof k);
    k.v6 = v6;
    k.proto = v6 ? 0 : 17;
    k.src = netaddr_from_v4(IPV4(10, 9, 9, 9));
    k.dst = netaddr_from_v4(IPV4(10, 0, 2, 15));
    k.id = id;
    return k;
}

static int feed(uint32_t id, uint32_t off, uint32_t len, bool more, uint64_t now, const uint8_t **out, size_t *olen)
{
    struct reasm_key k = key(id, false);
    uint8_t proto;
    return reasm_input(&T, &k, off, more, 17, data + off, len, 65515, now, out, olen, &proto);
}

TEST(orders)
{
    for (size_t i = 0; i < sizeof data; i++)
        data[i] = (uint8_t)(i * 31 + (i >> 8));
    /* 4 fragments of 1480 + a final 100: all 120 orders */
    uint32_t offs[5] = { 0, 1480, 2960, 4440, 5920 }, lens[5] = { 1480, 1480, 1480, 1480, 100 };
    int perm[5] = { 0, 1, 2, 3, 4 };
    int done = 0, runs = 0;
    for (;;) {
        reasm_init(&T);
        const uint8_t *out = NULL;
        size_t olen = 0;
        int last = 0;
        for (int i = 0; i < 5; i++) {
            int f = perm[i];
            last = feed(77, offs[f], lens[f], f != 4, 1000, &out, &olen);
            if (i < 4)
                CHECK_EQ(last, REASM_PENDING);
        }
        CHECK_EQ(last, REASM_DONE);
        CHECK_EQ(olen, 6020);
        CHECK(out && !memcmp(out, data, 6020));
        CHECK_EQ(reasm_pending(&T), 0);
        done += last == REASM_DONE;
        runs++;
        /* next permutation */
        int i = 3;
        while (i >= 0 && perm[i] > perm[i + 1])
            i--;
        if (i < 0)
            break;
        int j = 4;
        while (perm[j] < perm[i])
            j--;
        int t = perm[i]; perm[i] = perm[j]; perm[j] = t;
        for (int a = i + 1, b = 4; a < b; a++, b--) {
            t = perm[a]; perm[a] = perm[b]; perm[b] = t;
        }
    }
    CHECK_EQ(runs, 120);
    CHECK_EQ(done, 120);
}

TEST(duplicates_and_overlaps)
{
    const uint8_t *out;
    size_t olen;
    reasm_init(&T);
    CHECK_EQ(feed(1, 0, 1480, true, 0, &out, &olen), REASM_PENDING);
    CHECK_EQ(feed(1, 0, 1480, true, 0, &out, &olen), REASM_E_DUPLICATE); /* exact retransmission */
    CHECK_EQ(feed(1, 1480, 520, false, 0, &out, &olen), REASM_DONE);
    CHECK_EQ(T.stats.duplicates, 1);
    /* overlap with different bytes: the datagram is dropped, and stays dropped */
    reasm_init(&T);
    CHECK_EQ(feed(2, 0, 1480, true, 0, &out, &olen), REASM_PENDING);
    uint8_t evil[1488];
    memcpy(evil, data + 1472, sizeof evil);
    evil[0] ^= 0xFF;
    struct reasm_key k = key(2, false);
    uint8_t pr;
    CHECK_EQ(reasm_input(&T, &k, 1472, true, 17, evil, sizeof evil, 65515, 0, &out, &olen, &pr), REASM_E_OVERLAP);
    CHECK_EQ(feed(2, 1480, 1480, true, 0, &out, &olen), REASM_E_POISONED);
    CHECK_EQ(feed(2, 2960, 40, false, 0, &out, &olen), REASM_E_POISONED);
    CHECK_EQ(T.stats.overlaps, 1);
    CHECK_EQ(T.stats.poisoned_drops, 2);
    /* overlap with identical bytes but other boundaries: also dropped (RFC 5722) */
    reasm_init(&T);
    CHECK_EQ(feed(3, 0, 1480, true, 0, &out, &olen), REASM_PENDING);
    CHECK_EQ(feed(3, 1400, 1480, true, 0, &out, &olen), REASM_E_OVERLAP);
    /* a fragment that is entirely covered (subset), same bytes: a duplicate */
    reasm_init(&T);
    CHECK_EQ(feed(4, 0, 2960, true, 0, &out, &olen), REASM_PENDING);
    CHECK_EQ(feed(4, 1480, 1480, true, 0, &out, &olen), REASM_E_DUPLICATE);
    CHECK_EQ(feed(4, 2960, 8, false, 0, &out, &olen), REASM_DONE);
    /* a subset with different bytes: overlap */
    reasm_init(&T);
    CHECK_EQ(feed(5, 0, 2960, true, 0, &out, &olen), REASM_PENDING);
    k = key(5, false);
    CHECK_EQ(reasm_input(&T, &k, 8, true, 17, evil, 8, 65515, 0, &out, &olen, &pr), REASM_E_OVERLAP);
    /* the final fragment overlapping the previous one by less than 8 bytes */
    reasm_init(&T);
    CHECK_EQ(feed(6, 0, 1480, true, 0, &out, &olen), REASM_PENDING);
    k = key(6, false);
    CHECK_EQ(reasm_input(&T, &k, 1472, false, 17, evil, 9, 65515, 0, &out, &olen, &pr), REASM_E_OVERLAP);
}

TEST(malicious)
{
    const uint8_t *out;
    size_t olen;
    reasm_init(&T);
    /* ping of death: data past 65515 bytes */
    CHECK_EQ(feed(10, 0, 1480, true, 0, &out, &olen), REASM_PENDING);
    struct reasm_key k = key(10, false);
    uint8_t pr, x[16] = { 0 };
    CHECK_EQ(reasm_input(&T, &k, 65528, false, 17, x, 16, 65515, 0, &out, &olen, &pr), REASM_E_TOOBIG);
    CHECK_EQ(T.stats.too_big, 1);
    CHECK_EQ(feed(10, 1480, 1480, false, 0, &out, &olen), REASM_E_POISONED);
    /* a first fragment alone that is too big creates no state */
    k = key(11, false);
    CHECK_EQ(reasm_input(&T, &k, 65000, true, 17, data, 1000, 65515, 0, &out, &olen, &pr), REASM_E_TOOBIG);
    CHECK_EQ(reasm_pending(&T), 0);
    /* misaligned non-final fragments are dropped alone; the datagram can still complete */
    CHECK_EQ(feed(12, 0, 1477, true, 0, &out, &olen), REASM_E_ALIGN);
    CHECK_EQ(feed(12, 4, 8, true, 0, &out, &olen), REASM_E_ALIGN); /* misaligned offset */
    CHECK_EQ(feed(12, 1480, 100, false, 0, &out, &olen), REASM_PENDING);
    CHECK_EQ(feed(12, 0, 1480, true, 0, &out, &olen), REASM_DONE);
    CHECK_EQ(olen, 1580);
    CHECK_EQ(T.stats.bad_align, 2);
    /* zero-length non-final fragment */
    CHECK_EQ(feed(13, 0, 0, true, 0, &out, &olen), REASM_E_ALIGN);
    /* two different ends */
    CHECK_EQ(feed(14, 2960, 100, false, 0, &out, &olen), REASM_PENDING);
    CHECK_EQ(feed(14, 1480, 1480, false, 0, &out, &olen), REASM_E_INCONSISTENT);
    CHECK_EQ(feed(14, 0, 1480, true, 0, &out, &olen), REASM_E_POISONED);
    /* data beyond a known end */
    CHECK_EQ(feed(15, 0, 1480, false, 0, &out, &olen), REASM_DONE); /* complete single (offset 0, M=0 never comes here in the stack) */
    CHECK_EQ(feed(16, 1480, 100, false, 0, &out, &olen), REASM_PENDING);
    CHECK_EQ(feed(16, 1480, 1480, true, 0, &out, &olen), REASM_E_INCONSISTENT);
    /* a final fragment ending before data already received */
    CHECK_EQ(feed(17, 2960, 1480, true, 0, &out, &olen), REASM_PENDING);
    CHECK_EQ(feed(17, 0, 1480, false, 0, &out, &olen), REASM_E_INCONSISTENT);
    /* the same IDs from another source or protocol are other datagrams */
    reasm_init(&T);
    CHECK_EQ(feed(20, 0, 1480, true, 0, &out, &olen), REASM_PENDING);
    k = key(20, false);
    k.proto = 6;
    CHECK_EQ(reasm_input(&T, &k, 1480, false, 6, data + 1480, 8, 65515, 0, &out, &olen, &pr), REASM_PENDING);
    k = key(20, true);
    CHECK_EQ(reasm_input(&T, &k, 1480, false, 6, data + 1480, 8, 65515, 0, &out, &olen, &pr), REASM_PENDING);
    CHECK_EQ(reasm_pending(&T), 3);
}

TEST(timeouts_and_eviction)
{
    const uint8_t *out;
    size_t olen;
    reasm_init(&T);
    CHECK_EQ(feed(30, 0, 1480, true, 1000, &out, &olen), REASM_PENDING);
    CHECK_EQ(reasm_expire(&T, 1000 + REASM_TIMEOUT_V4_MS - 1), 0);
    CHECK_EQ(reasm_expire(&T, 1000 + REASM_TIMEOUT_V4_MS), 1);
    CHECK_EQ(T.stats.timeouts, 1);
    /* the rest of an expired datagram starts a new one and never completes it */
    CHECK_EQ(feed(30, 1480, 20, false, 40000, &out, &olen), REASM_PENDING);
    /* a fragment arriving after expiry without a sweep */
    reasm_init(&T);
    CHECK_EQ(feed(31, 0, 1480, true, 0, &out, &olen), REASM_PENDING);
    CHECK_EQ(feed(31, 1480, 20, false, REASM_TIMEOUT_V4_MS + 5, &out, &olen), REASM_PENDING);
    CHECK_EQ(T.stats.timeouts, 1);
    /* IPv6 waits longer */
    reasm_init(&T);
    struct reasm_key k = key(32, true);
    uint8_t pr;
    CHECK_EQ(reasm_input(&T, &k, 0, true, 17, data, 1448, 65527, 0, &out, &olen, &pr), REASM_PENDING);
    CHECK_EQ(reasm_expire(&T, REASM_TIMEOUT_V4_MS), 0);
    CHECK_EQ(reasm_expire(&T, REASM_TIMEOUT_V6_MS), 1);
    /* eviction: one more datagram than slots pushes out the oldest */
    reasm_init(&T);
    for (uint32_t i = 0; i < REASM_SLOTS + 1; i++)
        CHECK_EQ(feed(100 + i, 0, 1480, true, i, &out, &olen), REASM_PENDING);
    CHECK_EQ(T.stats.evicted, 1);
    CHECK_EQ(reasm_pending(&T), REASM_SLOTS);
    CHECK_EQ(feed(100, 1480, 8, false, 50, &out, &olen), REASM_PENDING); /* the evicted one starts over */
    CHECK_EQ(feed(101 + REASM_SLOTS - 1, 1480, 8, false, 50, &out, &olen), REASM_DONE);
    /* IPv6: the protocol comes from the offset-0 fragment */
    reasm_init(&T);
    k = key(40, true);
    CHECK_EQ(reasm_input(&T, &k, 8, false, 99, data + 8, 8, 65527, 0, &out, &olen, &pr), REASM_PENDING);
    CHECK_EQ(reasm_input(&T, &k, 0, true, 6, data, 8, 65527, 0, &out, &olen, &pr), REASM_DONE);
    CHECK_EQ(pr, 6);
    CHECK_EQ(olen, 16);
}

/* Random fragment streams compared with a model of the policy. */
TEST(random_stress)
{
    srand(1505);
    int delivered = 0, refused = 0;
    for (int round = 0; round < 3000; round++) {
        reasm_init(&T);
        uint32_t total = 8 + (uint32_t)(rand() % 6000);
        /* cut into pieces on 8-byte boundaries */
        uint32_t cuts[16], n = 0, off = 0;
        while (off < total && n < 15) {
            uint32_t len = 8 * (1 + (uint32_t)(rand() % 200));
            if (off + len >= total || n == 14)
                len = total - off;
            cuts[n++] = off;
            off += len;
        }
        cuts[n] = total;
        bool evil = rand() % 4 == 0, dup = rand() % 3 == 0;
        /* shuffle the order */
        int order[16];
        for (uint32_t i = 0; i < n; i++)
            order[i] = (int)i;
        for (uint32_t i = n; i > 1; i--) {
            int j = rand() % (int)i, t = order[i - 1];
            order[i - 1] = order[j];
            order[j] = t;
        }
        const uint8_t *out = NULL;
        size_t olen = 0;
        int last = REASM_PENDING;
        bool poisoned = false;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t f = (uint32_t)order[i];
            uint32_t a = cuts[f], b = cuts[f + 1];
            last = feed(7, a, b - a, f + 1 < n, 0, &out, &olen);
            if (dup && i == 0 && n > 1) {
                int d = feed(7, a, b - a, f + 1 < n, 0, &out, &olen);
                CHECK_EQ(d, REASM_E_DUPLICATE);
            }
            if (evil && i == n / 2 && n > 2 && b - a >= 16) {
                /* other bytes over the fragment just received */
                uint8_t junk[16];
                memset(junk, 0x5A, sizeof junk);
                struct reasm_key k = key(7, false);
                uint8_t pr;
                int r = reasm_input(&T, &k, a, true, 17, junk, 16, 65515, 0, &out, &olen, &pr);
                CHECK_EQ(r, REASM_E_OVERLAP);
                poisoned = true;
            }
        }
        if (poisoned) {
            CHECK(last != REASM_DONE);
            refused++;
        } else {
            CHECK_EQ(last, REASM_DONE);
            if (last == REASM_DONE) {
                CHECK_EQ(olen, total);
                CHECK(!memcmp(out, data, total));
                delivered++;
            }
        }
    }
    CHECK(delivered > 1000);
    CHECK(refused > 100);
}

void run_tests(void)
{
    RUN(orders);
    RUN(duplicates_and_overlaps);
    RUN(malicious);
    RUN(timeouts_and_eviction);
    RUN(random_stress);
}
