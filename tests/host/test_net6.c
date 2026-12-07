/* 1.5: IPv6 helpers (kernel/net/proto6.c): address text forms, the header
 * chain with extension headers, neighbor discovery parsing and building,
 * SLAAC identifiers, AAAA answers. */
#include "harness.h"
#include "net/proto6.h"
#include "net/proto.h"
#include "lib.h"

const char *t_suite = "net6";

static struct netaddr A(const char *s)
{
    struct netaddr a;
    memset(&a, 0xEE, sizeof a);
    if (!ip6_parse(s, &a))
        memset(&a, 0xEE, sizeof a);
    return a;
}

TEST(address_text)
{
    static const struct { const char *in, *out; } ok[] = {
        { "::", "::" },
        { "::1", "::1" },
        { "fe80::5054:ff:fe12:3456", "fe80::5054:ff:fe12:3456" },
        { "FEC0:0:0:0:0:0:0:2", "fec0::2" },
        { "2001:db8:0:0:1:0:0:1", "2001:db8::1:0:0:1" }, /* longest run wins, first on ties */
        { "2001:0db8:0000:0000:0000:ff00:0042:8329", "2001:db8::ff00:42:8329" },
        { "1:0:1:0:1:0:1:0", "1:0:1:0:1:0:1:0" },             /* single zero groups stay */
        { "::ffff:10.0.2.15", "::ffff:10.0.2.15" },
        { "64:ff9b::192.0.2.33", "64:ff9b::c000:221" },
        { "1::", "1::" },
        { "a:b:c:d:e:f:1:2", "a:b:c:d:e:f:1:2" },
    };
    for (size_t i = 0; i < sizeof ok / sizeof ok[0]; i++) {
        struct netaddr a;
        CHECK(ip6_parse(ok[i].in, &a));
        char buf[NETADDR_STRLEN];
        ip6_format(&a, buf, sizeof buf);
        CHECK_STR(buf, ok[i].out);
        struct netaddr b;
        CHECK(ip6_parse(buf, &b)); /* round trip */
        CHECK(netaddr_eq(&a, &b));
    }
    static const char *bad[] = { "", ":", ":::", "1:::2", "1::2::3", "12345::", "1:2:3:4:5:6:7:8:9", "1:2:3:4:5:6:7",
                                 "g::1", "1:2:3:4:5:6:7:", ":1:2:3:4:5:6:7", "::1.2.3", "::1.2.3.256",
                                 "1:2:3:4:5:6:7:1.2.3.4", "fe80::1%", "::ffff:1.2.3.4.5" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        struct netaddr a;
        CHECK(!ip6_parse(bad[i], &a));
    }
    struct netaddr m;
    CHECK(netaddr_parse("10.0.2.2", &m));
    CHECK(netaddr_is_v4(&m));
    CHECK_EQ(netaddr_v4(&m), IPV4(10, 0, 2, 2));
    char buf[NETADDR_STRLEN];
    netaddr_format(&m, buf, sizeof buf);
    CHECK_STR(buf, "10.0.2.2");
    struct netaddr z = netaddr_from_v4(0);
    CHECK(netaddr_is_any(&z) && netaddr_is_any(&ip6_unspecified));
    struct netaddr ll = A("fe80::1"), mc = A("ff02::1"), g = A("2001:db8::1");
    CHECK(ip6_is_linklocal(&ll) && !ip6_is_linklocal(&g));
    CHECK(ip6_is_multicast(&mc) && !ip6_is_multicast(&ll));
    struct netaddr p1 = A("2001:db8:1:2::5"), p2 = A("2001:db8:1:3::5");
    CHECK(ip6_prefix_eq(&p1, &p2, 47) && !ip6_prefix_eq(&p1, &p2, 64));
    CHECK(ip6_prefix_eq(&p1, &p2, 0));
}

static size_t build_pkt(uint8_t *p, uint8_t nh, const uint8_t *ext, size_t extlen, size_t upper, uint8_t hl)
{
    struct netaddr s = A("fe80::1"), d = A("fe80::2");
    ip6_build_hdr(p, &s, &d, nh, (uint16_t)(extlen + upper), hl);
    memcpy(p + 40, ext, extlen);
    memset(p + 40 + extlen, 0xAB, upper);
    return 40 + extlen + upper;
}

TEST(header_chain)
{
    uint8_t p[256];
    struct ip6_info in;
    size_t n = build_pkt(p, NH_UDP, NULL, 0, 16, 64);
    CHECK_EQ(ip6_parse_hdr(p, n, &in), IP6_OK);
    CHECK_EQ(in.proto, NH_UDP);
    CHECK_EQ(in.off, 40);
    CHECK_EQ(in.len, 16);
    CHECK_EQ(in.hop_limit, 64);
    CHECK(!in.frag);
    /* trailing link padding is not payload */
    CHECK_EQ(ip6_parse_hdr(p, n + 10, &in), IP6_OK);
    CHECK_EQ(in.len, 16);
    CHECK_EQ(ip6_parse_hdr(p, 39, &in), IP6_E_SHORT);
    CHECK_EQ(ip6_parse_hdr(p, n - 1, &in), IP6_E_LENGTH);
    p[0] = 0x40;
    CHECK_EQ(ip6_parse_hdr(p, n, &in), IP6_E_VERSION);
    /* hop-by-hop (PadN) + destination options + fragment (atomic) + UDP */
    uint8_t ext[] = { NH_DSTOPTS, 0, 1, 4, 0, 0, 0, 0,     /* HbH: PadN */
                      NH_FRAGMENT, 0, 1, 4, 0, 0, 0, 0,    /* DstOpts: PadN */
                      NH_UDP, 0, 0, 0, 0, 0, 0, 7 };       /* Fragment: offset 0, M 0 */
    n = build_pkt(p, NH_HOPOPTS, ext, sizeof ext, 8, 64);
    CHECK_EQ(ip6_parse_hdr(p, n, &in), IP6_OK);
    CHECK_EQ(in.proto, NH_UDP);
    CHECK_EQ(in.off, 40 + sizeof ext);
    CHECK(in.frag && !in.frag_more && in.frag_off == 0 && in.frag_id == 7);
    /* a real fragment stops the walk at the fragment header */
    uint8_t fr[] = { NH_TCP, 0, 0x05, 0x69, 0xDE, 0xAD, 0xBE, 0xEF }; /* offset 0x56 * 8 = 0x2b0... with M */
    n = build_pkt(p, NH_FRAGMENT, fr, sizeof fr, 64, 64);
    CHECK_EQ(ip6_parse_hdr(p, n, &in), IP6_OK);
    CHECK(in.frag && in.frag_more);
    CHECK_EQ(in.frag_off, 0x0568);
    CHECK_EQ(in.frag_id, 0xDEADBEEFu);
    CHECK_EQ(in.frag_nh, NH_TCP);
    CHECK_EQ(in.off, 48);
    CHECK_EQ(in.unfrag_len, 40);
    /* hop-by-hop not first */
    uint8_t late[] = { NH_HOPOPTS, 0, 1, 4, 0, 0, 0, 0, NH_UDP, 0, 1, 4, 0, 0, 0, 0 };
    n = build_pkt(p, NH_DSTOPTS, late, sizeof late, 8, 64);
    CHECK_EQ(ip6_parse_hdr(p, n, &in), IP6_E_HOPOPT);
    /* routing header with segments left */
    uint8_t rt[] = { NH_UDP, 0, 0, 1, 0, 0, 0, 0 };
    n = build_pkt(p, NH_ROUTING, rt, sizeof rt, 8, 64);
    CHECK_EQ(ip6_parse_hdr(p, n, &in), IP6_E_ROUTING);
    rt[3] = 0;
    n = build_pkt(p, NH_ROUTING, rt, sizeof rt, 8, 64);
    CHECK_EQ(ip6_parse_hdr(p, n, &in), IP6_OK);
    /* an unknown option whose action bits say "discard" */
    uint8_t opt[] = { NH_UDP, 0, 0x80, 2, 0, 0, 1, 0 };
    n = build_pkt(p, NH_DSTOPTS, opt, sizeof opt, 8, 64);
    CHECK_EQ(ip6_parse_hdr(p, n, &in), IP6_E_EXT);
    /* option overrunning its header */
    uint8_t ovr[] = { NH_UDP, 0, 1, 9, 0, 0, 0, 0 };
    n = build_pkt(p, NH_DSTOPTS, ovr, sizeof ovr, 8, 64);
    CHECK_EQ(ip6_parse_hdr(p, n, &in), IP6_E_EXT);
    /* header length past the packet */
    uint8_t big[] = { NH_UDP, 5, 1, 4, 0, 0, 0, 0 };
    n = build_pkt(p, NH_DSTOPTS, big, sizeof big, 0, 64);
    CHECK_EQ(ip6_parse_hdr(p, n, &in), IP6_E_SHORT);
    /* too many extension headers */
    uint8_t many[8 * 9];
    for (int i = 0; i < 9; i++) {
        uint8_t *h = many + 8 * i;
        h[0] = i == 8 ? NH_UDP : NH_DSTOPTS;
        h[1] = 0;
        h[2] = 1;
        h[3] = 4;
        memset(h + 4, 0, 4);
    }
    n = build_pkt(p, NH_DSTOPTS, many, sizeof many, 0, 64);
    CHECK_EQ(ip6_parse_hdr(p, n, &in), IP6_E_EXT);
    /* two fragment headers */
    uint8_t two[] = { NH_FRAGMENT, 0, 0, 0, 0, 0, 0, 1, NH_UDP, 0, 0, 0, 0, 0, 0, 2 };
    n = build_pkt(p, NH_FRAGMENT, two, sizeof two, 8, 64);
    CHECK_EQ(ip6_parse_hdr(p, n, &in), IP6_E_EXT);
}

static size_t make_icmp(uint8_t *m, uint8_t type, size_t len)
{
    memset(m, 0, len);
    m[0] = type;
    return len;
}

TEST(neighbor_discovery)
{
    struct ip6_info ip;
    memset(&ip, 0, sizeof ip);
    ip.src = A("fe80::2");
    ip.dst = A("ff02::1");
    ip.hop_limit = 255;
    uint8_t m[128];
    /* RA with a prefix, MTU, SLLA and RDNSS */
    size_t n = make_icmp(m, ND_ROUTER_ADVERT, 16);
    m[4] = 64;
    m[5] = 0x40;
    m[6] = 0x07;
    m[7] = 0x08; /* lifetime 1800 */
    uint8_t *o = m + 16;
    o[0] = ND_OPT_PREFIX; o[1] = 4; o[2] = 64; o[3] = 0xC0;
    o[4] = 0; o[5] = 0x01; o[6] = 0x51; o[7] = 0x80; /* valid 86400 */
    o[8] = 0; o[9] = 0; o[10] = 0x38; o[11] = 0x40;  /* preferred 14400 */
    memset(o + 12, 0, 4);
    struct netaddr pfx = A("fec0::");
    memcpy(o + 16, pfx.b, 16);
    o += 32;
    o[0] = ND_OPT_MTU; o[1] = 1; o[2] = o[3] = 0; o[4] = 0; o[5] = 0; o[6] = 0x05; o[7] = 0xDC;
    o += 8;
    o[0] = ND_OPT_SLLA; o[1] = 1; memcpy(o + 2, "\x52\x55\x0a\x00\x02\x02", 6);
    o += 8;
    o[0] = ND_OPT_RDNSS; o[1] = 3; o[2] = o[3] = 0; o[4] = 0; o[5] = 0; o[6] = 0x0E; o[7] = 0x10;
    struct netaddr dns = A("fec0::3");
    memcpy(o + 8, dns.b, 16);
    o += 24;
    n = (size_t)(o - m);
    struct nd_msg nd;
    CHECK_EQ(nd_parse(&ip, m, n, &nd), ND_OK);
    CHECK_EQ(nd.type, ND_ROUTER_ADVERT);
    CHECK_EQ(nd.cur_hop_limit, 64);
    CHECK(nd.other && !nd.managed);
    CHECK_EQ(nd.router_lifetime_s, 1800);
    CHECK_EQ(nd.opts.nprefix, 1);
    CHECK(nd.opts.prefix[0].onlink && nd.opts.prefix[0].autonomous);
    CHECK_EQ(nd.opts.prefix[0].len, 64);
    CHECK_EQ(nd.opts.prefix[0].valid_s, 86400);
    CHECK_EQ(nd.opts.prefix[0].preferred_s, 14400);
    CHECK(netaddr_eq(&nd.opts.prefix[0].prefix, &pfx));
    CHECK_EQ(nd.opts.mtu, 1500);
    CHECK(nd.opts.has_slla && nd.opts.slla[0] == 0x52);
    CHECK_EQ(nd.opts.nrdnss, 1);
    CHECK(netaddr_eq(&nd.opts.rdnss[0], &dns));
    CHECK_EQ(nd.opts.rdnss_lifetime, 3600);
    /* the same RA arriving through a router (hop limit 254) or from a
     * global source is invalid */
    ip.hop_limit = 254;
    CHECK_EQ(nd_parse(&ip, m, n, &nd), ND_E_HOPLIMIT);
    ip.hop_limit = 255;
    ip.src = A("fec0::2");
    CHECK_EQ(nd_parse(&ip, m, n, &nd), ND_E_SOURCE);
    ip.src = A("fe80::2");
    m[1] = 1; /* code */
    CHECK_EQ(nd_parse(&ip, m, n, &nd), ND_E_CODE);
    m[1] = 0;
    /* zero-length option */
    m[n - 23] = 0;
    CHECK_EQ(nd_parse(&ip, m, n, &nd), ND_E_OPTION);
    m[n - 23] = 3;
    /* option past the end */
    CHECK_EQ(nd_parse(&ip, m, n - 4, &nd), ND_E_OPTION);
    /* RDNSS with an odd length */
    m[n - 23] = 4;
    CHECK_EQ(nd_parse(&ip, m, n + 8, &nd), ND_E_OPTION);
    m[n - 23] = 3;
    CHECK_EQ(nd_parse(&ip, m, 7, &nd), ND_E_SHORT);

    /* NS / NA built and parsed back */
    struct netaddr me = A("fe80::5054:ff:fe12:3456"), peer = A("fe80::1"), sn;
    ip6_solicited_node(&me, &sn);
    char buf[NETADDR_STRLEN];
    ip6_format(&sn, buf, sizeof buf);
    CHECK_STR(buf, "ff02::1:ff12:3456");
    uint8_t mac[6];
    ip6_multicast_mac(&sn, mac);
    CHECK(!memcmp(mac, "\x33\x33\xff\x12\x34\x56", 6));
    const uint8_t mymac[6] = { 0x52, 0x54, 0, 0x12, 0x34, 0x56 };
    n = nd_build_ns(m, sizeof m, &peer, &sn, &me, mymac);
    CHECK_EQ(n, 32);
    CHECK_EQ(l4_checksum6(&peer, &sn, NH_ICMP6, m, n), 0);
    ip.src = peer;
    ip.dst = sn;
    CHECK_EQ(nd_parse(&ip, m, n, &nd), ND_OK);
    CHECK(netaddr_eq(&nd.target, &me) && nd.opts.has_slla && !memcmp(nd.opts.slla, mymac, 6));
    /* DAD probe: from ::, no SLLA allowed */
    n = nd_build_ns(m, sizeof m, &ip6_unspecified, &sn, &me, NULL);
    CHECK_EQ(n, 24);
    ip.src = ip6_unspecified;
    CHECK_EQ(nd_parse(&ip, m, n, &nd), ND_OK);
    n = nd_build_ns(m, sizeof m, &ip6_unspecified, &sn, &me, mymac);
    CHECK_EQ(nd_parse(&ip, m, n, &nd), ND_E_SOURCE);
    ip.dst = A("ff02::1"); /* DAD must go to a solicited-node group */
    n = nd_build_ns(m, sizeof m, &ip6_unspecified, &ip.dst, &me, NULL);
    CHECK_EQ(nd_parse(&ip, m, n, &nd), ND_E_SOURCE);
    n = nd_build_na(m, sizeof m, &me, &peer, &me, mymac, true, true);
    ip.src = me;
    ip.dst = peer;
    CHECK_EQ(nd_parse(&ip, m, n, &nd), ND_OK);
    CHECK(nd.solicited && nd.override && !nd.router && nd.opts.has_tlla);
    ip.dst = A("ff02::1"); /* solicited NA to multicast is invalid */
    CHECK_EQ(nd_parse(&ip, m, n, &nd), ND_E_TARGET);
    struct netaddr mt = A("ff02::5");
    n = nd_build_na(m, sizeof m, &me, &peer, &mt, mymac, false, true);
    ip.dst = peer;
    CHECK_EQ(nd_parse(&ip, m, n, &nd), ND_E_TARGET); /* multicast target */
    CHECK_EQ(nd_build_ns(m, 10, &peer, &sn, &me, mymac), 0); /* too small */
    n = nd_build_rs(m, sizeof m, &me, &ip6_all_routers, mymac);
    CHECK_EQ(n, 16);
    CHECK_EQ(l4_checksum6(&me, &ip6_all_routers, NH_ICMP6, m, n), 0);
}

TEST(slaac)
{
    const uint8_t mac[6] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };
    uint8_t iid[8];
    slaac_eui64(mac, iid);
    CHECK(!memcmp(iid, "\x50\x54\x00\xff\xfe\x12\x34\x56", 8));
    struct netaddr pfx = A("fec0::"), a;
    slaac_address(&pfx, iid, &a);
    char buf[NETADDR_STRLEN];
    ip6_format(&a, buf, sizeof buf);
    CHECK_STR(buf, "fec0::5054:ff:fe12:3456");
    uint8_t zero[8] = { 0 }, any[8] = { 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x80 };
    slaac_temp_iid(zero, iid);
    CHECK(memcmp(iid, zero, 8) != 0);
    slaac_temp_iid(any, iid);
    CHECK(!(iid[0] == 0xfd && iid[7] >= 0x80 && !memcmp(iid + 1, any + 1, 6)));
    uint8_t r[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    slaac_temp_iid(r, iid);
    CHECK(!memcmp(iid, r, 8));
}

TEST(dns_aaaa)
{
    uint8_t q[300];
    int n = dns_build_query_type(q, sizeof q, 0x1234, "v6only.aurora.test", DNS_TYPE_AAAA);
    CHECK(n > 0);
    CHECK_EQ(q[n - 4], 0);
    CHECK_EQ(q[n - 3], 28);
    /* answer: two AAAA records after a CNAME, and an A record */
    uint8_t r[512];
    memcpy(r, q, (size_t)n);
    r[2] = 0x81;
    r[3] = 0x80;
    r[7] = 4; /* ANCOUNT */
    size_t o = (size_t)n;
    static const uint8_t cname[] = { 0xc0, 0x0c, 0, 5, 0, 1, 0, 0, 0, 60, 0, 2, 0xc0, 0x0c };
    memcpy(r + o, cname, sizeof cname);
    o += sizeof cname;
    struct netaddr a1 = A("2001:db8::1"), a2 = A("2001:db8::2");
    for (int i = 0; i < 2; i++) {
        static const uint8_t h[] = { 0xc0, 0x0c, 0, 28, 0, 1, 0, 0, 0, 60, 0, 16 };
        memcpy(r + o, h, sizeof h);
        memcpy(r + o + sizeof h, (i ? a2 : a1).b, 16);
        o += sizeof h + 16;
    }
    static const uint8_t ah[] = { 0xc0, 0x0c, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 10, 0, 2, 2 };
    memcpy(r + o, ah, sizeof ah);
    o += sizeof ah;
    struct netaddr out[4];
    CHECK_EQ(dns_parse_addrs(r, o, 0x1234, DNS_TYPE_AAAA, out, 4), 2);
    CHECK(netaddr_eq(&out[0], &a1) && netaddr_eq(&out[1], &a2));
    CHECK_EQ(dns_parse_addrs(r, o, 0x1234, DNS_TYPE_A, out, 4), 1);
    CHECK(netaddr_is_v4(&out[0]) && netaddr_v4(&out[0]) == IPV4(10, 0, 2, 2));
    CHECK_EQ(dns_parse_addrs(r, o, 0x1234, DNS_TYPE_AAAA, out, 1), 1); /* max respected */
    CHECK_EQ(dns_parse_addrs(r, o, 0x9999, DNS_TYPE_AAAA, out, 4), DNS_E_MISMATCH);
    CHECK_EQ(dns_parse_addrs(r, o - 20, 0x1234, DNS_TYPE_A, out, 4), DNS_E_MALFORMED);
    r[7] = 1; /* only the CNAME */
    CHECK_EQ(dns_parse_addrs(r, o, 0x1234, DNS_TYPE_AAAA, out, 4), DNS_E_NOADDR);
    r[3] = 0x83;
    CHECK_EQ(dns_parse_addrs(r, o, 0x1234, DNS_TYPE_AAAA, out, 4), DNS_E_NXDOMAIN);
    /* an AAAA record with a wrong length is skipped */
    r[3] = 0x80;
    r[7] = 4;
    size_t first_aaaa = (size_t)n + sizeof cname;
    r[first_aaaa + 11] = 15;
    CHECK(dns_parse_addrs(r, o, 0x1234, DNS_TYPE_AAAA, out, 4) <= 1);
}

TEST(checksum6)
{
    struct netaddr s = A("fec0::5054:ff:fe12:3456"), d = A("fec0::2");
    uint8_t seg[13] = { 0x04, 0x00, 0x00, 0x35, 0x00, 0x0d, 0, 0, 'h', 'e', 'l', 'l', 'o' };
    uint16_t c = l4_checksum6(&s, &d, NH_UDP, seg, sizeof seg);
    memcpy(seg + 6, &c, 2);
    CHECK_EQ(l4_checksum6(&s, &d, NH_UDP, seg, sizeof seg), 0);
    CHECK(l4_checksum6(&d, &s, NH_TCP, seg, sizeof seg) != 0);
}

void run_tests(void)
{
    RUN(address_text);
    RUN(header_chain);
    RUN(neighbor_discovery);
    RUN(slaac);
    RUN(dns_aaaa);
    RUN(checksum6);
}
