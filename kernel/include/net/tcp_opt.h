#ifndef AURORA_NET_TCP_OPT_H
#define AURORA_NET_TCP_OPT_H
#include "types.h"
#include "net/proto.h"

/* 1.5: portable TCP pieces (host-tested and fuzzed): option parsing and
 * building (MSS, window scale RFC 7323, SACK RFC 2018), sequence-range
 * lists (the out-of-order receive map and the sender's SACK scoreboard),
 * the retransmission-timer estimator (RFC 6298) and the NewReno
 * congestion-window rules (RFC 5681, RFC 6582). */

#define TCPOPT_EOL 0
#define TCPOPT_NOP 1
#define TCPOPT_MSS 2
#define TCPOPT_WSCALE 3
#define TCPOPT_SACK_OK 4
#define TCPOPT_SACK 5
#define TCPOPT_TIMESTAMP 8
#define TCP_MAX_WSCALE 14
#define TCP_MAX_SACK 4

struct sack_block {
    uint32_t l, r; /* [l, r) in sequence space */
};

struct tcp_opts {
    bool has_mss, has_ws, sack_ok, has_ts;
    uint16_t mss;
    uint8_t ws; /* clamped to 14 (RFC 7323 2.3) */
    int nsack;
    struct sack_block sack[TCP_MAX_SACK];
    uint32_t tsval, tsecr;
};

/* Parses the option bytes of a segment (header bytes 20..hl). Returns 0,
 * or -1 for a malformed option list (length 0/1, past the end, wrong
 * fixed length). Unknown options are skipped. */
int tcp_parse_opts(const uint8_t *o, size_t len, struct tcp_opts *out);
/* SYN options: MSS, then (when wanted) NOP+WS and SACK-permitted. ws < 0
 * leaves window scaling out. Returns the length (a multiple of 4). */
size_t tcp_build_syn_opts(uint8_t *buf, uint16_t mss, int ws, bool sack_ok);
/* NOP NOP SACK with up to `n` blocks (at most 4, and at most what `cap`
 * holds). Returns the length (a multiple of 4), 0 for n == 0. */
size_t tcp_build_sack_opt(uint8_t *buf, size_t cap, const struct sack_block *b, int n);

/* ---- sequence-range lists ------------------------------------------------ */

#define SEQLIST_MAX 16
struct seqlist {
    int n;
    struct sack_block r[SEQLIST_MAX]; /* sorted, disjoint, non-adjacent */
    uint32_t last_l, last_r;          /* most recently added (merged) block, for SACK order */
};
void seqlist_clear(struct seqlist *s);
/* Adds [l, r) and merges; when the list is full the block furthest from
 * `base` is dropped (receivers may renege on SACKed data, RFC 2018 8).
 * Sequence comparisons are relative to `base`. */
void seqlist_add(struct seqlist *s, uint32_t base, uint32_t l, uint32_t r);
/* Removes everything below `base`. */
void seqlist_trim(struct seqlist *s, uint32_t base);
/* If a range starts at or before `at`, removes it and returns its end;
 * otherwise returns `at`. */
uint32_t seqlist_take_front(struct seqlist *s, uint32_t at);
bool seqlist_contains(const struct seqlist *s, uint32_t base, uint32_t seq);
/* Bytes covered at or above base. */
uint32_t seqlist_bytes(const struct seqlist *s);
/* The SACK blocks to send: the most recent first (RFC 2018 4), then the
 * others nearest first. Returns the count (<= max). */
int seqlist_sack_blocks(const struct seqlist *s, struct sack_block *out, int max);
/* First sequence number in [from, limit) not covered, or `limit`. */
uint32_t seqlist_next_hole(const struct seqlist *s, uint32_t base, uint32_t from, uint32_t limit);
/* Highest covered end, or `base` for an empty list. */
uint32_t seqlist_high(const struct seqlist *s, uint32_t base);

/* ---- RFC 6298 retransmission timer ---------------------------------------- */

#define RTO_MIN_MS 1000   /* RFC 6298 (2.4) */
#define RTO_MAX_MS 60000  /* (2.5) */
#define RTO_INIT_MS 1000  /* (2.1) */
#define RTO_CLOCK_G_MS 4  /* timer granularity (the network task's period) */
struct rto_est {
    uint32_t srtt8;   /* smoothed RTT, ms x 8 */
    uint32_t rttvar4; /* variance, ms x 4 */
    uint32_t rto;     /* current RTO in ms (including backoff) */
    bool have_sample;
    uint32_t samples;
};
void rto_init(struct rto_est *e);
void rto_sample(struct rto_est *e, uint32_t rtt_ms);
void rto_backoff(struct rto_est *e); /* (5.5): double, capped at RTO_MAX */
uint32_t rto_base(const struct rto_est *e); /* SRTT + max(G, 4 RTTVAR), clamped */

/* ---- NewReno congestion control ------------------------------------------- */

struct cc_state {
    uint32_t cwnd, ssthresh; /* bytes */
    uint32_t mss;
    bool in_recovery;
    uint32_t recover;        /* snd_nxt when recovery began (RFC 6582) */
    uint32_t dupacks;
    uint64_t fast_retransmits, timeouts, recoveries;
};
void cc_init(struct cc_state *c, uint32_t mss);
/* A new cumulative ACK of `acked` bytes outside recovery. */
void cc_on_ack(struct cc_state *c, uint32_t acked);
/* Entering fast recovery with `flight` bytes outstanding. */
void cc_enter_recovery(struct cc_state *c, uint32_t flight, uint32_t snd_nxt);
/* An ACK during recovery: full (ack >= recover) or partial. Returns true
 * when recovery ends. */
bool cc_recovery_ack(struct cc_state *c, uint32_t ack, uint32_t acked, uint32_t flight);
void cc_on_timeout(struct cc_state *c, uint32_t flight);

#endif
