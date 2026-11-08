#ifndef AURORA_NET_FRAG_H
#define AURORA_NET_FRAG_H
#include "types.h"
#include "net/proto6.h"

/* 1.5: IP fragment reassembly for IPv4 (RFC 791) and IPv6 (RFC 8200),
 * portable (host-tested and fuzzed). Policy (D-1.5-6):
 *
 *  - A datagram is identified by (family, source, destination, ID) plus
 *    the protocol for IPv4.
 *  - Any overlap with data already received discards the whole datagram
 *    and every later fragment of it until the timer runs out (RFC 5722
 *    for IPv6, applied to IPv4 too). An exact duplicate of received bytes
 *    (a retransmitted fragment) is ignored instead.
 *  - Non-final fragments must be a non-zero multiple of 8 bytes; two final
 *    fragments with different ends, data past the final end, and a
 *    datagram longer than `max_len` poison the datagram.
 *  - At most REASM_SLOTS datagrams are pending; a new one evicts the
 *    oldest. A pending datagram expires after 30 s (IPv4) or 60 s (IPv6).
 */

#define REASM_SLOTS 8
#define REASM_BUF 65536
#define REASM_TIMEOUT_V4_MS 30000
#define REASM_TIMEOUT_V6_MS 60000

struct reasm_key {
    uint8_t v6;
    uint8_t proto; /* IPv4: the protocol field (part of the key); IPv6: 0 */
    struct netaddr src, dst;
    uint32_t id;
};

struct reasm_stats {
    uint64_t fragments, reassembled, overlaps, duplicates, poisoned_drops, too_big, bad_align, inconsistent,
        timeouts, evicted;
};

struct reasm_slot {
    bool used, poisoned;
    struct reasm_key key;
    uint64_t expires, created;
    uint32_t total;    /* end of the datagram once the last fragment arrived, else 0 */
    uint32_t received; /* bytes received (no overlaps are kept, so exact) */
    uint32_t highest;  /* highest end seen */
    uint8_t first_proto; /* IPv6: Next Header of the offset-0 fragment */
    bool have_first;
    uint8_t units[REASM_BUF / 8 / 8]; /* bitmap of received 8-byte units */
    uint8_t data[REASM_BUF];
};

struct reasm_table {
    struct reasm_slot slot[REASM_SLOTS];
    struct reasm_stats stats;
};

enum reasm_result {
    REASM_DONE = 1,     /* *out holds the whole datagram (valid until the next call) */
    REASM_PENDING = 0,
    REASM_E_OVERLAP = -1,
    REASM_E_TOOBIG = -2,
    REASM_E_ALIGN = -3,
    REASM_E_POISONED = -4,
    REASM_E_INCONSISTENT = -5,
    REASM_E_DUPLICATE = -6,
};

void reasm_init(struct reasm_table *t);
/* One fragment: `off` in bytes, `more` the M flag. `proto` is the
 * upper-layer protocol carried by this fragment (IPv6: the Fragment
 * header's Next Header; only the offset-0 fragment's counts). max_len is
 * the largest datagram payload allowed. On REASM_DONE, *out and *out_len give
 * the reassembled payload and *out_proto its protocol. */
int reasm_input(struct reasm_table *t, const struct reasm_key *k, uint32_t off, bool more, uint8_t proto,
                const uint8_t *data, size_t len, uint32_t max_len, uint64_t now_ms, const uint8_t **out,
                size_t *out_len, uint8_t *out_proto);
/* Drops expired datagrams; returns how many. */
int reasm_expire(struct reasm_table *t, uint64_t now_ms);
int reasm_pending(const struct reasm_table *t);

#endif
