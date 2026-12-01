/* 1.5: TCP pieces (kernel/net/tcp_opt.c): option parsing and building,
 * SACK blocks, sequence-range lists across the 2^32 wrap, the RFC 6298
 * estimator and the NewReno window rules. */
#include "harness.h"
#include "net/tcp_opt.h"
#include "lib.h"
#include <stdlib.h>

const char *t_suite = "tcpopt";

TEST(options)
{
    uint8_t b[40];
    size_t n = tcp_build_syn_opts(b, 1460, 3, true);
    CHECK_EQ(n, 12);
    CHECK_EQ(n % 4, 0);
    struct tcp_opts o;
    CHECK_EQ(tcp_parse_opts(b, n, &o), 0);
    CHECK(o.has_mss && o.mss == 1460 && o.has_ws && o.ws == 3 && o.sack_ok && !o.has_ts);
    n = tcp_build_syn_opts(b, 1440, -1, false);
    CHECK_EQ(n, 4);
    CHECK_EQ(tcp_parse_opts(b, n, &o), 0);
    CHECK(o.has_mss && !o.has_ws && !o.sack_ok);
    /* Linux-style SYN: MSS, SACK_OK, TS, NOP, WS 7 */
    static const uint8_t lin[] = { 2, 4, 0x05, 0xb4, 4, 2, 8, 10, 0, 0, 0, 1, 0, 0, 0, 0, 1, 3, 3, 7 };
    CHECK_EQ(tcp_parse_opts(lin, sizeof lin, &o), 0);
    CHECK(o.mss == 1460 && o.sack_ok && o.has_ts && o.tsval == 1 && o.ws == 7);
    /* window scale above 14 is clamped (RFC 7323 2.3) */
    static const uint8_t ws15[] = { 3, 3, 15, 0 };
    CHECK_EQ(tcp_parse_opts(ws15, sizeof ws15, &o), 0);
    CHECK_EQ(o.ws, 14);
    /* EOL stops parsing; garbage after it is ignored */
    static const uint8_t eol[] = { 1, 0, 0xFF, 0xFF };
    CHECK_EQ(tcp_parse_opts(eol, sizeof eol, &o), 0);
    /* malformed: zero/one length, overruns, wrong fixed lengths */
    static const uint8_t m1[] = { 2, 0, 0, 0 }, m2[] = { 2, 1, 0, 0 }, m3[] = { 2, 4, 5 }, m4[] = { 3, 4, 1, 1 },
                         m5[] = { 5, 9, 0, 0, 0, 0, 0, 0, 0 }, m6[] = { 8, 9, 0, 0, 0, 0, 0, 0, 0 }, m7[] = { 4, 3, 0 },
                         m8[] = { 9 };
    CHECK_EQ(tcp_parse_opts(m1, sizeof m1, &o), -1);
    CHECK_EQ(tcp_parse_opts(m2, sizeof m2, &o), -1);
    CHECK_EQ(tcp_parse_opts(m3, sizeof m3, &o), -1);
    CHECK_EQ(tcp_parse_opts(m4, sizeof m4, &o), -1);
    CHECK_EQ(tcp_parse_opts(m5, sizeof m5, &o), -1);
    CHECK_EQ(tcp_parse_opts(m6, sizeof m6, &o), -1);
    CHECK_EQ(tcp_parse_opts(m7, sizeof m7, &o), -1);
    CHECK_EQ(tcp_parse_opts(m8, sizeof m8, &o), -1);
    /* unknown options are skipped */
    static const uint8_t unk[] = { 30, 4, 1, 2, 2, 4, 0x02, 0x18 };
    CHECK_EQ(tcp_parse_opts(unk, sizeof unk, &o), 0);
    CHECK_EQ(o.mss, 536);
    /* SACK blocks */
    struct sack_block blk[4] = { { 100, 200 }, { 300, 400 }, { 0xFFFFFF00u, 0x10 }, { 5, 6 } };
    n = tcp_build_sack_opt(b, sizeof b, blk, 4);
    CHECK_EQ(n, 36);
    CHECK_EQ(tcp_parse_opts(b, n, &o), 0);
    CHECK_EQ(o.nsack, 4);
    CHECK(o.sack[2].l == 0xFFFFFF00u && o.sack[2].r == 0x10);
    CHECK_EQ(tcp_build_sack_opt(b, 20, blk, 4), 20); /* room for 2 blocks only */
    CHECK_EQ(tcp_build_sack_opt(b, sizeof b, blk, 0), 0);
    CHECK_EQ(tcp_build_sack_opt(b, 8, blk, 1), 0);
}

TEST(seqlists)
{
    struct seqlist s;
    seqlist_clear(&s);
    uint32_t base = 0xFFFFF000u; /* across the wrap */
    seqlist_add(&s, base, base + 3000, base + 4000);
    seqlist_add(&s, base, base + 1000, base + 2000);
    seqlist_add(&s, base, base + 5000, base + 6000);
    CHECK_EQ(s.n, 3);
    CHECK_EQ(s.r[0].l, base + 1000);
    CHECK_EQ(s.r[2].r, base + 6000);
    CHECK_EQ(seqlist_bytes(&s), 3000);
    /* adjacent and overlapping merges */
    seqlist_add(&s, base, base + 2000, base + 3000);
    CHECK_EQ(s.n, 2);
    CHECK_EQ(s.r[0].l, base + 1000);
    CHECK_EQ(s.r[0].r, base + 4000);
    seqlist_add(&s, base, base + 3500, base + 5500);
    CHECK_EQ(s.n, 1);
    CHECK_EQ(s.r[0].r, base + 6000);
    CHECK(seqlist_contains(&s, base, base + 1000) && !seqlist_contains(&s, base, base + 6000));
    CHECK(!seqlist_contains(&s, base, base + 999));
    /* below base is cut away */
    seqlist_add(&s, base, base - 100, base + 50);
    CHECK_EQ(s.r[0].l, base);
    CHECK_EQ(s.r[0].r, base + 50);
    /* empty or inverted blocks are ignored */
    int before = s.n;
    seqlist_add(&s, base, base + 10, base + 10);
    seqlist_add(&s, base, base + 20, base + 10);
    CHECK_EQ(s.n, before);
    /* holes */
    CHECK_EQ(seqlist_next_hole(&s, base, base, base + 7000), base + 50);
    CHECK_EQ(seqlist_next_hole(&s, base, base + 60, base + 7000), base + 60);
    CHECK_EQ(seqlist_next_hole(&s, base, base + 1000, base + 7000), base + 6000);
    CHECK_EQ(seqlist_high(&s, base), base + 6000);
    /* take_front advances an in-order point */
    CHECK_EQ(seqlist_take_front(&s, base), base + 50);
    CHECK_EQ(s.n, 1);
    CHECK_EQ(seqlist_take_front(&s, base + 50), base + 50); /* gap: nothing */
    seqlist_trim(&s, base + 2000);
    CHECK_EQ(s.r[0].l, base + 2000);
    seqlist_trim(&s, base + 7000);
    CHECK_EQ(s.n, 0);
    /* SACK order: the newest block first */
    seqlist_clear(&s);
    seqlist_add(&s, 0, 1000, 1100);
    seqlist_add(&s, 0, 3000, 3100);
    seqlist_add(&s, 0, 2000, 2100);
    struct sack_block out[4];
    int n = seqlist_sack_blocks(&s, out, 4);
    CHECK_EQ(n, 3);
    CHECK_EQ(out[0].l, 2000);
    seqlist_add(&s, 0, 1100, 1200); /* extends the first block: it becomes the newest */
    n = seqlist_sack_blocks(&s, out, 2);
    CHECK_EQ(n, 2);
    CHECK(out[0].l == 1000 && out[0].r == 1200);
    /* overflow keeps the newest and drops the furthest */
    seqlist_clear(&s);
    for (uint32_t i = 0; i < SEQLIST_MAX + 4; i++)
        seqlist_add(&s, 0, 100 * i + 10, 100 * i + 20);
    CHECK_EQ(s.n, SEQLIST_MAX);
    seqlist_add(&s, 0, 5, 6);
    CHECK_EQ(s.n, SEQLIST_MAX);
    CHECK_EQ(s.r[0].l, 5);
    /* random model check: a bitmap over 4096 sequence numbers */
    srand(7);
    for (int round = 0; round < 500; round++) {
        uint8_t bits[4096] = { 0 };
        seqlist_clear(&s);
        uint32_t b0 = (uint32_t)rand() * 2654435761u;
        int k = rand() % 12;
        for (int i = 0; i < k; i++) {
            uint32_t l = (uint32_t)(rand() % 4000), len = 1 + (uint32_t)(rand() % 90);
            seqlist_add(&s, b0, b0 + l, b0 + l + len);
            for (uint32_t x = l; x < l + len; x++)
                bits[x] = 1;
        }
        uint32_t cnt = 0;
        for (int x = 0; x < 4096; x++)
            cnt += bits[x];
        CHECK_EQ(seqlist_bytes(&s), cnt);
        for (int t = 0; t < 40; t++) {
            uint32_t x = (uint32_t)(rand() % 4096);
            CHECK_EQ(seqlist_contains(&s, b0, b0 + x), bits[x]);
        }
        for (int i = 1; i < s.n; i++)
            CHECK(seq_lt(s.r[i - 1].r, s.r[i].l)); /* sorted, disjoint, not adjacent */
    }
}

TEST(rto)
{
    struct rto_est e;
    rto_init(&e);
    CHECK_EQ(e.rto, 1000);
    CHECK_EQ(rto_base(&e), 1000);
    rto_sample(&e, 100);
    /* SRTT 100, RTTVAR 50: RTO = 100 + 4*50 = 300 -> clamped to 1 s */
    CHECK_EQ(e.srtt8 / 8, 100);
    CHECK_EQ(e.rttvar4 / 4, 50);
    CHECK_EQ(e.rto, 1000);
    rto_sample(&e, 3000);
    /* RTTVAR = 3/4*50 + 1/4*2900 = 762.5; SRTT = 7/8*100 + 3000/8 = 462.5 */
    CHECK(e.rttvar4 / 4 >= 762 && e.rttvar4 / 4 <= 763);
    CHECK(e.srtt8 / 8 >= 462 && e.srtt8 / 8 <= 463);
    CHECK(e.rto >= 462 + 4 * 762 && e.rto <= 463 + 4 * 763);
    /* steady samples converge */
    for (int i = 0; i < 200; i++)
        rto_sample(&e, 2000);
    CHECK(e.srtt8 / 8 >= 1995 && e.srtt8 / 8 <= 2000);
    CHECK(e.rto >= 2000 && e.rto <= 2100);
    rto_backoff(&e);
    CHECK(e.rto >= 4000);
    for (int i = 0; i < 10; i++)
        rto_backoff(&e);
    CHECK_EQ(e.rto, RTO_MAX_MS);
    CHECK_EQ(rto_base(&e) <= 2100, 1);
    rto_init(&e);
    rto_sample(&e, 0); /* 0 ms counts as 1 */
    CHECK(e.have_sample && e.rto == 1000);
}

TEST(newreno)
{
    struct cc_state c;
    cc_init(&c, 1460);
    CHECK_EQ(c.cwnd, 14600); /* RFC 6928: 10 segments, at most 14600 bytes */
    cc_init(&c, 536);
    CHECK_EQ(c.cwnd, 5360);
    cc_init(&c, 9000);
    CHECK_EQ(c.cwnd, 18000); /* 2 * MSS when that is more than 14600 */
    cc_init(&c, 1000);
    /* slow start: at most 2 MSS per ACK (byte counting, L = 2) */
    cc_on_ack(&c, 5000);
    CHECK_EQ(c.cwnd, 12000);
    cc_on_ack(&c, 500);
    CHECK_EQ(c.cwnd, 12500);
    /* fast recovery */
    cc_enter_recovery(&c, 20000, 123456);
    CHECK_EQ(c.ssthresh, 10000);
    CHECK_EQ(c.cwnd, 13000);
    CHECK(c.in_recovery);
    /* a partial ACK deflates by the amount acked and adds one MSS back */
    CHECK(!cc_recovery_ack(&c, 120000, 2000, 18000));
    CHECK_EQ(c.cwnd, 12000);
    /* full ACK: cwnd = min(ssthresh, flight + MSS) */
    CHECK(cc_recovery_ack(&c, 123456, 4000, 3000));
    CHECK_EQ(c.cwnd, 4000);
    CHECK(!c.in_recovery);
    /* congestion avoidance: about one MSS per window */
    c.cwnd = c.ssthresh = 10000;
    for (int i = 0; i < 10; i++)
        cc_on_ack(&c, 1000);
    CHECK(c.cwnd >= 10900 && c.cwnd <= 11000);
    /* timeout */
    cc_on_timeout(&c, 50000);
    CHECK_EQ(c.cwnd, 1000);
    CHECK_EQ(c.ssthresh, 25000);
    cc_on_timeout(&c, 500);
    CHECK_EQ(c.ssthresh, 2000); /* never below 2 MSS */
    CHECK_EQ(c.timeouts, 2);
}

void run_tests(void)
{
    RUN(options);
    RUN(seqlists);
    RUN(rto);
    RUN(newreno);
}
