/* 1.5: the packet filter (kernel/net/pf.c): pf.conf parsing and its
 * errors, rule matching (last match, quick, families, prefixes, ports),
 * the state table (TCP, UDP, ICMP echo; both directions; expiry; table
 * full) and the implicit passes. */
/* pf.h (via aurora_abi.h) first: the host stdio.h of llvm-mingw defines a
 * SYS_OPEN macro that would clash with the ABI enum. */
#include "net/pf.h"
#include "harness.h"
#include "net/proto.h"
#include "lib.h"

const char *t_suite = "pf";

static struct pf P;
static struct aurora_pf_rule R[PF_MAX_RULES];

static int load(const char *text)
{
    bool def;
    int line;
    char err[128];
    int n = pf_parse(text, R, PF_MAX_RULES, &def, &line, err, sizeof err);
    if (n < 0)
        return -1000 - line;
    pf_init(&P);
    CHECK_EQ(pf_load(&P, R, n, def), 0);
    P.enabled = true;
    return n;
}

static struct pf_pkt pkt(int dir, const char *src, const char *dst, uint8_t proto, uint16_t sp, uint16_t dp,
                         uint8_t flags)
{
    struct pf_pkt p;
    memset(&p, 0, sizeof p);
    p.dir = (uint8_t)dir;
    CHECK(netaddr_parse(src, &p.src));
    CHECK(netaddr_parse(dst, &p.dst));
    p.af = netaddr_is_v4(&p.src) ? 4 : 6;
    p.proto = proto;
    p.sport = sp;
    p.dport = dp;
    p.tcp_flags = flags;
    return p;
}

#define SYN 0x02
#define ACK 0x10
#define FIN 0x01
#define RST 0x04

TEST(parsing)
{
    bool def;
    int line;
    char err[128];
    CHECK_EQ(pf_parse("# nothing\n\n", R, PF_MAX_RULES, &def, &line, err, sizeof err), 0);
    CHECK(!def);
    int n = pf_parse("set default block\npass out all keep state\nblock in quick inet proto tcp from 10.0.0.0/8 "
                     "port 1000:2000 to any port 22 # comment\npass in inet6 proto udp to fe80::/10 port 53 no state\n",
                     R, PF_MAX_RULES, &def, &line, err, sizeof err);
    CHECK_EQ(n, 3);
    CHECK(def);
    CHECK(R[0].action == 0 && R[0].dir == 2 && R[0].keep_state == 1 && R[0].src_len == 0);
    CHECK(R[1].action == 1 && R[1].quick && R[1].af == 4 && R[1].proto == 6 && R[1].src_len == 104);
    CHECK(R[1].sport_lo == 1000 && R[1].sport_hi == 2000 && R[1].dport_lo == 22 && R[1].dport_hi == 22);
    CHECK(R[2].af == 6 && R[2].dst_len == 10 && R[2].keep_state == 0 && R[2].dst[0] == 0xfe && R[2].dst[1] == 0x80);
    char buf[256];
    pf_format_rule(&R[1], buf, sizeof buf);
    CHECK_STR(buf, "block in quick inet proto tcp from 10.0.0.0/8 port 1000:2000 to any port 22");
    pf_format_rule(&R[2], buf, sizeof buf);
    CHECK_STR(buf, "pass in inet6 proto udp from any to fe80::/10 port 53 no state");
    /* host bits are cleared */
    CHECK_EQ(pf_parse("pass from 192.168.1.77/24\n", R, PF_MAX_RULES, &def, &line, err, sizeof err), 1);
    pf_format_rule(&R[0], buf, sizeof buf);
    CHECK_STR(buf, "pass inet from 192.168.1.0/24 to any keep state"); /* the address implies inet */
    static const struct { const char *text; int line; } bad[] = {
        { "pass in in\n", 1 },
        { "\n\nblock out proto tcp port 22\n", 3 },  /* port before from/to */
        { "pass proto udp to any port 0\n", 1 },
        { "pass proto udp to any port 70000\n", 1 },
        { "pass proto udp to any port 20:10\n", 1 },
        { "pass to any port 22\n", 1 },              /* port without tcp/udp */
        { "pass proto icmp6 from 10.0.0.1\n", 1 },
        { "pass inet from fe80::1\n", 1 },
        { "pass from 10.0.0.1 to fe80::1\n", 1 },
        { "pass from 10.0.0.1/33\n", 1 },
        { "pass from fe80::/129\n", 1 },
        { "block in keep state\n", 1 },
        { "pass keep\n", 1 },
        { "pass proto bogus\n", 1 },
        { "set default maybe\n", 1 },
        { "set default pass extra\n", 1 },
        { "frobnicate\n", 1 },
        { "pass from\n", 1 },
        { "pass all from any\n", 1 },
        { "pass inet inet6\n", 1 },
        { "pass from aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n", 1 },
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        line = 0;
        CHECK_EQ(pf_parse(bad[i].text, R, PF_MAX_RULES, &def, &line, err, sizeof err), -1);
        CHECK_EQ(line, bad[i].line);
        CHECK(err[0] != 0);
    }
    /* too many rules */
    static char many[PF_MAX_RULES * 12 + 64];
    many[0] = 0;
    for (int i = 0; i <= PF_MAX_RULES; i++)
        str_append(many, "pass all\n", sizeof many);
    CHECK_EQ(pf_parse(many, R, PF_MAX_RULES, &def, &line, err, sizeof err), -1);
    CHECK_EQ(line, PF_MAX_RULES + 1);
    /* the kernel re-validates binary rules */
    struct aurora_pf_rule r;
    memset(&r, 0, sizeof r);
    r.action = 2;
    CHECK_EQ(pf_validate_rule(&r), -1);
    r.action = 0;
    r.sport_lo = 5;
    r.sport_hi = 1;
    r.proto = 6;
    CHECK_EQ(pf_validate_rule(&r), -1);
    r.sport_lo = 0;
    r.sport_hi = 10;
    r.proto = 1;
    CHECK_EQ(pf_validate_rule(&r), -1);
    r.proto = 6;
    r.af = 4;
    r.src_len = 64;
    CHECK_EQ(pf_validate_rule(&r), -1);
    r.src_len = 129;
    r.af = 6;
    CHECK_EQ(pf_validate_rule(&r), -1);
    pf_init(&P);
    CHECK_EQ(pf_load(&P, &r, 1, false), -1);
    CHECK_EQ(pf_load(&P, R, PF_MAX_RULES + 1, false), -1);
}

TEST(matching)
{
    CHECK_EQ(load("block in proto tcp to any port 7002\n"), 1);
    struct pf_pkt p = pkt(PF_DIR_IN, "10.0.2.2", "10.0.2.15", 6, 50000, 7002, SYN);
    CHECK_EQ(pf_test(&P, &p, 0), PF_BLOCK);
    p.dport = 7001;
    CHECK_EQ(pf_test(&P, &p, 0), PF_PASS); /* default pass */
    p = pkt(PF_DIR_IN, "fec0::2", "fec0::15", 6, 50000, 7002, SYN);
    CHECK_EQ(pf_test(&P, &p, 0), PF_BLOCK); /* no family given: both */
    p = pkt(PF_DIR_OUT, "10.0.2.15", "10.0.2.2", 6, 7002, 50000, ACK);
    CHECK_EQ(pf_test(&P, &p, 0), PF_PASS);   /* direction */
    /* last match wins; quick stops */
    CHECK_EQ(load("block all\npass in proto tcp to any port 22\n"), 2);
    p = pkt(PF_DIR_IN, "1.2.3.4", "10.0.2.15", 6, 1, 22, SYN);
    CHECK_EQ(pf_test(&P, &p, 0), PF_PASS);
    p.dport = 23;
    CHECK_EQ(pf_test(&P, &p, 0), PF_BLOCK);
    CHECK_EQ(load("block quick from 1.2.3.0/24\npass all\n"), 2);
    p = pkt(PF_DIR_IN, "1.2.3.4", "10.0.2.15", 17, 1, 22, 0);
    CHECK_EQ(pf_test(&P, &p, 0), PF_BLOCK);
    p = pkt(PF_DIR_IN, "1.2.4.4", "10.0.2.15", 17, 1, 22, 0);
    CHECK_EQ(pf_test(&P, &p, 0), PF_PASS);
    /* inet6 only, prefix */
    CHECK_EQ(load("set default block\npass in inet6 from fe80::/10\n"), 1);
    p = pkt(PF_DIR_IN, "fe80::1", "fe80::2", 17, 1, 2, 0);
    CHECK_EQ(pf_test(&P, &p, 0), PF_PASS);
    p = pkt(PF_DIR_IN, "fec0::1", "fe80::2", 17, 1, 2, 0);
    CHECK_EQ(pf_test(&P, &p, 0), PF_BLOCK);
    p = pkt(PF_DIR_IN, "10.0.0.1", "10.0.2.15", 17, 1, 2, 0);
    CHECK_EQ(pf_test(&P, &p, 0), PF_BLOCK);
    /* port ranges */
    CHECK_EQ(load("set default block\npass in proto udp to any port 7000:7010\n"), 1);
    p = pkt(PF_DIR_IN, "10.0.2.2", "10.0.2.15", 17, 1, 7010, 0);
    CHECK_EQ(pf_test(&P, &p, 0), PF_PASS);
    p.dport = 7011;
    CHECK_EQ(pf_test(&P, &p, 0), PF_BLOCK);
    /* disabled filter passes everything */
    P.enabled = false;
    CHECK_EQ(pf_test(&P, &p, 0), PF_PASS);
    P.enabled = true;
    /* implicit passes: ND and DHCP */
    p = pkt(PF_DIR_IN, "fe80::2", "ff02::1", 58, 0, 0, 0);
    p.icmp_type = 134;
    CHECK_EQ(pf_test(&P, &p, 0), PF_PASS);
    p.icmp_type = 128;
    CHECK_EQ(pf_test(&P, &p, 0), PF_BLOCK);
    p = pkt(PF_DIR_IN, "10.0.2.2", "255.255.255.255", 17, 67, 68, 0);
    CHECK_EQ(pf_test(&P, &p, 0), PF_PASS);
    CHECK(P.implicit >= 2);
}

TEST(states)
{
    CHECK_EQ(load("set default block\npass out all keep state\n"), 1);
    /* outbound TCP opens a state; replies come back in; others do not */
    struct pf_pkt syn = pkt(PF_DIR_OUT, "10.0.2.15", "10.0.2.2", 6, 50000, 80, SYN);
    CHECK_EQ(pf_test(&P, &syn, 1000), PF_PASS);
    CHECK_EQ(pf_state_count(&P, 1000), 1);
    struct pf_pkt synack = pkt(PF_DIR_IN, "10.0.2.2", "10.0.2.15", 6, 80, 50000, SYN | ACK);
    CHECK_EQ(pf_test(&P, &synack, 1001), PF_PASS);
    struct pf_pkt other = pkt(PF_DIR_IN, "10.0.2.2", "10.0.2.15", 6, 81, 50000, SYN | ACK);
    CHECK_EQ(pf_test(&P, &other, 1001), PF_BLOCK);
    struct pf_pkt spoof = pkt(PF_DIR_IN, "10.0.2.3", "10.0.2.15", 6, 80, 50000, ACK);
    CHECK_EQ(pf_test(&P, &spoof, 1001), PF_BLOCK);
    struct pf_pkt in_syn = pkt(PF_DIR_IN, "10.0.2.2", "10.0.2.15", 6, 4000, 22, SYN);
    CHECK_EQ(pf_test(&P, &in_syn, 1002), PF_BLOCK); /* inbound connections are not passed */
    /* only a first segment creates a state: a stray outbound ACK passes, without state */
    struct pf_pkt stray = pkt(PF_DIR_OUT, "10.0.2.15", "10.0.2.9", 6, 50001, 80, ACK);
    CHECK_EQ(pf_test(&P, &stray, 1003), PF_PASS);
    CHECK_EQ(pf_state_count(&P, 1003), 1);
    /* after FIN the state times out sooner; after RST quickly */
    struct pf_pkt fin = pkt(PF_DIR_OUT, "10.0.2.15", "10.0.2.2", 6, 50000, 80, FIN | ACK);
    CHECK_EQ(pf_test(&P, &fin, 2000), PF_PASS);
    CHECK_EQ(pf_state_count(&P, 2000 + 29000), 1);
    CHECK_EQ(pf_state_count(&P, 2000 + 31000), 0);
    struct pf_pkt syn2 = pkt(PF_DIR_OUT, "10.0.2.15", "10.0.2.2", 6, 50002, 80, SYN);
    CHECK_EQ(pf_test(&P, &syn2, 100000), PF_PASS);
    struct pf_pkt rst = pkt(PF_DIR_IN, "10.0.2.2", "10.0.2.15", 6, 80, 50002, RST);
    CHECK_EQ(pf_test(&P, &rst, 100001), PF_PASS);
    CHECK_EQ(pf_state_count(&P, 100001 + 3000), 0);
    /* UDP and ICMP echo */
    struct pf_pkt u = pkt(PF_DIR_OUT, "fec0::15", "fec0::3", 17, 40000, 53, 0);
    CHECK_EQ(pf_test(&P, &u, 200000), PF_PASS);
    struct pf_pkt ur = pkt(PF_DIR_IN, "fec0::3", "fec0::15", 17, 53, 40000, 0);
    CHECK_EQ(pf_test(&P, &ur, 200001), PF_PASS);
    CHECK_EQ(pf_test(&P, &ur, 200001 + 61000), PF_BLOCK); /* the UDP state expired */
    struct pf_pkt echo = pkt(PF_DIR_OUT, "10.0.2.15", "10.0.2.2", 1, 0x4155, 0x4155, 0);
    echo.icmp_type = 8;
    CHECK_EQ(pf_test(&P, &echo, 300000), PF_PASS);
    struct pf_pkt reply = pkt(PF_DIR_IN, "10.0.2.2", "10.0.2.15", 1, 0x4155, 0x4155, 0);
    reply.icmp_type = 0;
    CHECK_EQ(pf_test(&P, &reply, 300001), PF_PASS);
    struct pf_pkt req_in = reply;
    req_in.icmp_type = 8; /* a request from the peer does not ride the state */
    CHECK_EQ(pf_test(&P, &req_in, 300002), PF_BLOCK);
    reply.sport = reply.dport = 0x9999;
    CHECK_EQ(pf_test(&P, &reply, 300003), PF_BLOCK);
    /* flush */
    pf_flush_states(&P);
    CHECK_EQ(pf_state_count(&P, 300004), 0);
    /* table full: passes still pass, without state */
    for (int i = 0; i < PF_MAX_STATES + 5; i++) {
        struct pf_pkt s = pkt(PF_DIR_OUT, "10.0.2.15", "10.0.2.2", 6, (uint16_t)(1000 + i), 80, SYN);
        CHECK_EQ(pf_test(&P, &s, 400000), PF_PASS);
    }
    CHECK_EQ(pf_state_count(&P, 400000), PF_MAX_STATES);
    CHECK_EQ(P.state_full, 5);
    /* states expire and the slots are reused */
    pf_expire(&P, 400000 + 31000);
    CHECK_EQ(pf_state_count(&P, 400000 + 31000), 0);
    /* `no state`: the reply must have its own rule */
    CHECK_EQ(load("set default block\npass out all no state\n"), 1);
    CHECK_EQ(pf_test(&P, &syn, 0), PF_PASS);
    CHECK_EQ(pf_test(&P, &synack, 1), PF_BLOCK);
}

void run_tests(void)
{
    RUN(parsing);
    RUN(matching);
    RUN(states);
}
