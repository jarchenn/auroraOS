/* 1.5: portable IPv6 helpers (see net/proto6.h). No kernel services are
 * used, so the host tests and the fuzz targets link this file directly. */
#include "net/proto6.h"
#include "net/proto.h"
#include "lib.h"

const struct netaddr ip6_all_nodes = { { 0xFF, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 } };
const struct netaddr ip6_all_routers = { { 0xFF, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2 } };
const struct netaddr ip6_unspecified = { { 0 } };

bool ip6_is_loopback(const struct netaddr *a)
{
    for (int i = 0; i < 15; i++)
        if (a->b[i])
            return false;
    return a->b[15] == 1;
}

bool ip6_prefix_eq(const struct netaddr *a, const struct netaddr *b, unsigned bits)
{
    if (bits > 128)
        bits = 128;
    unsigned full = bits / 8, rest = bits % 8;
    if (memcmp(a->b, b->b, full))
        return false;
    if (!rest)
        return true;
    uint8_t mask = (uint8_t)(0xFF << (8 - rest));
    return (a->b[full] & mask) == (b->b[full] & mask);
}

/* ---- text forms ------------------------------------------------------------ */

static int hexval(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

bool ip6_parse(const char *s, struct netaddr *out)
{
    uint16_t groups[8];
    int n = 0, gap = -1;
    if (!s || !*s)
        return false;
    if (s[0] == ':') {
        if (s[1] != ':')
            return false;
        gap = 0;
        s += 2;
        if (!*s)
            goto done;
    }
    for (;;) {
        /* An embedded IPv4 address ends the text. */
        const char *dot = s;
        while (*dot && *dot != ':' && *dot != '.')
            dot++;
        if (*dot == '.') {
            uint32_t v4;
            if (n > 6 || !ip_parse(s, &v4))
                return false;
            groups[n++] = (uint16_t)((v4 & 0xFF) << 8 | ((v4 >> 8) & 0xFF));
            groups[n++] = (uint16_t)(((v4 >> 16) & 0xFF) << 8 | (v4 >> 24));
            break;
        }
        int digits = 0;
        uint32_t v = 0;
        while (hexval(*s) >= 0) {
            if (++digits > 4)
                return false;
            v = v << 4 | (uint32_t)hexval(*s++);
        }
        if (!digits || n >= 8)
            return false;
        groups[n++] = (uint16_t)v;
        if (!*s)
            break;
        if (*s != ':')
            return false;
        s++;
        if (*s == ':') {
            if (gap >= 0)
                return false; /* only one "::" */
            gap = n;
            s++;
            if (!*s)
                break;
        } else if (!*s) {
            return false; /* trailing single colon */
        }
    }
done:
    if (gap < 0 && n != 8)
        return false;
    if (gap >= 0 && n > 7)
        return false;
    memset(out, 0, sizeof *out);
    int tail = gap < 0 ? 0 : n - gap;
    for (int i = 0; i < n; i++) {
        int pos = (gap >= 0 && i >= gap) ? 8 - tail + (i - gap) : i;
        out->b[pos * 2] = (uint8_t)(groups[i] >> 8);
        out->b[pos * 2 + 1] = (uint8_t)groups[i];
    }
    return true;
}

void ip6_format(const struct netaddr *a, char *buf, size_t cap)
{
    if (netaddr_is_v4(a)) {
        char v4[16];
        ip_format(netaddr_v4(a), v4, sizeof v4);
        k_snprintf(buf, cap, "::ffff:%s", v4);
        return;
    }
    uint16_t g[8];
    for (int i = 0; i < 8; i++)
        g[i] = (uint16_t)(a->b[2 * i] << 8 | a->b[2 * i + 1]);
    int best = -1, best_len = 0;
    for (int i = 0; i < 8;) {
        if (g[i]) {
            i++;
            continue;
        }
        int j = i;
        while (j < 8 && !g[j])
            j++;
        if (j - i > best_len && j - i >= 2) {
            best = i;
            best_len = j - i;
        }
        i = j;
    }
    char tmp[48];
    size_t o = 0;
    for (int i = 0; i < 8;) {
        if (i == best) {
            tmp[o++] = ':';
            if (i == 0)
                tmp[o++] = ':';
            i += best_len;
            continue;
        }
        o += (size_t)k_snprintf(tmp + o, sizeof tmp - o, "%x", g[i]);
        i++;
        if (i < 8)
            tmp[o++] = ':';
    }
    tmp[o] = 0;
    str_copy(buf, tmp, cap);
}

bool netaddr_parse(const char *s, struct netaddr *out)
{
    uint32_t v4;
    if (ip_parse(s, &v4)) {
        *out = netaddr_from_v4(v4);
        return true;
    }
    return ip6_parse(s, out);
}

void netaddr_format(const struct netaddr *a, char *buf, size_t cap)
{
    if (netaddr_is_v4(a))
        ip_format(netaddr_v4(a), buf, cap);
    else
        ip6_format(a, buf, cap);
}

uint16_t l4_checksum6(const struct netaddr *src, const struct netaddr *dst, uint8_t nh, const void *seg, size_t len)
{
    uint8_t ph[40];
    memcpy(ph, src->b, 16);
    memcpy(ph + 16, dst->b, 16);
    ph[32] = (uint8_t)(len >> 24);
    ph[33] = (uint8_t)(len >> 16);
    ph[34] = (uint8_t)(len >> 8);
    ph[35] = (uint8_t)len;
    ph[36] = ph[37] = ph[38] = 0;
    ph[39] = nh;
    return csum_fold(csum_add(csum_add(0, ph, sizeof ph), seg, len));
}

/* ---- header chain ---------------------------------------------------------- */

int ip6_parse_hdr(const uint8_t *p, size_t len, struct ip6_info *o)
{
    memset(o, 0, sizeof *o);
    if (len < IP6_HDR_LEN)
        return IP6_E_SHORT;
    if ((p[0] >> 4) != 6)
        return IP6_E_VERSION;
    size_t plen = (size_t)p[4] << 8 | p[5];
    if (IP6_HDR_LEN + plen > len)
        return IP6_E_LENGTH;
    /* Jumbograms (payload length 0 + Hop-by-Hop option) are not supported:
     * the packet is then simply empty. */
    o->pkt_len = IP6_HDR_LEN + plen;
    memcpy(o->src.b, p + 8, 16);
    memcpy(o->dst.b, p + 24, 16);
    o->hop_limit = p[7];
    uint8_t nh = p[6];
    size_t off = IP6_HDR_LEN;
    size_t end = o->pkt_len;
    for (int count = 0;; count++) {
        if (nh != NH_HOPOPTS && nh != NH_ROUTING && nh != NH_FRAGMENT && nh != NH_DSTOPTS)
            break;
        if (count >= IP6_MAX_EXT)
            return IP6_E_EXT;
        if (nh == NH_HOPOPTS && count != 0)
            return IP6_E_HOPOPT; /* RFC 8200 4.3: only immediately after the header */
        if (off + 8 > end)
            return IP6_E_SHORT;
        uint8_t next = p[off];
        size_t hl;
        if (nh == NH_FRAGMENT) {
            if (o->frag)
                return IP6_E_EXT; /* two Fragment headers */
            hl = 8;
            uint16_t fo = (uint16_t)(p[off + 2] << 8 | p[off + 3]);
            o->frag = true;
            o->frag_hdr_off = off;
            o->unfrag_len = off;
            o->frag_nh = next;
            o->frag_off = (uint16_t)(fo & 0xFFF8);
            o->frag_more = (fo & 1) != 0;
            o->frag_id = (uint32_t)p[off + 4] << 24 | (uint32_t)p[off + 5] << 16 | (uint32_t)p[off + 6] << 8 | p[off + 7];
            off += hl;
            nh = next;
            if (o->frag_off != 0 || o->frag_more)
                break; /* the rest belongs to the reassembled datagram */
            continue;    /* atomic fragment (RFC 6946): process in place */
        }
        hl = ((size_t)p[off + 1] + 1) * 8;
        if (off + hl > end)
            return IP6_E_SHORT;
        if (nh == NH_ROUTING && p[off + 3] != 0)
            return IP6_E_ROUTING;
        if (nh == NH_HOPOPTS || nh == NH_DSTOPTS) {
            /* Options with action bits 01/10/11 for unknown types require
             * dropping the packet; Pad1 (0) and PadN (1) are known. */
            for (size_t i = off + 2; i < off + hl;) {
                uint8_t t = p[i];
                if (t == 0) {
                    i++;
                    continue;
                }
                if (i + 2 > off + hl)
                    return IP6_E_EXT;
                size_t ol = (size_t)p[i + 1] + 2;
                if (i + ol > off + hl)
                    return IP6_E_EXT;
                if (t != 1 && (t >> 6) != 0 && t != 5 /* router alert */)
                    return IP6_E_EXT;
                i += ol;
            }
        }
        off += hl;
        nh = next;
    }
    o->proto = nh;
    o->off = off;
    o->len = end - off;
    return IP6_OK;
}

void ip6_build_hdr(uint8_t *h, const struct netaddr *src, const struct netaddr *dst, uint8_t nh, uint16_t payload_len,
                   uint8_t hop_limit)
{
    h[0] = 0x60;
    h[1] = h[2] = h[3] = 0;
    h[4] = (uint8_t)(payload_len >> 8);
    h[5] = (uint8_t)payload_len;
    h[6] = nh;
    h[7] = hop_limit;
    memcpy(h + 8, src->b, 16);
    memcpy(h + 24, dst->b, 16);
}

/* ---- neighbor discovery ----------------------------------------------------- */

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

int nd_parse_opts(const uint8_t *o, size_t len, struct nd_opts *out)
{
    memset(out, 0, sizeof *out);
    size_t i = 0;
    while (i < len) {
        if (i + 2 > len)
            return ND_E_OPTION;
        uint8_t type = o[i];
        size_t ol = (size_t)o[i + 1] * 8;
        if (ol == 0 || i + ol > len)
            return ND_E_OPTION; /* RFC 4861 4.6: length 0 is invalid */
        const uint8_t *v = o + i;
        switch (type) {
        case ND_OPT_SLLA:
        case ND_OPT_TLLA:
            if (ol >= 8) {
                if (type == ND_OPT_SLLA) {
                    out->has_slla = true;
                    memcpy(out->slla, v + 2, 6);
                } else {
                    out->has_tlla = true;
                    memcpy(out->tlla, v + 2, 6);
                }
            }
            break;
        case ND_OPT_PREFIX:
            if (ol != 32)
                return ND_E_OPTION;
            if (out->nprefix < ND_MAX_PREFIX) {
                struct nd_prefix *pf = &out->prefix[out->nprefix++];
                pf->len = v[2];
                pf->onlink = (v[3] & 0x80) != 0;
                pf->autonomous = (v[3] & 0x40) != 0;
                pf->valid_s = rd32(v + 4);
                pf->preferred_s = rd32(v + 8);
                memcpy(pf->prefix.b, v + 16, 16);
                if (pf->len > 128)
                    return ND_E_OPTION;
            }
            break;
        case ND_OPT_MTU:
            if (ol != 8)
                return ND_E_OPTION;
            out->mtu = rd32(v + 4);
            break;
        case ND_OPT_RDNSS:
            /* RFC 8106: length 3 + 2n (n >= 1 addresses). */
            if (ol < 24 || ((ol - 8) % 16) != 0)
                return ND_E_OPTION;
            out->rdnss_lifetime = rd32(v + 4);
            for (size_t a = 8; a + 16 <= ol && out->nrdnss < ND_MAX_RDNSS; a += 16)
                memcpy(out->rdnss[out->nrdnss++].b, v + a, 16);
            break;
        default:
            break; /* unknown options are ignored */
        }
        i += ol;
    }
    return ND_OK;
}

int nd_parse(const struct ip6_info *ip, const uint8_t *m, size_t len, struct nd_msg *out)
{
    memset(out, 0, sizeof *out);
    if (len < 8)
        return ND_E_SHORT;
    out->type = m[0];
    if (m[1] != 0)
        return ND_E_CODE;
    if (ip->hop_limit != 255)
        return ND_E_HOPLIMIT; /* came through a router: not on-link */
    size_t opt_off;
    switch (m[0]) {
    case ND_ROUTER_SOLICIT:
        opt_off = 8;
        break;
    case ND_ROUTER_ADVERT:
        if (len < 16)
            return ND_E_SHORT;
        if (!ip6_is_linklocal(&ip->src))
            return ND_E_SOURCE;
        out->cur_hop_limit = m[4];
        out->managed = (m[5] & 0x80) != 0;
        out->other = (m[5] & 0x40) != 0;
        out->router_lifetime_s = (uint16_t)(m[6] << 8 | m[7]);
        out->reachable_ms = rd32(m + 8);
        out->retrans_ms = rd32(m + 12);
        opt_off = 16;
        break;
    case ND_NEIGHBOR_SOLICIT:
    case ND_NEIGHBOR_ADVERT:
        if (len < 24)
            return ND_E_SHORT;
        memcpy(out->target.b, m + 8, 16);
        if (ip6_is_multicast(&out->target))
            return ND_E_TARGET;
        if (m[0] == ND_NEIGHBOR_ADVERT) {
            out->router = (m[4] & 0x80) != 0;
            out->solicited = (m[4] & 0x40) != 0;
            out->override = (m[4] & 0x20) != 0;
            if (out->solicited && ip6_is_multicast(&ip->dst))
                return ND_E_TARGET; /* RFC 4861 7.1.2 */
        } else if (netaddr_is_unspec(&ip->src)) {
            /* DAD probe: must go to a solicited-node group */
            if (ip->dst.b[0] != 0xFF || ip->dst.b[1] != 0x02 || ip->dst.b[11] != 1 || ip->dst.b[12] != 0xFF)
                return ND_E_SOURCE;
        }
        opt_off = 24;
        break;
    case ND_REDIRECT:
        if (len < 40)
            return ND_E_SHORT;
        memcpy(out->target.b, m + 8, 16);
        opt_off = 40;
        break;
    default:
        return ND_E_TYPE;
    }
    int r = nd_parse_opts(m + opt_off, len - opt_off, &out->opts);
    if (r)
        return r;
    if (netaddr_is_unspec(&ip->src) && out->opts.has_slla)
        return ND_E_SOURCE; /* RFC 4861 6.1.1 / 7.1.1 */
    return ND_OK;
}

static size_t finish_icmp6(uint8_t *buf, size_t len, const struct netaddr *src, const struct netaddr *dst)
{
    buf[2] = buf[3] = 0;
    uint16_t c = l4_checksum6(src, dst, NH_ICMP6, buf, len);
    memcpy(buf + 2, &c, 2);
    return len;
}

size_t nd_build_ns(uint8_t *buf, size_t cap, const struct netaddr *src, const struct netaddr *dst,
                   const struct netaddr *target, const uint8_t *slla)
{
    size_t len = 24 + (slla ? 8 : 0);
    if (cap < len)
        return 0;
    memset(buf, 0, len);
    buf[0] = ND_NEIGHBOR_SOLICIT;
    memcpy(buf + 8, target->b, 16);
    if (slla) {
        buf[24] = ND_OPT_SLLA;
        buf[25] = 1;
        memcpy(buf + 26, slla, 6);
    }
    return finish_icmp6(buf, len, src, dst);
}

size_t nd_build_na(uint8_t *buf, size_t cap, const struct netaddr *src, const struct netaddr *dst,
                   const struct netaddr *target, const uint8_t tlla[6], bool solicited, bool override)
{
    size_t len = 32;
    if (cap < len)
        return 0;
    memset(buf, 0, len);
    buf[0] = ND_NEIGHBOR_ADVERT;
    buf[4] = (uint8_t)((solicited ? 0x40 : 0) | (override ? 0x20 : 0));
    memcpy(buf + 8, target->b, 16);
    buf[24] = ND_OPT_TLLA;
    buf[25] = 1;
    memcpy(buf + 26, tlla, 6);
    return finish_icmp6(buf, len, src, dst);
}

size_t nd_build_rs(uint8_t *buf, size_t cap, const struct netaddr *src, const struct netaddr *dst, const uint8_t *slla)
{
    size_t len = 8 + (slla ? 8 : 0);
    if (cap < len)
        return 0;
    memset(buf, 0, len);
    buf[0] = ND_ROUTER_SOLICIT;
    if (slla) {
        buf[8] = ND_OPT_SLLA;
        buf[9] = 1;
        memcpy(buf + 10, slla, 6);
    }
    return finish_icmp6(buf, len, src, dst);
}

void ip6_solicited_node(const struct netaddr *a, struct netaddr *out)
{
    static const uint8_t pfx[13] = { 0xFF, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0xFF };
    memcpy(out->b, pfx, 13);
    memcpy(out->b + 13, a->b + 13, 3);
}

void ip6_multicast_mac(const struct netaddr *g, uint8_t mac[6])
{
    mac[0] = 0x33;
    mac[1] = 0x33;
    memcpy(mac + 2, g->b + 12, 4);
}

void slaac_eui64(const uint8_t mac[6], uint8_t iid[8])
{
    iid[0] = (uint8_t)(mac[0] ^ 0x02);
    iid[1] = mac[1];
    iid[2] = mac[2];
    iid[3] = 0xFF;
    iid[4] = 0xFE;
    iid[5] = mac[3];
    iid[6] = mac[4];
    iid[7] = mac[5];
}

void slaac_address(const struct netaddr *prefix, const uint8_t iid[8], struct netaddr *out)
{
    memcpy(out->b, prefix->b, 8);
    memcpy(out->b + 8, iid, 8);
}

void slaac_temp_iid(const uint8_t rnd[8], uint8_t iid[8])
{
    memcpy(iid, rnd, 8);
    /* RFC 8981 3.3.1: never one of the reserved identifiers of RFC 5453:
     * the subnet-router anycast (all zero) and fdff:ffff:ffff:ff80-ffff. */
    static const uint8_t anycast[7] = { 0xFD, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    bool zero = true;
    for (int i = 0; i < 8; i++)
        zero &= iid[i] == 0;
    if (zero)
        iid[7] = 1;
    if (!memcmp(iid, anycast, 7) && iid[7] >= 0x80)
        iid[0] = 0xFC;
}

/* ---- DNS AAAA ---------------------------------------------------------------- */

int dns_build_query_type(uint8_t *buf, size_t cap, uint16_t id, const char *name, uint16_t qtype)
{
    int n = dns_build_query(buf, cap, id, name);
    if (n < 4)
        return n;
    buf[n - 4] = (uint8_t)(qtype >> 8);
    buf[n - 3] = (uint8_t)qtype;
    return n;
}

static size_t skip_name6(const uint8_t *m, size_t len, size_t off)
{
    for (int guard = 0; guard < 128; guard++) {
        if (off >= len)
            return 0;
        uint8_t l = m[off];
        if (l == 0)
            return off + 1;
        if ((l & 0xC0) == 0xC0)
            return off + 2 <= len ? off + 2 : 0;
        if (l & 0xC0)
            return 0;
        off += 1u + l;
    }
    return 0;
}

int dns_parse_addrs(const uint8_t *m, size_t len, uint16_t id, uint16_t qtype, struct netaddr *out, int max)
{
    if (len < 12)
        return DNS_E_MALFORMED;
    if (((uint16_t)m[0] << 8 | m[1]) != id)
        return DNS_E_MISMATCH;
    if (!(m[2] & 0x80))
        return DNS_E_MALFORMED;
    int rcode = m[3] & 0x0F;
    if (rcode == 3)
        return DNS_E_NXDOMAIN;
    if (rcode != 0)
        return DNS_E_SERVFAIL;
    unsigned qd = (unsigned)m[4] << 8 | m[5], an = (unsigned)m[6] << 8 | m[7];
    size_t off = 12;
    for (unsigned i = 0; i < qd; i++) {
        off = skip_name6(m, len, off);
        if (!off || off + 4 > len)
            return DNS_E_MALFORMED;
        off += 4;
    }
    int n = 0;
    for (unsigned i = 0; i < an; i++) {
        off = skip_name6(m, len, off);
        if (!off || off + 10 > len)
            return DNS_E_MALFORMED;
        uint16_t type = (uint16_t)(m[off] << 8 | m[off + 1]);
        uint16_t cls = (uint16_t)(m[off + 2] << 8 | m[off + 3]);
        uint16_t rdlen = (uint16_t)(m[off + 8] << 8 | m[off + 9]);
        off += 10;
        if (off + rdlen > len)
            return DNS_E_MALFORMED;
        if (cls == 1 && type == qtype && n < max) {
            if (type == DNS_TYPE_A && rdlen == 4) {
                uint32_t v4;
                memcpy(&v4, m + off, 4);
                out[n++] = netaddr_from_v4(v4);
            } else if (type == DNS_TYPE_AAAA && rdlen == 16) {
                memcpy(out[n++].b, m + off, 16);
            }
        }
        off += rdlen;
    }
    return n ? n : DNS_E_NOADDR;
}
