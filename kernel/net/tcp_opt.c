/* 1.5: portable TCP pieces (see net/tcp_opt.h). */
#include "net/tcp_opt.h"
#include "lib.h"

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

int tcp_parse_opts(const uint8_t *o, size_t len, struct tcp_opts *out)
{
    memset(out, 0, sizeof *out);
    size_t i = 0;
    while (i < len) {
        uint8_t kind = o[i];
        if (kind == TCPOPT_EOL)
            break;
        if (kind == TCPOPT_NOP) {
            i++;
            continue;
        }
        if (i + 2 > len)
            return -1;
        size_t ol = o[i + 1];
        if (ol < 2 || i + ol > len)
            return -1;
        const uint8_t *v = o + i + 2;
        switch (kind) {
        case TCPOPT_MSS:
            if (ol != 4)
                return -1;
            out->has_mss = true;
            out->mss = (uint16_t)(v[0] << 8 | v[1]);
            break;
        case TCPOPT_WSCALE:
            if (ol != 3)
                return -1;
            out->has_ws = true;
            out->ws = v[0] > TCP_MAX_WSCALE ? TCP_MAX_WSCALE : v[0];
            break;
        case TCPOPT_SACK_OK:
            if (ol != 2)
                return -1;
            out->sack_ok = true;
            break;
        case TCPOPT_SACK:
            if (ol < 10 || (ol - 2) % 8)
                return -1;
            for (size_t b = 0; b + 8 <= ol - 2 && out->nsack < TCP_MAX_SACK; b += 8) {
                out->sack[out->nsack].l = rd32(v + b);
                out->sack[out->nsack].r = rd32(v + b + 4);
                out->nsack++;
            }
            break;
        case TCPOPT_TIMESTAMP:
            if (ol != 10)
                return -1;
            out->has_ts = true;
            out->tsval = rd32(v);
            out->tsecr = rd32(v + 4);
            break;
        default:
            break;
        }
        i += ol;
    }
    return 0;
}

size_t tcp_build_syn_opts(uint8_t *b, uint16_t mss, int ws, bool sack_ok)
{
    size_t n = 0;
    b[n++] = TCPOPT_MSS;
    b[n++] = 4;
    b[n++] = (uint8_t)(mss >> 8);
    b[n++] = (uint8_t)mss;
    if (ws >= 0) {
        b[n++] = TCPOPT_NOP;
        b[n++] = TCPOPT_WSCALE;
        b[n++] = 3;
        b[n++] = (uint8_t)(ws > TCP_MAX_WSCALE ? TCP_MAX_WSCALE : ws);
    }
    if (sack_ok) {
        b[n++] = TCPOPT_NOP;
        b[n++] = TCPOPT_NOP;
        b[n++] = TCPOPT_SACK_OK;
        b[n++] = 2;
    }
    return n;
}

size_t tcp_build_sack_opt(uint8_t *b, size_t cap, const struct sack_block *blk, int n)
{
    if (n <= 0 || cap < 12)
        return 0;
    if (n > TCP_MAX_SACK)
        n = TCP_MAX_SACK;
    while (n > 0 && (size_t)(4 + 8 * n) > cap)
        n--;
    b[0] = TCPOPT_NOP;
    b[1] = TCPOPT_NOP;
    b[2] = TCPOPT_SACK;
    b[3] = (uint8_t)(2 + 8 * n);
    for (int i = 0; i < n; i++) {
        wr32(b + 4 + 8 * i, blk[i].l);
        wr32(b + 8 + 8 * i, blk[i].r);
    }
    return (size_t)(4 + 8 * n);
}

/* ---- sequence-range lists ----------------------------------------------------- */

void seqlist_clear(struct seqlist *s)
{
    s->n = 0;
    s->last_l = s->last_r = 0;
}

void seqlist_add(struct seqlist *s, uint32_t base, uint32_t l, uint32_t r)
{
    if (!seq_lt(l, r))
        return;
    if (seq_lt(l, base))
        l = base;
    if (!seq_lt(l, r))
        return;
    /* Work in offsets from base so ordinary comparisons apply. */
    uint32_t lo = l - base, hi = r - base;
    struct sack_block tmp[SEQLIST_MAX + 1];
    int m = 0;
    bool placed = false;
    for (int i = 0; i < s->n; i++) {
        uint32_t a = s->r[i].l - base, b = s->r[i].r - base;
        if (b < lo) { /* entirely below, not touching */
            tmp[m++] = s->r[i];
            continue;
        }
        if (a > hi) { /* entirely above */
            if (!placed) {
                tmp[m].l = base + lo;
                tmp[m].r = base + hi;
                m++;
                placed = true;
            }
            tmp[m++] = s->r[i];
            continue;
        }
        /* overlapping or adjacent: merge into [lo, hi) */
        if (a < lo)
            lo = a;
        if (b > hi)
            hi = b;
    }
    if (!placed) {
        tmp[m].l = base + lo;
        tmp[m].r = base + hi;
        m++;
    }
    s->last_l = base + lo;
    s->last_r = base + hi;
    if (m > SEQLIST_MAX) {
        /* Drop the block furthest from base (unless it is the new one). */
        int drop = m - 1;
        if (tmp[drop].l == s->last_l && tmp[drop].r == s->last_r)
            drop = m - 2;
        for (int i = drop; i < m - 1; i++)
            tmp[i] = tmp[i + 1];
        m--;
    }
    for (int i = 0; i < m; i++)
        s->r[i] = tmp[i];
    s->n = m;
}

void seqlist_trim(struct seqlist *s, uint32_t base)
{
    int m = 0;
    for (int i = 0; i < s->n; i++) {
        if (seq_le(s->r[i].r, base))
            continue;
        s->r[m] = s->r[i];
        if (seq_lt(s->r[m].l, base))
            s->r[m].l = base;
        m++;
    }
    s->n = m;
}

uint32_t seqlist_take_front(struct seqlist *s, uint32_t at)
{
    if (s->n && seq_le(s->r[0].l, at)) {
        uint32_t end = s->r[0].r;
        for (int i = 1; i < s->n; i++)
            s->r[i - 1] = s->r[i];
        s->n--;
        return seq_gt(end, at) ? end : at;
    }
    return at;
}

bool seqlist_contains(const struct seqlist *s, uint32_t base, uint32_t seq)
{
    uint32_t x = seq - base;
    for (int i = 0; i < s->n; i++)
        if (x >= s->r[i].l - base && x < s->r[i].r - base)
            return true;
    return false;
}

uint32_t seqlist_bytes(const struct seqlist *s)
{
    uint32_t n = 0;
    for (int i = 0; i < s->n; i++)
        n += s->r[i].r - s->r[i].l;
    return n;
}

int seqlist_sack_blocks(const struct seqlist *s, struct sack_block *out, int max)
{
    int n = 0;
    int recent = -1;
    for (int i = 0; i < s->n; i++)
        if (seq_le(s->r[i].l, s->last_l) && seq_ge(s->r[i].r, s->last_r) && seq_lt(s->last_l, s->last_r))
            recent = i;
    if (recent >= 0 && n < max)
        out[n++] = s->r[recent];
    for (int i = 0; i < s->n && n < max; i++)
        if (i != recent)
            out[n++] = s->r[i];
    return n;
}

uint32_t seqlist_next_hole(const struct seqlist *s, uint32_t base, uint32_t from, uint32_t limit)
{
    uint32_t x = from - base, lim = limit - base;
    for (int i = 0; i < s->n && x < lim; i++) {
        uint32_t a = s->r[i].l - base, b = s->r[i].r - base;
        if (x < a)
            break;
        if (x < b)
            x = b;
    }
    return base + (x < lim ? x : lim);
}

uint32_t seqlist_high(const struct seqlist *s, uint32_t base)
{
    return s->n ? s->r[s->n - 1].r : base;
}

/* ---- RFC 6298 ----------------------------------------------------------------- */

void rto_init(struct rto_est *e)
{
    memset(e, 0, sizeof *e);
    e->rto = RTO_INIT_MS;
}

uint32_t rto_base(const struct rto_est *e)
{
    if (!e->have_sample)
        return RTO_INIT_MS;
    uint32_t var = e->rttvar4; /* 4 * RTTVAR in ms (rttvar4 holds RTTVAR x 4) */
    uint32_t rto = e->srtt8 / 8 + (var > RTO_CLOCK_G_MS ? var : RTO_CLOCK_G_MS);
    if (rto < RTO_MIN_MS)
        rto = RTO_MIN_MS;
    if (rto > RTO_MAX_MS)
        rto = RTO_MAX_MS;
    return rto;
}

void rto_sample(struct rto_est *e, uint32_t r)
{
    if (r == 0)
        r = 1;
    if (r > 120000)
        r = 120000;
    if (!e->have_sample) {
        /* (2.2) SRTT = R, RTTVAR = R/2 */
        e->srtt8 = r * 8;
        e->rttvar4 = r * 2;
        e->have_sample = true;
    } else {
        /* (2.3) RTTVAR = 3/4 RTTVAR + 1/4 |SRTT - R'|; SRTT = 7/8 SRTT + 1/8 R' */
        uint32_t srtt = e->srtt8 / 8;
        uint32_t delta = srtt > r ? srtt - r : r - srtt;
        /* rttvar4 = 4*RTTVAR: new = 3/4 * old + delta */
        e->rttvar4 = e->rttvar4 - e->rttvar4 / 4 + delta;
        e->srtt8 = e->srtt8 - e->srtt8 / 8 + r;
    }
    e->samples++;
    e->rto = rto_base(e);
}

void rto_backoff(struct rto_est *e)
{
    uint32_t r = e->rto * 2;
    e->rto = r > RTO_MAX_MS ? RTO_MAX_MS : r;
}

/* ---- NewReno -------------------------------------------------------------------- */

void cc_init(struct cc_state *c, uint32_t mss)
{
    memset(c, 0, sizeof *c);
    c->mss = mss ? mss : 536;
    /* RFC 6928 initial window: min(10 MSS, max(2 MSS, 14600)) */
    uint32_t iw = 10 * c->mss;
    uint32_t cap = 2 * c->mss > 14600 ? 2 * c->mss : 14600;
    c->cwnd = iw < cap ? iw : cap;
    c->ssthresh = 0xFFFFFFFFu; /* arbitrarily high (RFC 5681 3.1) */
}

void cc_on_ack(struct cc_state *c, uint32_t acked)
{
    c->dupacks = 0;
    if (c->cwnd < c->ssthresh) {
        /* slow start with appropriate byte counting, L = 2 MSS (RFC 3465) */
        uint32_t inc = acked < 2 * c->mss ? acked : 2 * c->mss;
        c->cwnd += inc;
    } else {
        /* congestion avoidance: about one MSS per RTT (RFC 5681 eq. 3) */
        uint32_t inc = (uint32_t)((uint64_t)c->mss * c->mss / (c->cwnd ? c->cwnd : 1));
        c->cwnd += inc ? inc : 1;
    }
    if (c->cwnd > 64u << 20)
        c->cwnd = 64u << 20;
}

static uint32_t half_flight(const struct cc_state *c, uint32_t flight)
{
    uint32_t h = flight / 2;
    return h > 2 * c->mss ? h : 2 * c->mss; /* RFC 5681 eq. 4 */
}

void cc_enter_recovery(struct cc_state *c, uint32_t flight, uint32_t snd_nxt)
{
    c->ssthresh = half_flight(c, flight);
    c->cwnd = c->ssthresh + 3 * c->mss;
    c->in_recovery = true;
    c->recover = snd_nxt;
    c->fast_retransmits++;
    c->recoveries++;
}

bool cc_recovery_ack(struct cc_state *c, uint32_t ack, uint32_t acked, uint32_t flight)
{
    if (seq_ge(ack, c->recover)) {
        /* full acknowledgment (RFC 6582 3.2 step 3, option 1) */
        uint32_t f = flight + c->mss;
        c->cwnd = c->ssthresh < f ? c->ssthresh : f;
        c->in_recovery = false;
        c->dupacks = 0;
        return true;
    }
    /* partial acknowledgment: deflate by the amount acked, add back one MSS */
    if (acked >= c->cwnd)
        c->cwnd = c->mss;
    else
        c->cwnd -= acked;
    if (acked >= c->mss)
        c->cwnd += c->mss;
    return false;
}

void cc_on_timeout(struct cc_state *c, uint32_t flight)
{
    c->ssthresh = half_flight(c, flight);
    c->cwnd = c->mss; /* loss window (RFC 5681 eq. 5) */
    c->in_recovery = false;
    c->dupacks = 0;
    c->timeouts++;
}
