/* TCP (RFC 9293), 1.5:
 *   - active and passive open (listen/accept with a backlog),
 *   - window scaling (RFC 7323 2) and SACK (RFC 2018) in both directions:
 *     out-of-order data is kept in the receive ring and reported in SACK
 *     blocks; the sender keeps a scoreboard of SACKed ranges,
 *   - NewReno congestion control (RFC 5681 slow start / congestion
 *     avoidance with RFC 3465 byte counting, RFC 6582 fast recovery) with
 *     SACK-based loss recovery when both ends agreed on SACK (RFC 6675,
 *     simplified: holes below the highest SACKed byte are lost),
 *   - the retransmission timer of RFC 6298 (Karn's algorithm, 1 s minimum,
 *     exponential backoff to 60 s),
 *   - RFC 5961 challenge ACKs for in-window RST/SYN.
 * Not implemented: timestamps (RFC 7323 3), keep-alives, urgent data, the
 * Nagle algorithm (writes go out as soon as the windows allow), SYN cookies
 * and simultaneous open. Runs in the network task; the blocking calls run
 * in the caller's task and wait on the TCB. */
#include "net/net_internal.h"
#include "net/tcp_opt.h"
#include "net/pf.h"
#include "core/sched.h"
#include "core/time.h"
#include "core/log.h"
#include "core/process.h"
#include "abi/aurora_abi.h"
#include "kalloc.h"
#include "lib.h"

#define TCP_MAX 32
#define TCP_SBUF (128u * 1024u)
#define TCP_RBUF (128u * 1024u)
#define TCP_MSS4 1460
#define TCP_MSS6 1440
#define RCV_WSCALE 3 /* 128 KiB >> 3 fits the 16-bit field with room to grow */
#define MAX_RETRIES 8
#define MAX_SYN_RETRIES 6
#define TIME_WAIT_MS 2000
#define FIN_WAIT2_MS 15000
#define MAX_BACKLOG 16
#define DUPACK_THRESH 3

#define F_FIN 0x01
#define F_SYN 0x02
#define F_RST 0x04
#define F_PSH 0x08
#define F_ACK 0x10

enum { T_CLOSED, T_LISTEN, T_SYN_SENT, T_SYN_RCVD, T_ESTABLISHED, T_FIN_WAIT_1, T_FIN_WAIT_2, T_CLOSE_WAIT, T_CLOSING,
       T_LAST_ACK, T_TIME_WAIT };
static const char *const state_names[] = { "CLOSED", "LISTEN", "SYN_SENT", "SYN_RCVD", "ESTABLISHED", "FIN_WAIT_1",
                                           "FIN_WAIT_2", "CLOSE_WAIT", "CLOSING", "LAST_ACK", "TIME_WAIT" };

struct tcb {
    bool used, orphan, v4only, v6only, bound, accepted;
    int state;
    struct netaddr laddr, raddr;
    uint16_t lport, rport;
    /* passive open */
    struct tcb *parent;
    int backlog;
    uint32_t accept_seq;
    /* sequence space */
    uint32_t iss, irs, snd_una, snd_nxt, snd_max, snd_wnd, snd_wl1, snd_wl2, rcv_nxt, rcv_adv;
    uint8_t snd_ws, rcv_ws;
    bool ws_ok, sack_ok;
    uint16_t mss;
    /* buffers (rings) */
    uint8_t *sbuf; /* bytes from snd_una on (unacked + unsent) */
    uint32_t shead, slen;
    uint8_t *rbuf; /* in order: [rhead, rhead + rlen); out of order data follows at its offset */
    uint32_t rhead, rlen;
    struct seqlist ooo;    /* received out-of-order ranges above rcv_nxt */
    struct seqlist sacked; /* ranges the peer SACKed above snd_una */
    bool ooo_fin;
    uint32_t ooo_fin_seq;
    bool fin_pending, fin_sent, rx_fin, shut_rd;
    int err;
    uint64_t rto_at, deadline;
    struct rto_est rtt;
    int retries;
    struct cc_state cc;
    bool timing;
    uint32_t timed_seq;
    uint64_t timed_at;
    uint32_t rexmit_high; /* recovery: everything below has been retransmitted */
    int unacked_segs;
    bool ack_pending;
    /* statistics */
    uint64_t retransmits, sack_rexmits, ooo_segs, bytes_acked, bytes_rcvd;
};

static struct tcb tcbs[TCP_MAX];
static uint32_t accept_counter;
static uint64_t listen_drops, syns_received;

uint64_t tcp_listen_drops(void) { return listen_drops; }
uint64_t tcp_syns_received(void) { return syns_received; }

const char *tcp_state_name(const struct tcb *t) { return state_names[t->state]; }

static bool synchronized(const struct tcb *t)
{
    return t->state >= T_ESTABLISHED;
}

static bool child_ready(const struct tcb *c)
{
    return c->state == T_ESTABLISHED || c->state == T_CLOSE_WAIT;
}

int tcp_poll(const struct tcb *t)
{
    int r = 0;
    if (t->state == T_LISTEN) {
        for (int i = 0; i < TCP_MAX; i++)
            if (tcbs[i].used && tcbs[i].parent == t && !tcbs[i].accepted && child_ready(&tcbs[i]))
                return 1;
        return 0;
    }
    if (t->rlen || t->rx_fin || t->shut_rd || t->state == T_CLOSED || t->state == T_CLOSE_WAIT || t->err)
        r |= 1; /* a read would not block (data, EOF or error) */
    if (((t->state == T_ESTABLISHED || t->state == T_CLOSE_WAIT) && !t->fin_pending && t->slen < TCP_SBUF) || t->err)
        r |= 2;
    if ((t->state == T_CLOSED && t->rport) || t->err)
        r |= 4;
    return r;
}

int tcp_active_count(void)
{
    int n = 0;
    for (int i = 0; i < TCP_MAX; i++)
        n += tcbs[i].used;
    return n;
}

void tcp_describe(const struct tcb *t, char *buf, size_t cap)
{
    char ip[NETADDR_STRLEN];
    netaddr_format(&t->raddr, ip, sizeof ip);
    if (t->state == T_LISTEN)
        k_snprintf(buf, cap, "tcp %5u LISTEN", t->lport);
    else
        k_snprintf(buf, cap, "tcp %5u -> %s:%u %s%s", t->lport, ip, t->rport, state_names[t->state],
                   t->orphan ? " (closing)" : "");
}

void tcp_names(const struct tcb *t, struct netaddr *la, uint16_t *lp, struct netaddr *ra, uint16_t *rp)
{
    if (la)
        *la = t->laddr;
    if (lp)
        *lp = t->lport;
    if (ra)
        *ra = t->raddr;
    if (rp)
        *rp = t->rport;
}

int tcp_take_error(struct tcb *t)
{
    int e = t->err;
    t->err = 0;
    return e;
}

uint32_t tcp_readable(const struct tcb *t) { return t->rlen; }

void tcp_info(const struct tcb *t, struct aurora_tcpinfo *o)
{
    memset(o, 0, sizeof *o);
    o->state = (uint32_t)t->state;
    o->mss = t->mss;
    o->snd_wscale = t->snd_ws;
    o->rcv_wscale = t->rcv_ws;
    o->sack_ok = t->sack_ok;
    o->cwnd = t->cc.cwnd;
    o->ssthresh = t->cc.ssthresh;
    o->srtt_ms = t->rtt.srtt8 / 8;
    o->rttvar_ms = t->rtt.rttvar4 / 4;
    o->rto_ms = t->rtt.rto;
    o->retransmits = t->retransmits;
    o->fast_retransmits = t->cc.fast_retransmits;
    o->timeouts = t->cc.timeouts;
    o->sacked_retransmits = t->sack_rexmits;
    o->ooo_segments = t->ooo_segs;
    o->bytes_acked = t->bytes_acked;
    o->bytes_received = t->bytes_rcvd;
    o->snd_wnd = t->snd_wnd;
    o->rcv_wnd = t->rbuf ? TCP_RBUF - t->rlen : 0;
}

/* ---- allocation ------------------------------------------------------------- */

static bool alloc_bufs(struct tcb *t)
{
    if (!t->sbuf)
        t->sbuf = kmalloc(TCP_SBUF);
    if (!t->rbuf)
        t->rbuf = kmalloc(TCP_RBUF);
    return t->sbuf && t->rbuf;
}

static void release(struct tcb *t)
{
    kfree(t->sbuf);
    kfree(t->rbuf);
    t->sbuf = t->rbuf = NULL;
    t->used = false;
}

struct tcb *tcp_open(void)
{
    for (int i = 0; i < TCP_MAX; i++) {
        if (!tcbs[i].used) {
            memset(&tcbs[i], 0, sizeof tcbs[i]);
            tcbs[i].used = true;
            tcbs[i].state = T_CLOSED;
            rto_init(&tcbs[i].rtt);
            return &tcbs[i];
        }
    }
    return NULL;
}

void tcp_set_family(struct tcb *t, bool v4only, bool v6only)
{
    t->v4only = v4only;
    t->v6only = v6only && !v4only;
}

bool tcp_port_in_use(uint16_t port)
{
    for (int i = 0; i < TCP_MAX; i++)
        if (tcbs[i].used && tcbs[i].lport == port)
            return true;
    return false;
}

static uint16_t ephemeral_port(void)
{
    uint32_t span = 65536u - 49152u, start = net_random32() % span;
    for (uint32_t i = 0; i < span; i++) {
        uint16_t p = (uint16_t)(49152u + (start + i) % span);
        if (!tcp_port_in_use(p))
            return p;
    }
    return 0;
}

int tcp_bind(struct tcb *t, const struct netaddr *a, uint16_t port)
{
    if (t->state != T_CLOSED || t->bound)
        return AE_INVAL;
    if (port == 0) {
        port = ephemeral_port();
        if (!port)
            return AE_ADDRINUSE;
    } else {
        /* Conflicts: another listener or bound-but-unconnected socket on
         * the port with an overlapping address. Connections that came
         * from an earlier listener on the port (accepted, TIME_WAIT) do
         * not block a new listener (SO_REUSEADDR behaviour). */
        for (int i = 0; i < TCP_MAX; i++) {
            const struct tcb *o = &tcbs[i];
            if (!o->used || o == t || o->lport != port || o->orphan)
                continue;
            if (o->state != T_LISTEN && !(o->state == T_CLOSED && o->bound))
                continue;
            /* SSH: an IPv6-only socket and an IPv4 one share the port (as
             * on Linux: Dropbear binds [::]:22 with IPV6_V6ONLY, then
             * 0.0.0.0:22; the second bind failed, so IPv4 was refused). */
            if ((o->v6only && (t->v4only || netaddr_is_v4(a))) ||
                (t->v6only && (o->v4only || netaddr_is_v4(&o->laddr))))
                continue;
            if (netaddr_is_any(&o->laddr) || netaddr_is_any(a) || netaddr_eq(&o->laddr, a))
                return AE_ADDRINUSE;
        }
    }
    t->laddr = *a;
    t->lport = port;
    t->bound = true;
    return 0;
}

/* ---- output ------------------------------------------------------------------- */

static uint32_t rcv_space(const struct tcb *t) { return t->rbuf ? TCP_RBUF - t->rlen : 0; }

static uint16_t local_mss(const struct netaddr *peer) { return netaddr_is_v4(peer) ? TCP_MSS4 : TCP_MSS6; }

static void sbuf_copy(const struct tcb *t, uint32_t off, uint8_t *dst, uint32_t n)
{
    uint32_t pos = (t->shead + off) % TCP_SBUF;
    uint32_t first = MIN(n, TCP_SBUF - pos);
    memcpy(dst, t->sbuf + pos, first);
    if (n > first)
        memcpy(dst + first, t->sbuf, n - first);
}

/* Builds and sends one segment. Data comes from the send ring at
 * sequence `seq`. Returns 0 or the error of the IP layer. */
static int xmit(struct tcb *t, uint32_t seq, uint8_t flags, uint32_t len)
{
    static uint8_t seg[60 + TCP_MSS4];
    uint8_t opts[40];
    size_t ol = 0;
    if (flags & F_SYN) {
        bool synack = (flags & F_ACK) != 0;
        /* On a SYN-ACK, offer window scaling and SACK only if the peer did. */
        int ws = (!synack || t->ws_ok) ? t->rcv_ws : -1;
        bool sack = !synack || t->sack_ok;
        ol = tcp_build_syn_opts(opts, local_mss(&t->raddr), ws, sack);
    } else if (t->sack_ok && t->ooo.n && !(flags & F_RST)) {
        struct sack_block b[TCP_MAX_SACK];
        int n = seqlist_sack_blocks(&t->ooo, b, TCP_MAX_SACK);
        ol = tcp_build_sack_opt(opts, sizeof opts, b, n);
    }
    uint32_t hl = 20 + (uint32_t)ol;
    if (len > TCP_MSS4)
        len = TCP_MSS4;
    memset(seg, 0, 20);
    seg[0] = (uint8_t)(t->lport >> 8);
    seg[1] = (uint8_t)t->lport;
    seg[2] = (uint8_t)(t->rport >> 8);
    seg[3] = (uint8_t)t->rport;
    uint32_t s = htonl(seq), a = htonl(t->rcv_nxt);
    memcpy(seg + 4, &s, 4);
    memcpy(seg + 8, &a, 4);
    seg[12] = (uint8_t)((hl / 4) << 4);
    seg[13] = flags;
    uint32_t win = rcv_space(t);
    uint32_t wfield = (flags & F_SYN) ? MIN(win, 65535u) : MIN(win >> t->rcv_ws, 65535u);
    seg[14] = (uint8_t)(wfield >> 8);
    seg[15] = (uint8_t)wfield;
    memcpy(seg + 20, opts, ol);
    if (len)
        sbuf_copy(t, seq - t->snd_una, seg + hl, len);
    uint16_t c = net_l4_checksum(&t->laddr, &t->raddr, IP_PROTO_TCP, seg, hl + len);
    memcpy(seg + 16, &c, 2);
    int r = net_send_l4(&t->laddr, &t->raddr, IP_PROTO_TCP, seg, hl + len);
    if (r == 0 && (flags & F_ACK)) {
        uint32_t adv = (flags & F_SYN) ? wfield : wfield << t->rcv_ws;
        if (seq_gt(t->rcv_nxt + adv, t->rcv_adv))
            t->rcv_adv = t->rcv_nxt + adv;
        t->ack_pending = false;
        t->unacked_segs = 0;
    }
    return r;
}

static void send_ack(struct tcb *t) { xmit(t, t->snd_nxt, F_ACK, 0); }

static void arm_rto(struct tcb *t) { t->rto_at = time_ms() + t->rtt.rto; }

static void become_closed(struct tcb *t, int err)
{
    t->state = T_CLOSED;
    if (err && !t->err)
        t->err = err;
    t->rto_at = 0;
    net_wake(t);
    if (t->parent)
        net_wake(t->parent);
    if (t->orphan || (t->parent && !t->accepted))
        release(t);
}

static uint32_t flight(const struct tcb *t) { return t->snd_max - t->snd_una; }

/* End of the hole starting at `hole`: the next SACKed byte, or `limit`. */
static uint32_t hole_end(const struct tcb *t, uint32_t hole, uint32_t limit)
{
    uint32_t x = hole - t->snd_una, lim = limit - t->snd_una;
    for (int i = 0; i < t->sacked.n; i++) {
        uint32_t a = t->sacked.r[i].l - t->snd_una;
        if (a > x)
            return a < lim ? t->sacked.r[i].l : limit;
    }
    return limit;
}

/* RFC 6675 pipe, simplified: outstanding bytes that are neither SACKed nor
 * considered lost (a hole below the highest SACKed byte that has not been
 * retransmitted in this recovery). */
static uint32_t pipe_estimate(const struct tcb *t)
{
    if (!t->sack_ok || !t->sacked.n)
        return t->snd_nxt - t->snd_una;
    uint32_t out = t->snd_max - t->snd_una;
    uint32_t sacked = seqlist_bytes(&t->sacked);
    uint32_t high = seqlist_high(&t->sacked, t->snd_una);
    uint32_t lost = 0;
    uint32_t s = t->snd_una;
    for (int guard = 0; guard <= SEQLIST_MAX && seq_lt(s, high); guard++) {
        uint32_t hole = seqlist_next_hole(&t->sacked, t->snd_una, s, high);
        if (!seq_lt(hole, high))
            break;
        uint32_t end = hole_end(t, hole, high);
        uint32_t from = seq_gt(t->rexmit_high, hole) ? t->rexmit_high : hole;
        if (seq_lt(from, end))
            lost += end - from;
        s = end;
    }
    return out - MIN(out, sacked + lost);
}

static bool can_send_data(const struct tcb *t)
{
    return t->state == T_ESTABLISHED || t->state == T_CLOSE_WAIT || t->state == T_FIN_WAIT_1 ||
           t->state == T_LAST_ACK || t->state == T_CLOSING;
}

/* Retransmits SACK holes during recovery while the pipe allows. */
static void recovery_output(struct tcb *t)
{
    uint32_t high = seqlist_high(&t->sacked, t->snd_una);
    uint32_t data_end = t->snd_una + t->slen;
    for (int guard = 0; guard < 256 && pipe_estimate(t) + t->mss <= t->cc.cwnd; guard++) {
        uint32_t from = seq_gt(t->rexmit_high, t->snd_una) ? t->rexmit_high : t->snd_una;
        uint32_t hole = seqlist_next_hole(&t->sacked, t->snd_una, from, high);
        if (!seq_lt(hole, high) || !seq_lt(hole, data_end))
            return;
        uint32_t lim = hole_end(t, hole, high);
        uint32_t n = MIN(MIN((uint32_t)t->mss, data_end - hole), lim - hole);
        if (!n || xmit(t, hole, F_ACK | F_PSH, n))
            return;
        t->rexmit_high = hole + n;
        t->retransmits++;
        t->sack_rexmits++;
    }
}

/* Sends whatever data (and FIN) the windows allow. */
static void output(struct tcb *t)
{
    if (!can_send_data(t) || !t->sbuf)
        return;
    if (t->cc.in_recovery && t->sack_ok)
        recovery_output(t);
    bool sent = false;
    uint32_t data_end = t->snd_una + t->slen;
    for (;;) {
        if (!seq_lt(t->snd_nxt, data_end))
            break;
        uint32_t wnd_edge = t->snd_una + t->snd_wnd;
        uint32_t room_rcv = seq_gt(wnd_edge, t->snd_nxt) ? wnd_edge - t->snd_nxt : 0;
        uint32_t pipe = (t->cc.in_recovery && t->sack_ok) ? pipe_estimate(t) : t->snd_nxt - t->snd_una;
        uint32_t room_cc = t->cc.cwnd > pipe ? t->cc.cwnd - pipe : 0;
        uint32_t n = MIN(MIN((uint32_t)t->mss, data_end - t->snd_nxt), MIN(room_rcv, room_cc));
        if (n == 0)
            break;
        /* Sender silly-window avoidance (RFC 9293 3.8.6.2.1): no runt
         * segment while a full one could follow soon, unless it is the end
         * of the data. */
        if (n < t->mss && n < data_end - t->snd_nxt && t->snd_nxt != t->snd_una)
            break;
        if (xmit(t, t->snd_nxt, F_ACK | ((t->snd_nxt + n == data_end) ? F_PSH : 0), n))
            break; /* NIC queue full or no route yet: the timer tries again */
        if (!t->timing && seq_ge(t->snd_nxt, t->snd_max)) {
            t->timing = true;
            t->timed_seq = t->snd_nxt;
            t->timed_at = time_ms();
        }
        t->snd_nxt += n;
        if (seq_gt(t->snd_nxt, t->snd_max))
            t->snd_max = t->snd_nxt;
        sent = true;
    }
    if (t->fin_pending && !t->fin_sent && t->snd_nxt == data_end) {
        if (xmit(t, data_end, F_FIN | F_ACK, 0) == 0) {
            t->fin_sent = true;
            t->snd_nxt = data_end + 1;
            if (seq_gt(t->snd_nxt, t->snd_max))
                t->snd_max = t->snd_nxt;
            if (t->state == T_ESTABLISHED)
                t->state = T_FIN_WAIT_1;
            else if (t->state == T_CLOSE_WAIT)
                t->state = T_LAST_ACK;
            sent = true;
        }
    }
    if (sent && !t->rto_at)
        arm_rto(t);
}

/* ---- connection set-up ---------------------------------------------------------- */

static void init_conn(struct tcb *t)
{
    t->iss = net_random32(); /* RFC 6528 asks for unpredictable ISNs (D-1.5-4) */
    t->snd_una = t->iss;
    t->snd_nxt = t->iss + 1;
    t->snd_max = t->iss + 1;
    t->rcv_ws = RCV_WSCALE;
    t->snd_ws = 0;
    t->ws_ok = false;
    t->mss = 536;
    seqlist_clear(&t->ooo);
    seqlist_clear(&t->sacked);
    rto_init(&t->rtt);
}

static void apply_syn_opts(struct tcb *t, const struct tcp_opts *o, bool we_offered)
{
    uint16_t mine = local_mss(&t->raddr);
    t->mss = o->has_mss ? (uint16_t)MIN((uint32_t)o->mss, (uint32_t)mine) : 536;
    if (t->mss < 88)
        t->mss = 88; /* RFC 6691-ish floor: never tiny segments */
    if (o->has_ws && we_offered) {
        t->ws_ok = true;
        t->snd_ws = o->ws;
    } else {
        t->ws_ok = false;
        t->snd_ws = 0;
        t->rcv_ws = 0; /* RFC 7323: both or neither */
    }
    t->sack_ok = o->sack_ok;
}

int tcp_connect2(struct tcb *t, const struct netaddr *ip, uint16_t port, uint64_t timeout_ms, bool nonblock)
{
    if (t->state == T_SYN_SENT)
        return AE_ALREADY;
    if (t->state != T_CLOSED || t->err)
        return t->state == T_CLOSED ? AE_INVAL : AE_ISCONN;
    if (port == 0)
        return AE_INVAL;
    if ((t->v4only && !netaddr_is_v4(ip)) || (t->v6only && netaddr_is_v4(ip)))
        return AE_AFNOSUPPORT;
    struct netaddr src;
    if (t->bound && !netaddr_is_any(&t->laddr))
        src = t->laddr;
    else if (!net_source_for(ip, &src))
        return netaddr_is_v4(ip) ? AE_NETDOWN : AE_NETUNREACH;
    if (!alloc_bufs(t))
        return AE_NOMEM;
    if (!t->bound) {
        t->lport = ephemeral_port();
        if (!t->lport)
            return AE_ADDRINUSE;
        t->bound = true;
    }
    t->laddr = src;
    t->raddr = *ip;
    t->rport = port;
    init_conn(t);
    t->state = T_SYN_SENT;
    t->timed_at = time_ms();
    int r = xmit(t, t->iss, F_SYN, 0);
    if (r == AE_PERM || r == AE_NETUNREACH || r == AE_MSGSIZE) {
        t->state = T_CLOSED;
        t->rport = 0;
        return r; /* blocked by the packet filter or no route */
    }
    arm_rto(t);
    if (nonblock)
        return AE_INPROGRESS;
    uint64_t deadline = time_ms() + timeout_ms;
    while (t->state == T_SYN_SENT) {
        uint64_t now = time_ms();
        if (now >= deadline) {
            become_closed(t, AE_TIMEDOUT);
            return AE_TIMEDOUT;
        }
        struct process *p = process_current();
        if (p && process_kill_pending(p))
            return AE_INTR;
        sched_wait_on(t, deadline - now);
    }
    if (t->state == T_ESTABLISHED || t->state == T_CLOSE_WAIT)
        return 0;
    int e = t->err ? t->err : AE_CONNREFUSED;
    t->err = 0;
    return e;
}

int tcp_listen(struct tcb *t, int backlog)
{
    if (t->state == T_LISTEN) {
        t->backlog = CLAMP(backlog, 1, MAX_BACKLOG);
        return 0;
    }
    if (t->state != T_CLOSED || !t->bound)
        return AE_INVAL;
    t->backlog = CLAMP(backlog, 1, MAX_BACKLOG);
    t->state = T_LISTEN;
    return 0;
}

struct tcb *tcp_accept(struct tcb *t, bool nonblock, int *err)
{
    for (;;) {
        if (t->state != T_LISTEN) {
            *err = AE_INVAL;
            return NULL;
        }
        struct tcb *best = NULL;
        for (int i = 0; i < TCP_MAX; i++) {
            struct tcb *c = &tcbs[i];
            if (!c->used || c->parent != t || c->accepted || !child_ready(c))
                continue;
            if (!best || seq_lt(c->accept_seq, best->accept_seq))
                best = c;
        }
        if (best) {
            best->accepted = true;
            best->parent = NULL;
            return best;
        }
        if (nonblock) {
            *err = AE_AGAIN;
            return NULL;
        }
        struct process *p = process_current();
        if (p && process_kill_pending(p)) {
            *err = AE_INTR;
            return NULL;
        }
        if (task_interrupted(sched_current())) {
            *err = AE_INTR;
            return NULL;
        }
        sched_wait_on(t, 0);
    }
}

/* ---- user data ------------------------------------------------------------------ */

long tcp_send(struct tcb *t, const void *buf, uint64_t len, bool nonblock)
{
    const uint8_t *p = buf;
    uint64_t done = 0;
    while (done < len) {
        if (t->err && (t->state == T_CLOSED))
            return done ? (long)done : t->err;
        if (t->state == T_SYN_SENT || t->state == T_SYN_RCVD) {
            if (nonblock)
                return done ? (long)done : AE_AGAIN;
            sched_wait_on(t, 1000);
            continue;
        }
        if (t->state != T_ESTABLISHED && t->state != T_CLOSE_WAIT)
            return done ? (long)done : (t->err ? t->err : (t->state == T_CLOSED && !t->rport ? AE_NOTCONN : AE_PIPE));
        if (t->fin_pending)
            return done ? (long)done : AE_PIPE;
        uint32_t space = TCP_SBUF - t->slen;
        if (space == 0) {
            /* 2.0d: a ring SEND parks instead of waiting */
            struct task *self = sched_current();
            if (nonblock || (self && self->aio_nowait))
                return done ? (long)done : AE_AGAIN;
            struct process *pr = process_current();
            if (pr && process_kill_pending(pr))
                return done ? (long)done : AE_INTR;
            if (!sched_wait_on(t, 30000) && TCP_SBUF - t->slen == 0 && t->state == T_ESTABLISHED &&
                t->rto_at == 0)
                return done ? (long)done : AE_TIMEDOUT;
            continue;
        }
        uint32_t n = (uint32_t)MIN((uint64_t)space, len - done);
        uint32_t pos = (t->shead + t->slen) % TCP_SBUF;
        uint32_t first = MIN(n, TCP_SBUF - pos);
        memcpy(t->sbuf + pos, p + done, first);
        if (n > first)
            memcpy(t->sbuf, p + done + first, n - first);
        t->slen += n;
        done += n;
        output(t);
    }
    return (long)done;
}

long tcp_recv(struct tcb *t, void *buf, uint64_t len, uint64_t timeout_ms, bool nonblock, bool peek)
{
    uint64_t deadline = timeout_ms ? time_ms() + timeout_ms : UINT64_MAX;
    for (;;) {
        if (t->rlen) {
            uint8_t *dst = buf;
            uint32_t n = (uint32_t)MIN((uint64_t)t->rlen, len);
            uint32_t first = MIN(n, TCP_RBUF - t->rhead);
            memcpy(dst, t->rbuf + t->rhead, first);
            if (n > first)
                memcpy(dst + first, t->rbuf, n - first);
            if (peek)
                return (long)n;
            uint32_t adv_left = seq_gt(t->rcv_adv, t->rcv_nxt) ? t->rcv_adv - t->rcv_nxt : 0;
            t->rhead = (t->rhead + n) % TCP_RBUF;
            t->rlen -= n;
            /* Window update once the window would open by two segments
             * or half the buffer (receiver SWS avoidance). */
            uint32_t now_win = (rcv_space(t) >> t->rcv_ws) << t->rcv_ws;
            if (synchronized(t) && t->state != T_TIME_WAIT && t->state != T_CLOSED &&
                now_win >= adv_left + MIN(2u * t->mss, TCP_RBUF / 2))
                send_ack(t);
            return (long)n;
        }
        if (t->rx_fin || t->shut_rd)
            return 0;
        if (t->state == T_CLOSED) {
            int e = t->err;
            return e ? e : (t->rport ? 0 : AE_NOTCONN);
        }
        if (t->state == T_LISTEN)
            return AE_NOTCONN;
        if (nonblock)
            return AE_AGAIN;
        uint64_t now = time_ms();
        if (now >= deadline)
            return AE_TIMEDOUT;
        struct process *p = process_current();
        if (p && process_kill_pending(p))
            return AE_INTR;
        if (task_interrupted(sched_current()))
            return AE_INTR;
        sched_wait_on(t, deadline == UINT64_MAX ? 0 : deadline - now);
    }
}

static void send_reset_tcb(struct tcb *t)
{
    xmit(t, t->snd_nxt, F_RST | F_ACK, 0);
}

static void close_listener(struct tcb *t)
{
    for (int i = 0; i < TCP_MAX; i++) {
        struct tcb *c = &tcbs[i];
        if (!c->used || c->parent != t || c->accepted)
            continue;
        if (c->state != T_CLOSED)
            send_reset_tcb(c);
        release(c);
    }
    t->state = T_CLOSED;
}

void tcp_close(struct tcb *t)
{
    t->orphan = true;
    switch (t->state) {
    case T_LISTEN:
        close_listener(t);
        release(t);
        break;
    case T_ESTABLISHED:
    case T_CLOSE_WAIT:
        t->fin_pending = true;
        t->deadline = time_ms() + FIN_WAIT2_MS + 60000;
        output(t);
        break;
    case T_SYN_SENT:
    case T_SYN_RCVD:
        become_closed(t, 0);
        break;
    case T_CLOSED:
        release(t);
        break;
    default:
        break; /* closing already: the TCB lingers until the handshake ends */
    }
}

int tcp_shutdown(struct tcb *t, int how)
{
    if (t->state == T_LISTEN || t->state == T_CLOSED || t->state == T_SYN_SENT)
        return t->state == T_LISTEN ? 0 : AE_NOTCONN;
    if (how == 0 || how == 2) {
        t->shut_rd = true;
        net_wake(t);
    }
    if ((how == 1 || how == 2) && (t->state == T_ESTABLISHED || t->state == T_CLOSE_WAIT)) {
        t->fin_pending = true;
        output(t);
    }
    return 0;
}

/* ---- input --------------------------------------------------------------------- */

static void send_reset(const struct netaddr *src, const struct netaddr *dst, uint16_t sport, uint16_t dport,
                       uint32_t seq, uint32_t ack, bool has_ack)
{
    struct tcb tmp;
    memset(&tmp, 0, sizeof tmp);
    tmp.laddr = *dst;
    tmp.raddr = *src;
    tmp.lport = dport;
    tmp.rport = sport;
    tmp.rcv_nxt = ack;
    xmit(&tmp, has_ack ? seq : 0, (uint8_t)(F_RST | (has_ack ? 0 : F_ACK)), 0);
}

static void deliver_fin(struct tcb *t)
{
    t->rcv_nxt++;
    t->rx_fin = true;
    t->ooo_fin = false;
    if (t->state == T_ESTABLISHED || t->state == T_SYN_RCVD)
        t->state = T_CLOSE_WAIT;
    else if (t->state == T_FIN_WAIT_1)
        t->state = T_CLOSING;
    else if (t->state == T_FIN_WAIT_2) {
        t->state = T_TIME_WAIT;
        t->deadline = time_ms() + TIME_WAIT_MS;
    }
}

/* Stores segment data (already trimmed to [rcv_nxt, window)). */
static void receive_data(struct tcb *t, uint32_t seq, const uint8_t *data, uint32_t len, bool fin)
{
    bool filled_hole = false;
    if (len) {
        uint32_t off = seq - t->rcv_nxt; /* bytes past the in-order end */
        uint32_t room = rcv_space(t);
        if (off >= room)
            return;
        uint32_t n = MIN(len, room - off);
        uint32_t pos = (t->rhead + t->rlen + off) % TCP_RBUF;
        uint32_t first = MIN(n, TCP_RBUF - pos);
        memcpy(t->rbuf + pos, data, first);
        if (n > first)
            memcpy(t->rbuf, data + first, n - first);
        if (n < len)
            fin = false; /* the FIN lies beyond what we kept */
        len = n;
        t->bytes_rcvd += n;
        if (off == 0) {
            t->rlen += n;
            t->rcv_nxt += n;
            filled_hole = t->ooo.n != 0;
            /* pull in out-of-order data that is now contiguous */
            uint32_t nxt = seqlist_take_front(&t->ooo, t->rcv_nxt);
            while (nxt != t->rcv_nxt) {
                t->rlen += nxt - t->rcv_nxt;
                t->rcv_nxt = nxt;
                nxt = seqlist_take_front(&t->ooo, t->rcv_nxt);
            }
            seqlist_trim(&t->ooo, t->rcv_nxt);
        } else {
            seqlist_add(&t->ooo, t->rcv_nxt, seq, seq + n);
            t->ooo_segs++;
            if (fin) {
                t->ooo_fin = true;
                t->ooo_fin_seq = seq + n;
            }
            send_ack(t); /* immediate duplicate ACK with SACK blocks */
            net_wake(t);
            return;
        }
    } else if (seq != t->rcv_nxt) {
        return;
    }
    if (fin)
        deliver_fin(t);
    else if (t->ooo_fin && t->ooo_fin_seq == t->rcv_nxt)
        deliver_fin(t);
    if (fin || filled_hole || t->rx_fin) {
        send_ack(t);
    } else {
        /* delayed ACK: every second full segment, else at the end of the
         * receive batch (tcp_timers) */
        if (++t->unacked_segs >= 2)
            send_ack(t);
        else
            t->ack_pending = true;
    }
    net_wake(t);
}

static void passive_open(struct tcb *l, const struct netaddr *src, const struct netaddr *dst, uint16_t sport,
                         uint16_t dport, uint32_t seq, uint32_t window, const struct tcp_opts *o)
{
    syns_received++;
    int queued = 0;
    for (int i = 0; i < TCP_MAX; i++)
        if (tcbs[i].used && tcbs[i].parent == l && !tcbs[i].accepted)
            queued++;
    if (queued >= l->backlog) {
        listen_drops++;
        return; /* the peer retransmits its SYN */
    }
    struct tcb *c = tcp_open();
    if (!c) {
        listen_drops++;
        return;
    }
    if (!alloc_bufs(c)) {
        release(c);
        listen_drops++;
        return;
    }
    c->parent = l;
    c->laddr = *dst;
    c->raddr = *src;
    c->lport = dport;
    c->rport = sport;
    c->bound = true;
    c->v4only = l->v4only;
    c->v6only = l->v6only;
    init_conn(c);
    c->irs = seq;
    c->rcv_nxt = seq + 1;
    apply_syn_opts(c, o, true);
    c->snd_wnd = window; /* never scaled in a SYN */
    c->snd_wl1 = seq;
    c->state = T_SYN_RCVD;
    c->accept_seq = accept_counter++;
    c->timed_at = time_ms();
    xmit(c, c->iss, F_SYN | F_ACK, 0);
    c->cc.recover = c->iss;
    arm_rto(c);
}

static void rtt_sample(struct tcb *t, uint32_t ack)
{
    if (t->timing && seq_gt(ack, t->timed_seq)) {
        rto_sample(&t->rtt, (uint32_t)(time_ms() - t->timed_at));
        t->timing = false;
    }
}

static bool fin_acked(const struct tcb *t, uint32_t ack) { return t->fin_sent && ack == t->snd_max; }

static void process_ack(struct tcb *t, uint32_t ack, uint32_t window, const struct tcp_opts *o, uint32_t seq,
                        uint32_t dlen, uint8_t flags)
{
    if (seq_gt(ack, t->snd_max)) {
        send_ack(t); /* acknowledges something not yet sent */
        return;
    }
    /* SACK scoreboard */
    if (t->sack_ok)
        for (int i = 0; i < o->nsack; i++) {
            uint32_t l = o->sack[i].l, r = o->sack[i].r;
            if (seq_lt(l, r) && seq_ge(l, ack) && seq_le(r, t->snd_max))
                seqlist_add(&t->sacked, t->snd_una, l, r);
        }
    uint32_t swnd = window << t->snd_ws;
    bool window_changed = false;
    if (seq_lt(t->snd_wl1, seq) || (t->snd_wl1 == seq && seq_le(t->snd_wl2, ack))) {
        window_changed = swnd != t->snd_wnd;
        t->snd_wnd = swnd;
        t->snd_wl1 = seq;
        t->snd_wl2 = ack;
    }
    if (seq_gt(ack, t->snd_una)) {
        uint32_t acked = ack - t->snd_una;
        bool fa = fin_acked(t, ack);
        uint32_t data_acked = MIN(fa ? acked - 1 : acked, t->slen);
        t->shead = (t->shead + data_acked) % TCP_SBUF;
        t->slen -= data_acked;
        t->snd_una = ack;
        t->bytes_acked += data_acked;
        if (seq_lt(t->snd_nxt, t->snd_una))
            t->snd_nxt = t->snd_una;
        seqlist_trim(&t->sacked, t->snd_una);
        rtt_sample(t, ack);
        t->retries = 0;
        t->rtt.rto = rto_base(&t->rtt);
        if (t->cc.in_recovery) {
            bool done = cc_recovery_ack(&t->cc, ack, acked, flight(t));
            if (!done && !t->sack_ok) {
                /* NewReno partial ACK: retransmit the next unacknowledged segment */
                uint32_t n = MIN((uint32_t)t->mss, t->slen);
                if (n && xmit(t, t->snd_una, F_ACK, n) == 0)
                    t->retransmits++;
            }
            if (done)
                seqlist_clear(&t->sacked);
        } else {
            cc_on_ack(&t->cc, data_acked ? data_acked : acked);
        }
        t->rto_at = t->snd_una == t->snd_max ? 0 : time_ms() + t->rtt.rto;
        if (fa) {
            if (t->state == T_FIN_WAIT_1)
                t->state = T_FIN_WAIT_2;
            else if (t->state == T_CLOSING) {
                t->state = T_TIME_WAIT;
                t->deadline = time_ms() + TIME_WAIT_MS;
            } else if (t->state == T_LAST_ACK) {
                become_closed(t, 0);
                return;
            }
        }
        net_wake(t);
        return;
    }
    /* Duplicate ACK (RFC 5681 2): nothing new acknowledged, no data, no
     * window change, data outstanding. */
    if (ack == t->snd_una && dlen == 0 && !(flags & (F_SYN | F_FIN)) && !window_changed && t->snd_max != t->snd_una) {
        t->cc.dupacks++;
        bool lost = t->cc.dupacks >= DUPACK_THRESH ||
                    (t->sack_ok && seqlist_bytes(&t->sacked) > (uint32_t)DUPACK_THRESH * t->mss);
        if (!t->cc.in_recovery && lost && seq_gt(t->snd_una, t->cc.recover - 1) /* RFC 6582 4.1 */) {
            cc_enter_recovery(&t->cc, flight(t), t->snd_max);
            if (t->sack_ok)
                t->cc.cwnd = t->cc.ssthresh; /* RFC 6675: the pipe governs sending */
            t->timing = false;
            t->rexmit_high = t->snd_una;
            uint32_t n = MIN((uint32_t)t->mss, t->slen);
            if (n && xmit(t, t->snd_una, F_ACK, n) == 0) {
                t->retransmits++;
                t->rexmit_high = t->snd_una + n;
            }
            t->rto_at = time_ms() + t->rtt.rto;
        } else if (t->cc.in_recovery && !t->sack_ok) {
            t->cc.cwnd += t->mss; /* NewReno window inflation */
        }
    }
}

void tcp_input2(const struct netaddr *src, const struct netaddr *dst, const uint8_t *seg, size_t len)
{
    if (len < 20 || net_l4_checksum(src, dst, IP_PROTO_TCP, seg, len) != 0)
        return;
    uint16_t sport = (uint16_t)(seg[0] << 8 | seg[1]), dport = (uint16_t)(seg[2] << 8 | seg[3]);
    uint32_t seq, ack;
    memcpy(&seq, seg + 4, 4);
    memcpy(&ack, seg + 8, 4);
    seq = ntohl(seq);
    ack = ntohl(ack);
    uint32_t hl = (uint32_t)(seg[12] >> 4) * 4;
    uint8_t flags = seg[13];
    uint32_t window = (uint32_t)seg[14] << 8 | seg[15];
    if (hl < 20 || hl > len)
        return;
    struct tcp_opts o;
    if (tcp_parse_opts(seg + 20, hl - 20, &o))
        return; /* malformed options: drop the segment */
    const uint8_t *data = seg + hl;
    uint32_t dlen = (uint32_t)(len - hl);

    struct tcb *t = NULL;
    for (int i = 0; i < TCP_MAX && !t; i++) {
        struct tcb *c = &tcbs[i];
        if (c->used && c->state != T_CLOSED && c->state != T_LISTEN && c->lport == dport && c->rport == sport &&
            netaddr_eq(&c->raddr, src) && netaddr_eq(&c->laddr, dst))
            t = c;
    }
    if (!t) {
        bool v4 = netaddr_is_v4(src);
        for (int i = 0; i < TCP_MAX && !t; i++) {
            struct tcb *l = &tcbs[i];
            if (!l->used || l->state != T_LISTEN || l->lport != dport)
                continue;
            if ((l->v4only && !v4) || (l->v6only && v4))
                continue;
            if (!netaddr_is_any(&l->laddr) && !netaddr_eq(&l->laddr, dst))
                continue;
            t = l;
        }
        if (t) {
            if (flags & F_RST)
                return;
            if (flags & F_ACK) {
                send_reset(src, dst, sport, dport, ack, 0, true);
                return;
            }
            if (flags & F_SYN)
                passive_open(t, src, dst, sport, dport, seq, window, &o);
            return;
        }
        if (!(flags & F_RST)) /* no listener / connection: refuse */
            send_reset(src, dst, sport, dport, ack,
                       seq + dlen + ((flags & F_SYN) ? 1 : 0) + ((flags & F_FIN) ? 1 : 0), (flags & F_ACK) != 0);
        return;
    }

    if (t->state == T_SYN_SENT) {
        if ((flags & F_ACK) && ack != t->iss + 1) {
            if (!(flags & F_RST))
                send_reset(src, dst, sport, dport, ack, 0, true);
            return;
        }
        if (flags & F_RST) {
            if (flags & F_ACK)
                become_closed(t, AE_CONNREFUSED);
            return;
        }
        if ((flags & F_SYN) && (flags & F_ACK)) {
            t->irs = seq;
            t->rcv_nxt = seq + 1;
            t->snd_una = ack;
            if (seq_lt(t->snd_nxt, ack))
                t->snd_nxt = ack;
            apply_syn_opts(t, &o, true);
            t->snd_wnd = window; /* not scaled in a SYN */
            t->snd_wl1 = seq;
            t->snd_wl2 = ack;
            if (t->retries == 0)
                rto_sample(&t->rtt, (uint32_t)(time_ms() - t->timed_at));
            t->retries = 0;
            t->rtt.rto = rto_base(&t->rtt);
            t->rto_at = 0;
            cc_init(&t->cc, t->mss);
            t->cc.recover = t->iss;
            t->state = T_ESTABLISHED;
            send_ack(t);
            net_wake(t);
            if (dlen || (flags & F_FIN))
                receive_data(t, seq + 1, data, dlen, (flags & F_FIN) != 0);
        }
        return;
    }

    uint32_t rwnd = rcv_space(t);
    /* RST (RFC 5961 3.2): exact match resets, in-window gets a challenge ACK */
    if (flags & F_RST) {
        if (seq == t->rcv_nxt) {
            if (t->state == T_SYN_RCVD && t->parent && !t->accepted)
                release(t); /* the peer gave up before we were accepted */
            else
                become_closed(t, t->state == T_SYN_RCVD ? AE_CONNREFUSED : AE_CONNRESET);
        } else if (seq_gt(seq, t->rcv_nxt) && seq_lt(seq, t->rcv_nxt + MAX(rwnd, 1u))) {
            send_ack(t);
        }
        return;
    }
    if (t->state == T_SYN_RCVD) {
        if (flags & F_SYN) {
            if (seq + 1 == t->rcv_nxt)
                xmit(t, t->iss, F_SYN | F_ACK, 0); /* our SYN-ACK was lost */
            return;
        }
        if (!(flags & F_ACK))
            return;
        if (ack != t->iss + 1) {
            send_reset(src, dst, sport, dport, ack, 0, true);
            return;
        }
        t->snd_una = ack;
        t->snd_wnd = window << t->snd_ws;
        t->snd_wl1 = seq;
        t->snd_wl2 = ack;
        if (t->retries == 0)
            rto_sample(&t->rtt, (uint32_t)(time_ms() - t->timed_at));
        t->retries = 0;
        t->rtt.rto = rto_base(&t->rtt);
        t->rto_at = 0;
        cc_init(&t->cc, t->mss);
        t->cc.recover = t->iss;
        t->state = T_ESTABLISHED;
        if (t->parent)
            net_wake(t->parent);
        net_wake(t);
        /* fall through: the ACK may carry data */
    } else if (flags & F_SYN) {
        send_ack(t); /* RFC 5961 4: challenge ACK */
        return;
    }
    if (t->state == T_TIME_WAIT) {
        if (flags & F_FIN) {
            send_ack(t);
            t->deadline = time_ms() + TIME_WAIT_MS;
        }
        return;
    }
    /* Sequence check (RFC 9293 3.10.7.4): drop what lies entirely outside
     * the window, after acknowledging. */
    uint32_t seg_end = seq + dlen + ((flags & F_FIN) ? 1 : 0);
    bool acceptable;
    if (dlen == 0 && !(flags & F_FIN))
        acceptable = rwnd == 0 ? seq == t->rcv_nxt : (seq_ge(seq, t->rcv_nxt) && seq_lt(seq, t->rcv_nxt + rwnd)) ||
                                                         seq == t->rcv_nxt;
    else
        acceptable = seq_gt(seg_end, t->rcv_nxt) && seq_lt(seq, t->rcv_nxt + MAX(rwnd, 1u));
    if (!acceptable) {
        /* Old duplicates and out-of-window data: re-acknowledge. Pure ACKs
         * slightly behind rcv_nxt still carry a valid acknowledgment. */
        if (dlen == 0 && !(flags & F_FIN) && (flags & F_ACK) && seq_le(seq, t->rcv_nxt)) {
            process_ack(t, ack, window, &o, seq, dlen, flags);
            if (t->used && t->state != T_CLOSED)
                output(t);
        } else {
            send_ack(t);
        }
        return;
    }
    if (!(flags & F_ACK))
        return;
    process_ack(t, ack, window, &o, seq, dlen, flags);
    if (!t->used || t->state == T_CLOSED)
        return;
    if ((dlen || (flags & F_FIN)) && !t->rx_fin && t->state != T_CLOSE_WAIT && t->state != T_CLOSING &&
        t->state != T_LAST_ACK) {
        /* trim what we already have */
        if (seq_lt(seq, t->rcv_nxt)) {
            uint32_t skip = t->rcv_nxt - seq;
            if (skip >= dlen) {
                data += dlen;
                skip -= dlen;
                dlen = 0;
                seq = t->rcv_nxt;
                if (skip) /* only the FIN would have been before rcv_nxt: duplicate */
                    flags &= (uint8_t)~F_FIN;
            } else {
                data += skip;
                dlen -= skip;
                seq = t->rcv_nxt;
            }
        }
        receive_data(t, seq, data, dlen, (flags & F_FIN) != 0);
    } else if (dlen) {
        send_ack(t); /* data after the peer's FIN: just acknowledge */
    }
    output(t);
}

/* ---- timers ---------------------------------------------------------------------- */

static void retransmit_timeout(struct tcb *t, uint64_t now)
{
    int limit = (t->state == T_SYN_SENT || t->state == T_SYN_RCVD) ? MAX_SYN_RETRIES : MAX_RETRIES;
    if (++t->retries > limit) {
        char ip[NETADDR_STRLEN];
        netaddr_format(&t->raddr, ip, sizeof ip);
        klog("tcp: connection to %s port %u timed out after %d retransmissions", ip, t->rport, limit);
        if (t->state == T_SYN_RCVD && t->parent && !t->accepted)
            release(t);
        else
            become_closed(t, AE_TIMEDOUT);
        return;
    }
    t->retransmits++;
    rto_backoff(&t->rtt);
    t->rto_at = now + t->rtt.rto;
    t->timing = false; /* Karn: no samples from retransmitted data */
    if (t->state == T_SYN_SENT) {
        xmit(t, t->iss, F_SYN, 0);
        return;
    }
    if (t->state == T_SYN_RCVD) {
        xmit(t, t->iss, F_SYN | F_ACK, 0);
        return;
    }
    cc_on_timeout(&t->cc, flight(t));
    t->cc.recover = t->snd_max; /* RFC 6582 4.1: no fast retransmit for these */
    seqlist_clear(&t->sacked);    /* RFC 2018 8: forget SACK information */
    t->rexmit_high = t->snd_una;
    /* Go back to the oldest unacknowledged byte and resend. */
    t->snd_nxt = t->snd_una;
    if (t->fin_sent) {
        t->fin_sent = false;
        if (t->state == T_FIN_WAIT_1)
            t->state = T_ESTABLISHED;
        else if (t->state == T_LAST_ACK)
            t->state = T_CLOSE_WAIT;
        else if (t->state == T_CLOSING)
            t->state = T_CLOSE_WAIT; /* peer's FIN already received */
    }
    uint64_t saved = t->rto_at;
    t->rto_at = 0;
    if (t->slen && t->snd_wnd == 0) {
        /* zero window: a one-byte probe (the persist timer) */
        if (xmit(t, t->snd_una, F_ACK, 1) == 0) {
            t->snd_nxt = t->snd_una + 1;
            if (seq_gt(t->snd_nxt, t->snd_max))
                t->snd_max = t->snd_nxt;
        }
    } else {
        output(t);
    }
    t->rto_at = saved;
}

void tcp_timers(uint64_t now)
{
    for (int i = 0; i < TCP_MAX; i++) {
        struct tcb *t = &tcbs[i];
        if (!t->used)
            continue;
        if (t->ack_pending && synchronized(t))
            send_ack(t);
        if (t->state == T_TIME_WAIT && now >= t->deadline) {
            become_closed(t, 0);
            continue;
        }
        if (t->state == T_FIN_WAIT_2 && t->orphan && !t->deadline)
            t->deadline = now + FIN_WAIT2_MS;
        if (t->orphan && t->deadline && now >= t->deadline && t->state != T_CLOSED) {
            become_closed(t, AE_TIMEDOUT); /* peer never finished closing */
            continue;
        }
        if (t->rto_at && now >= t->rto_at) {
            retransmit_timeout(t, now);
            continue;
        }
        /* data waiting for the NIC or for a window */
        if (t->sbuf && t->state != T_LISTEN && seq_lt(t->snd_nxt, t->snd_una + t->slen))
            output(t);
        else if (t->fin_pending && !t->fin_sent)
            output(t);
    }
}

#ifdef AURORA_FUZZ
/* 1.5 host fuzzer (tools/fuzz/harness/fuzz_net6_rx.c): forget every TCB. */
void tcp_fuzz_reset(void);
void tcp_fuzz_reset(void)
{
    for (int i = 0; i < TCP_MAX; i++)
        if (tcbs[i].used)
            release(&tcbs[i]);
    memset(tcbs, 0, sizeof tcbs);
}
#endif
