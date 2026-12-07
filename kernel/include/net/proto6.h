#ifndef AURORA_NET_PROTO6_H
#define AURORA_NET_PROTO6_H
#include "types.h"

/* 1.5: portable IPv6 helpers (host-tested and fuzzed): addresses and their
 * text forms, the IPv6 header chain, ICMPv6 and neighbor discovery
 * messages, SLAAC interface identifiers and DNS AAAA answers.
 *
 * One address type serves both families inside the stack (D-1.5-2): an
 * IPv4 address is held as the IPv4-mapped IPv6 address ::ffff:a.b.c.d. */

struct netaddr {
    uint8_t b[16];
};

static inline bool netaddr_eq(const struct netaddr *a, const struct netaddr *b)
{
    for (int i = 0; i < 16; i++)
        if (a->b[i] != b->b[i])
            return false;
    return true;
}
static inline bool netaddr_is_v4(const struct netaddr *a)
{
    for (int i = 0; i < 10; i++)
        if (a->b[i])
            return false;
    return a->b[10] == 0xFF && a->b[11] == 0xFF;
}
static inline uint32_t netaddr_v4(const struct netaddr *a) /* network byte order */
{
    return (uint32_t)a->b[12] | (uint32_t)a->b[13] << 8 | (uint32_t)a->b[14] << 16 | (uint32_t)a->b[15] << 24;
}
static inline struct netaddr netaddr_from_v4(uint32_t be)
{
    struct netaddr a = { { 0 } };
    a.b[10] = a.b[11] = 0xFF;
    a.b[12] = (uint8_t)be;
    a.b[13] = (uint8_t)(be >> 8);
    a.b[14] = (uint8_t)(be >> 16);
    a.b[15] = (uint8_t)(be >> 24);
    return a;
}
static inline bool netaddr_is_unspec(const struct netaddr *a)
{
    for (int i = 0; i < 16; i++)
        if (a->b[i])
            return false;
    return true;
}
/* "Any" for either family: :: or ::ffff:0.0.0.0 */
static inline bool netaddr_is_any(const struct netaddr *a)
{
    return netaddr_is_unspec(a) || (netaddr_is_v4(a) && netaddr_v4(a) == 0);
}
static inline bool ip6_is_multicast(const struct netaddr *a) { return a->b[0] == 0xFF; }
static inline bool ip6_is_linklocal(const struct netaddr *a) { return a->b[0] == 0xFE && (a->b[1] & 0xC0) == 0x80; }
bool ip6_is_loopback(const struct netaddr *a);
/* Same leading `bits` bits. */
bool ip6_prefix_eq(const struct netaddr *a, const struct netaddr *b, unsigned bits);

/* Text forms. ip6_parse accepts RFC 4291 notation (with "::" and an
 * embedded dotted quad); ip6_format writes RFC 5952 (lower case, the
 * longest run of two or more zero groups as "::", ::ffff:a.b.c.d for
 * mapped addresses). netaddr_parse/format take and give either family
 * (a bare dotted quad is IPv4). */
bool ip6_parse(const char *s, struct netaddr *out);
void ip6_format(const struct netaddr *a, char *buf, size_t cap);
bool netaddr_parse(const char *s, struct netaddr *out);
void netaddr_format(const struct netaddr *a, char *buf, size_t cap); /* IPv4 as a dotted quad */
#define NETADDR_STRLEN 48

/* Checksum over the IPv6 pseudo-header (RFC 8200 8.1) and `seg`. A
 * received segment verifies when the result is 0. */
uint16_t l4_checksum6(const struct netaddr *src, const struct netaddr *dst, uint8_t nh, const void *seg, size_t len);

/* ---- IPv6 header chain ---------------------------------------------------- */

#define IP6_HDR_LEN 40
#define NH_HOPOPTS 0
#define NH_TCP 6
#define NH_UDP 17
#define NH_ROUTING 43
#define NH_FRAGMENT 44
#define NH_ICMP6 58
#define NH_NONE 59
#define NH_DSTOPTS 60
#define IP6_MAX_EXT 8 /* extension headers accepted in one packet */

struct ip6_info {
    struct netaddr src, dst;
    uint8_t hop_limit;
    uint8_t proto;        /* upper-layer protocol (after the extensions) */
    size_t off;           /* offset of the upper-layer data */
    size_t len;           /* its length (from the payload length field) */
    size_t pkt_len;       /* 40 + payload length */
    bool frag;            /* a Fragment header was present */
    uint16_t frag_off;    /* in bytes */
    bool frag_more;
    uint32_t frag_id;
    size_t frag_hdr_off;  /* offset of the Fragment header */
    uint8_t frag_nh;      /* Next Header field in the Fragment header */
    size_t unfrag_len;    /* bytes before the Fragment header (the unfragmentable part) */
};
enum ip6_parse_result {
    IP6_OK = 0,
    IP6_E_SHORT = -1,     /* truncated packet or header */
    IP6_E_VERSION = -2,
    IP6_E_LENGTH = -3,    /* payload length exceeds the frame */
    IP6_E_EXT = -4,       /* malformed or too many extension headers */
    IP6_E_ROUTING = -5,   /* routing header with segments left (we do not forward) */
    IP6_E_HOPOPT = -6,    /* Hop-by-Hop header not directly after the IPv6 header */
};
int ip6_parse_hdr(const uint8_t *p, size_t len, struct ip6_info *out);
/* Builds a 40-byte IPv6 header. */
void ip6_build_hdr(uint8_t *h, const struct netaddr *src, const struct netaddr *dst, uint8_t nh, uint16_t payload_len,
                   uint8_t hop_limit);

/* ---- ICMPv6 / neighbor discovery (RFC 4443, 4861, 4862, 8106) ------------- */

#define ICMP6_DST_UNREACH 1
#define ICMP6_PKT_TOO_BIG 2
#define ICMP6_TIME_EXCEEDED 3
#define ICMP6_PARAM_PROB 4
#define ICMP6_ECHO_REQUEST 128
#define ICMP6_ECHO_REPLY 129
#define ND_ROUTER_SOLICIT 133
#define ND_ROUTER_ADVERT 134
#define ND_NEIGHBOR_SOLICIT 135
#define ND_NEIGHBOR_ADVERT 136
#define ND_REDIRECT 137

#define ND_OPT_SLLA 1
#define ND_OPT_TLLA 2
#define ND_OPT_PREFIX 3
#define ND_OPT_MTU 5
#define ND_OPT_RDNSS 25

#define ND_MAX_PREFIX 4
#define ND_MAX_RDNSS 3

struct nd_prefix {
    struct netaddr prefix;
    uint8_t len;
    bool onlink, autonomous;
    uint32_t valid_s, preferred_s;
};
struct nd_opts {
    bool has_slla, has_tlla;
    uint8_t slla[6], tlla[6];
    int nprefix;
    struct nd_prefix prefix[ND_MAX_PREFIX];
    uint32_t mtu;
    int nrdnss;
    struct netaddr rdnss[ND_MAX_RDNSS];
    uint32_t rdnss_lifetime;
};
struct nd_msg {
    uint8_t type;
    /* RA */
    uint8_t cur_hop_limit;
    bool managed, other;
    uint16_t router_lifetime_s;
    uint32_t reachable_ms, retrans_ms;
    /* NS / NA / redirect */
    struct netaddr target;
    bool router, solicited, override;
    struct nd_opts opts;
};
enum nd_parse_result { ND_OK = 0, ND_E_SHORT = -1, ND_E_CODE = -2, ND_E_HOPLIMIT = -3, ND_E_OPTION = -4,
                       ND_E_TARGET = -5, ND_E_SOURCE = -6, ND_E_TYPE = -7 };
/* Validates an ND message (RFC 4861 sections 6.1, 7.1: hop limit 255,
 * code 0, length, option lengths, target not multicast, RA from a
 * link-local source, no SLLA from the unspecified address) and parses it.
 * The ICMPv6 checksum is checked by the caller. */
int nd_parse(const struct ip6_info *ip, const uint8_t *icmp, size_t len, struct nd_msg *out);
int nd_parse_opts(const uint8_t *o, size_t len, struct nd_opts *out);

/* Builders write a complete ICMPv6 message (checksum included); they
 * return its length or 0 when `cap` is too small. */
size_t nd_build_ns(uint8_t *buf, size_t cap, const struct netaddr *src, const struct netaddr *dst,
                   const struct netaddr *target, const uint8_t *slla /* NULL for DAD */);
size_t nd_build_na(uint8_t *buf, size_t cap, const struct netaddr *src, const struct netaddr *dst,
                   const struct netaddr *target, const uint8_t tlla[6], bool solicited, bool override);
size_t nd_build_rs(uint8_t *buf, size_t cap, const struct netaddr *src, const struct netaddr *dst,
                   const uint8_t *slla /* NULL from :: */);

/* ff02::1:ffXX:XXXX for `a`, and the Ethernet address of a multicast group. */
void ip6_solicited_node(const struct netaddr *a, struct netaddr *out);
void ip6_multicast_mac(const struct netaddr *group, uint8_t mac[6]);
extern const struct netaddr ip6_all_nodes, ip6_all_routers, ip6_unspecified;

/* SLAAC (RFC 4862): the modified EUI-64 interface identifier of a MAC,
 * and an address from a /64 prefix and an identifier. */
void slaac_eui64(const uint8_t mac[6], uint8_t iid[8]);
void slaac_address(const struct netaddr *prefix, const uint8_t iid[8], struct netaddr *out);
/* RFC 8981 temporary (privacy) identifier from 8 random bytes, kept out of
 * the reserved identifiers of RFC 5453. */
void slaac_temp_iid(const uint8_t rnd[8], uint8_t iid[8]);

/* ---- DNS AAAA ------------------------------------------------------------- */

#define DNS_TYPE_A 1
#define DNS_TYPE_AAAA 28
/* Like dns_build_query, with a query type. */
int dns_build_query_type(uint8_t *buf, size_t cap, uint16_t id, const char *name, uint16_t qtype);
/* Collects up to `max` addresses of type `qtype` (A gives mapped IPv4
 * addresses) from the answer section. Returns the count (> 0) or a
 * DNS_E_* value (proto.h). */
int dns_parse_addrs(const uint8_t *msg, size_t len, uint16_t id, uint16_t qtype, struct netaddr *out, int max);

#endif
