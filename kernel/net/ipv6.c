/* 1.5: IPv6 (RFC 8200) for the one NIC: addresses (link-local, SLAAC from
 * router advertisements, RFC 8981 temporary addresses), duplicate address
 * detection, neighbor discovery (RFC 4861), ICMPv6 echo (RFC 4443) and
 * fragment reassembly. Like the IPv4 code it runs in the network task;
 * the blocking calls run in the caller's task. Not implemented: MLD
 * reports (the NIC receives all multicast), redirects, router preference,
 * and sending ICMPv6 error messages. */
#include "net/net_internal.h"
#include "net/frag.h"
#include "net/pf.h"
#include "core/sched.h"
#include "core/time.h"
#include "core/log.h"
#include "abi/aurora_abi.h"
#include "lib.h"

#define V6_ADDRS 6
#define NEIGH_ENTRIES 16
#define ONLINK_PREFIXES 4
#define RETRANS_MS 1000      /* RetransTimer (RFC 4861 10) */
#define RS_INTERVAL_MS 4000
#define MAX_RS 3
#define TEMP_VALID_S (2u * 86400)     /* RFC 8981 TEMP_VALID_LIFETIME */
#define TEMP_PREFERRED_S (86400u)     /* TEMP_PREFERRED_LIFETIME */
#define INFINITE_S 0xFFFFFFFFu

enum { AF_LL = 1, AF_SLAAC = 2, AF_TEMP = 4, AF_TENTATIVE = 8 };

struct v6addr {
    bool used;
    struct netaddr a;
    uint8_t plen, flags;
    uint64_t valid_until, pref_until; /* UINT64_MAX: infinite */
    uint64_t dad_at;
    int dad_left;
};

struct neigh {
    bool used, valid;
    struct netaddr ip;
    uint8_t mac[6];
    uint64_t updated, last_probe;
    int probes;
};

static struct v6addr addrs[V6_ADDRS];
static struct neigh neigh[NEIGH_ENTRIES];
static struct {
    bool used;
    struct netaddr prefix;
    uint8_t len;
    uint64_t until;
} onlink[ONLINK_PREFIXES];
static struct netaddr router;
static uint64_t router_until;
static uint8_t router_mac[6];
static struct netaddr dns6[2];
static int ndns6;
static uint32_t mtu6 = 1500;
static uint8_t hop_limit = 64;
static int rs_sent;
static uint64_t rs_next;
static bool ra_seen, started;
static int nd_wait_obj;
static uint64_t rx6, tx6, ns_sent, na_sent, ra_received, dad_failures;
static uint8_t txpkt[NET_MTU];

static uint64_t expiry(uint64_t now, uint32_t s) { return s == INFINITE_S ? UINT64_MAX : now + (uint64_t)s * 1000; }

/* ---- addresses ----------------------------------------------------------------- */

static struct v6addr *addr_find(const struct netaddr *a)
{
    for (int i = 0; i < V6_ADDRS; i++)
        if (addrs[i].used && netaddr_eq(&addrs[i].a, a))
            return &addrs[i];
    return NULL;
}

bool ip6_is_local(const struct netaddr *a)
{
    const struct v6addr *e = addr_find(a);
    return e && !(e->flags & AF_TENTATIVE);
}

bool ip6_ready(void)
{
    for (int i = 0; i < V6_ADDRS; i++)
        if (addrs[i].used && (addrs[i].flags & AF_LL) && !(addrs[i].flags & AF_TENTATIVE))
            return true;
    return false;
}

static void log_addr(const char *what, const struct v6addr *e)
{
    char s[NETADDR_STRLEN];
    ip6_format(&e->a, s, sizeof s);
    const char *kind = (e->flags & AF_LL) ? "link-local" : (e->flags & AF_TEMP) ? "temporary" : "slaac";
    klog("net6: %s %s/%u (%s)", what, s, e->plen, kind);
    TEST_EVENT("NET6_ADDR %s addr=%s kind=%s", what, s, kind);
}

static struct v6addr *addr_add(const struct netaddr *a, uint8_t plen, uint8_t flags, uint64_t valid, uint64_t pref)
{
    struct v6addr *e = addr_find(a);
    if (!e) {
        for (int i = 0; i < V6_ADDRS && !e; i++)
            if (!addrs[i].used)
                e = &addrs[i];
        if (!e)
            return NULL;
        memset(e, 0, sizeof *e);
        e->used = true;
        e->a = *a;
        e->plen = plen;
        e->flags = (uint8_t)(flags | AF_TENTATIVE);
        e->dad_left = 1; /* DupAddrDetectTransmits (RFC 4862 5.1) */
        e->dad_at = time_ms();
        if (!(flags & AF_LL))
            log_addr("tentative", e);
    }
    e->valid_until = valid;
    e->pref_until = pref;
    return e;
}

static const struct v6addr *addr_ll(void)
{
    for (int i = 0; i < V6_ADDRS; i++)
        if (addrs[i].used && (addrs[i].flags & AF_LL) && !(addrs[i].flags & AF_TENTATIVE))
            return &addrs[i];
    return NULL;
}

bool ip6_select_source(const struct netaddr *dst, struct netaddr *out)
{
    /* RFC 6724, reduced to what one interface needs: same scope first
     * (link-local for link-local and link-scope multicast), then
     * preferred over deprecated, temporary over public (rule 7, the RFC
     * 8981 default), then the longest matching prefix. */
    bool want_ll = ip6_is_linklocal(dst) || (ip6_is_multicast(dst) && (dst->b[1] & 0x0F) <= 2);
    uint64_t now = time_ms();
    const struct v6addr *best = NULL;
    int best_score = -1;
    for (int i = 0; i < V6_ADDRS; i++) {
        const struct v6addr *e = &addrs[i];
        if (!e->used || (e->flags & AF_TENTATIVE) || now >= e->valid_until)
            continue;
        bool ll = (e->flags & AF_LL) != 0;
        if (ll != want_ll)
            continue;
        int score = 0;
        if (now < e->pref_until)
            score += 1000;
        if (e->flags & AF_TEMP)
            score += 500;
        unsigned match = 0;
        while (match < 128 && ip6_prefix_eq(&e->a, dst, match + 1))
            match++;
        score += (int)match;
        if (score > best_score) {
            best_score = score;
            best = e;
        }
    }
    if (!best)
        return false;
    *out = best->a;
    return true;
}

bool ip6_dns_server(struct netaddr *out)
{
    if (!ndns6)
        return false;
    *out = dns6[0];
    return true;
}

bool ip6_wants_mac(const uint8_t mac[6])
{
    if (mac[0] != 0x33 || mac[1] != 0x33)
        return false;
    if (!memcmp(mac + 2, "\0\0\0\1", 4))
        return true; /* all-nodes */
    for (int i = 0; i < V6_ADDRS; i++)
        if (addrs[i].used && mac[2] == 0xFF && !memcmp(mac + 3, addrs[i].a.b + 13, 3))
            return true; /* a solicited-node group of ours */
    return false;
}

/* ---- neighbor cache ------------------------------------------------------------- */

static struct neigh *neigh_find(const struct netaddr *ip)
{
    for (int i = 0; i < NEIGH_ENTRIES; i++)
        if (neigh[i].used && netaddr_eq(&neigh[i].ip, ip))
            return &neigh[i];
    return NULL;
}

static struct neigh *neigh_get(const struct netaddr *ip)
{
    struct neigh *n = neigh_find(ip);
    if (n)
        return n;
    int slot = 0;
    uint64_t oldest = UINT64_MAX;
    for (int i = 0; i < NEIGH_ENTRIES; i++) {
        if (!neigh[i].used) {
            slot = i;
            break;
        }
        if (neigh[i].updated < oldest) {
            oldest = neigh[i].updated;
            slot = i;
        }
    }
    n = &neigh[slot];
    memset(n, 0, sizeof *n);
    n->used = true;
    n->ip = *ip;
    n->updated = time_ms();
    return n;
}

static void neigh_learn(const struct netaddr *ip, const uint8_t mac[6], bool create)
{
    if (netaddr_is_unspec(ip) || ip6_is_multicast(ip))
        return;
    struct neigh *n = create ? neigh_get(ip) : neigh_find(ip);
    if (!n)
        return;
    memcpy(n->mac, mac, 6);
    n->valid = true;
    n->probes = 0;
    n->updated = time_ms();
    net_wake(&nd_wait_obj);
}

static bool on_link(const struct netaddr *dst)
{
    if (ip6_is_linklocal(dst))
        return true;
    uint64_t now = time_ms();
    for (int i = 0; i < ONLINK_PREFIXES; i++)
        if (onlink[i].used && now < onlink[i].until && ip6_prefix_eq(&onlink[i].prefix, dst, onlink[i].len))
            return true;
    return false;
}

/* The neighbor to send a packet for dst to; false when there is no route. */
static bool next_hop6(const struct netaddr *dst, struct netaddr *hop)
{
    if (ip6_is_multicast(dst) || on_link(dst)) {
        *hop = *dst;
        return true;
    }
    if (time_ms() < router_until) {
        *hop = router;
        return true;
    }
    return false;
}

static int send_raw6(const struct netaddr *src, const struct netaddr *dst, uint8_t nh, const void *payload, size_t len,
                     uint8_t hl, const uint8_t mac[6])
{
    if (len + IP6_HDR_LEN > sizeof txpkt)
        return AE_MSGSIZE;
    ip6_build_hdr(txpkt, src, dst, nh, (uint16_t)len, hl);
    memcpy(txpkt + IP6_HDR_LEN, payload, len);
    if (eth_send(mac, ETH_TYPE_IPV6, txpkt, len + IP6_HDR_LEN))
        return AE_AGAIN;
    tx6++;
    return 0;
}

static void send_ns(const struct netaddr *target, bool dad)
{
    struct netaddr dst, src;
    uint8_t mac[6], m[40];
    ip6_solicited_node(target, &dst);
    ip6_multicast_mac(&dst, mac);
    if (dad) {
        src = ip6_unspecified;
    } else if (!ip6_select_source(target, &src)) {
        const struct v6addr *ll = addr_ll();
        if (!ll)
            return;
        src = ll->a;
    }
    size_t n = nd_build_ns(m, sizeof m, &src, &dst, target, dad ? NULL : g_net.mac);
    if (n && send_raw6(&src, &dst, NH_ICMP6, m, n, 255, mac) == 0)
        ns_sent++;
}

int nd_resolve(const struct netaddr *dst, uint64_t timeout_ms)
{
    if (!g_net.up)
        return AE_NETDOWN;
    struct netaddr hop;
    if (!next_hop6(dst, &hop))
        return AE_NETUNREACH;
    if (ip6_is_multicast(&hop))
        return 0;
    uint64_t deadline = time_ms() + timeout_ms;
    for (;;) {
        struct neigh *n = neigh_find(&hop);
        if (n && n->valid)
            return 0;
        if (time_ms() >= deadline)
            return AE_HOSTUNREACH;
        n = neigh_get(&hop);
        n->last_probe = time_ms();
        n->probes++;
        send_ns(&hop, false);
        sched_wait_on(&nd_wait_obj, MIN((uint64_t)RETRANS_MS, deadline - time_ms() + 1));
    }
}

int ip6_send(const struct netaddr *src, const struct netaddr *dst, uint8_t nh, const void *payload, size_t len)
{
    if (!g_net.up)
        return AE_NETDOWN;
    if (len + IP6_HDR_LEN > mtu6)
        return AE_MSGSIZE;
    struct netaddr s;
    if (src) {
        s = *src;
    } else if (!ip6_select_source(dst, &s)) {
        return AE_NETUNREACH;
    }
    if (!net_pf_allows(PF_DIR_OUT, &s, dst, nh, payload, len))
        return AE_PERM;
    struct netaddr hop;
    if (!next_hop6(dst, &hop))
        return AE_NETUNREACH;
    uint8_t mac[6];
    if (ip6_is_multicast(&hop)) {
        ip6_multicast_mac(&hop, mac);
    } else {
        struct neigh *n = neigh_find(&hop);
        if (!n || !n->valid) {
            n = neigh_get(&hop);
            if (time_ms() - n->last_probe >= RETRANS_MS) {
                n->last_probe = time_ms();
                send_ns(&hop, false);
            }
            return AE_HOSTUNREACH;
        }
        memcpy(mac, n->mac, 6);
    }
    return send_raw6(&s, dst, nh, payload, len, hop_limit, mac);
}

/* ---- ICMPv6 ------------------------------------------------------------------------- */

#define PING_SLOTS 8
static struct {
    bool used, replied;
    uint16_t id, seq;
    struct netaddr ip;
    uint64_t sent, rtt;
} pings[PING_SLOTS];
static uint16_t ping_id = 0x6155;

static void dad_failed(struct v6addr *e)
{
    dad_failures++;
    log_addr("duplicate", e);
    e->used = false;
}

static void process_ra(const struct ip6_info *ip, const struct nd_msg *m)
{
    uint64_t now = time_ms();
    ra_received++;
    ra_seen = true;
    if (m->cur_hop_limit)
        hop_limit = m->cur_hop_limit;
    if (m->opts.mtu >= 1280 && m->opts.mtu <= NET_MTU)
        mtu6 = m->opts.mtu;
    if (m->opts.has_slla)
        neigh_learn(&ip->src, m->opts.slla, true);
    if (m->router_lifetime_s) {
        router = ip->src;
        router_until = now + (uint64_t)m->router_lifetime_s * 1000;
        if (m->opts.has_slla)
            memcpy(router_mac, m->opts.slla, 6);
    } else if (netaddr_eq(&router, &ip->src)) {
        router_until = 0;
    }
    for (int i = 0; i < m->opts.nrdnss && m->opts.rdnss_lifetime; i++) {
        bool have = false;
        for (int j = 0; j < ndns6; j++)
            have |= netaddr_eq(&dns6[j], &m->opts.rdnss[i]);
        if (!have && ndns6 < 2)
            dns6[ndns6++] = m->opts.rdnss[i];
    }
    for (int i = 0; i < m->opts.nprefix; i++) {
        const struct nd_prefix *p = &m->opts.prefix[i];
        if (ip6_is_linklocal(&p->prefix) || p->preferred_s > p->valid_s)
            continue; /* RFC 4862 5.5.3 a, c */
        if (p->onlink) {
            int slot = -1;
            for (int j = 0; j < ONLINK_PREFIXES; j++)
                if (onlink[j].used && onlink[j].len == p->len && ip6_prefix_eq(&onlink[j].prefix, &p->prefix, p->len))
                    slot = j;
            for (int j = 0; j < ONLINK_PREFIXES && slot < 0; j++)
                if (!onlink[j].used)
                    slot = j;
            if (slot >= 0) {
                onlink[slot].used = true;
                onlink[slot].prefix = p->prefix;
                onlink[slot].len = p->len;
                onlink[slot].until = expiry(now, p->valid_s);
            }
        }
        if (!p->autonomous || p->len != 64 || !p->valid_s)
            continue;
        /* Stable SLAAC address (modified EUI-64) */
        uint8_t iid[8];
        struct netaddr a;
        slaac_eui64(g_net.mac, iid);
        slaac_address(&p->prefix, iid, &a);
        addr_add(&a, 64, AF_SLAAC, expiry(now, p->valid_s), expiry(now, p->preferred_s));
        /* RFC 8981 temporary address for the prefix, unless one exists */
        bool have_temp = false;
        for (int j = 0; j < V6_ADDRS; j++)
            if (addrs[j].used && (addrs[j].flags & AF_TEMP) && ip6_prefix_eq(&addrs[j].a, &p->prefix, 64) &&
                now < addrs[j].pref_until)
                have_temp = true;
        if (!have_temp) {
            uint8_t rnd[8];
            net_random_bytes(rnd, sizeof rnd);
            slaac_temp_iid(rnd, iid);
            slaac_address(&p->prefix, iid, &a);
            uint32_t valid = MIN(p->valid_s, TEMP_VALID_S), pref = MIN(p->preferred_s, TEMP_PREFERRED_S);
            addr_add(&a, 64, AF_TEMP, expiry(now, valid), expiry(now, pref));
        }
    }
}

static void icmp6_input(const struct ip6_info *ip, const uint8_t *eth_src, const uint8_t *m, size_t len)
{
    if (len < 4 || l4_checksum6(&ip->src, &ip->dst, NH_ICMP6, m, len) != 0) {
        g_net.rx_dropped++;
        return;
    }
    switch (m[0]) {
    case ICMP6_ECHO_REQUEST: {
        if (len < 8 || len > NET_MTU - IP6_HDR_LEN)
            return;
        static uint8_t r[NET_MTU];
        memcpy(r, m, len);
        r[0] = ICMP6_ECHO_REPLY;
        struct netaddr src;
        if (ip6_is_multicast(&ip->dst)) {
            if (!ip6_select_source(&ip->src, &src))
                return;
        } else {
            src = ip->dst;
        }
        r[2] = r[3] = 0;
        uint16_t c = l4_checksum6(&src, &ip->src, NH_ICMP6, r, len);
        memcpy(r + 2, &c, 2);
        neigh_learn(&ip->src, eth_src, false);
        ip6_send(&src, &ip->src, NH_ICMP6, r, len);
        return;
    }
    case ICMP6_ECHO_REPLY: {
        if (len < 8)
            return;
        uint16_t id = (uint16_t)(m[4] << 8 | m[5]), seq = (uint16_t)(m[6] << 8 | m[7]);
        for (int i = 0; i < PING_SLOTS; i++)
            if (pings[i].used && !pings[i].replied && pings[i].id == id && pings[i].seq == seq &&
                netaddr_eq(&pings[i].ip, &ip->src)) {
                pings[i].replied = true;
                pings[i].rtt = time_ms() - pings[i].sent;
                net_wake(&pings[i]);
            }
        return;
    }
    case ND_ROUTER_ADVERT:
    case ND_NEIGHBOR_SOLICIT:
    case ND_NEIGHBOR_ADVERT:
        break;
    default:
        return; /* errors, RS, redirects, MLD: ignored */
    }
    struct nd_msg nd;
    if (nd_parse(ip, m, len, &nd) != ND_OK) {
        g_net.rx_dropped++;
        return;
    }
    if (nd.type == ND_ROUTER_ADVERT) {
        process_ra(ip, &nd);
        return;
    }
    struct v6addr *mine = addr_find(&nd.target);
    if (nd.type == ND_NEIGHBOR_SOLICIT) {
        if (!mine)
            return;
        if (mine->flags & AF_TENTATIVE) {
            if (netaddr_is_unspec(&ip->src))
                dad_failed(mine); /* someone else is probing for it too */
            return;
        }
        if (!netaddr_is_unspec(&ip->src) && nd.opts.has_slla)
            neigh_learn(&ip->src, nd.opts.slla, true);
        bool solicited = !netaddr_is_unspec(&ip->src);
        const struct netaddr *dst = solicited ? &ip->src : &ip6_all_nodes;
        uint8_t na[40];
        size_t n = nd_build_na(na, sizeof na, &mine->a, dst, &mine->a, g_net.mac, solicited, true);
        uint8_t mac[6];
        if (solicited)
            memcpy(mac, nd.opts.has_slla ? nd.opts.slla : eth_src, 6);
        else
            ip6_multicast_mac(&ip6_all_nodes, mac);
        if (n && send_raw6(&mine->a, dst, NH_ICMP6, na, n, 255, mac) == 0)
            na_sent++;
        return;
    }
    /* neighbor advertisement */
    if (mine) {
        if (mine->flags & AF_TENTATIVE)
            dad_failed(mine);
        return;
    }
    neigh_learn(&nd.target, nd.opts.has_tlla ? nd.opts.tlla : eth_src, nd.solicited);
}

int net_ping6(const struct netaddr *dst, uint16_t seq, uint64_t timeout_ms, uint64_t *rtt_ms)
{
    if (!ip6_ready())
        return AE_NETDOWN;
    int r = nd_resolve(dst, MIN(timeout_ms, 3000ull));
    if (r)
        return r;
    int slot = -1;
    for (int i = 0; i < PING_SLOTS; i++)
        if (!pings[i].used) {
            slot = i;
            break;
        }
    if (slot < 0)
        return AE_PROCLIM;
    struct netaddr src;
    if (!ip6_select_source(dst, &src))
        return AE_NETUNREACH;
    pings[slot].used = true;
    pings[slot].replied = false;
    pings[slot].id = ping_id++;
    pings[slot].seq = seq;
    pings[slot].ip = *dst;
    uint8_t m[64];
    memset(m, 0, sizeof m);
    m[0] = ICMP6_ECHO_REQUEST;
    m[4] = (uint8_t)(pings[slot].id >> 8);
    m[5] = (uint8_t)pings[slot].id;
    m[6] = (uint8_t)(seq >> 8);
    m[7] = (uint8_t)seq;
    memcpy(m + 8, "Aurora ping6 payload 0123456789abcdefghijklmnopqrstuvwxyz", 56);
    uint16_t c = l4_checksum6(&src, dst, NH_ICMP6, m, sizeof m);
    memcpy(m + 2, &c, 2);
    pings[slot].sent = time_ms();
    r = ip6_send(&src, dst, NH_ICMP6, m, sizeof m);
    uint64_t deadline = time_ms() + timeout_ms;
    while (r == 0 && !pings[slot].replied) {
        uint64_t now = time_ms();
        if (now >= deadline) {
            r = AE_TIMEDOUT;
            break;
        }
        sched_wait_on(&pings[slot], deadline - now);
    }
    if (r == 0 && rtt_ms)
        *rtt_ms = pings[slot].rtt;
    pings[slot].used = false;
    return r;
}

/* ---- receive ---------------------------------------------------------------------------- */

static bool dst_is_ours(const struct netaddr *d)
{
    if (netaddr_eq(d, &ip6_all_nodes))
        return true;
    if (d->b[0] == 0xFF && d->b[1] == 0x02 && d->b[11] == 1 && d->b[12] == 0xFF) {
        for (int i = 0; i < V6_ADDRS; i++)
            if (addrs[i].used && !memcmp(addrs[i].a.b + 13, d->b + 13, 3))
                return true;
        return false;
    }
    return addr_find(d) != NULL;
}

/* Skips extension headers at the start of a reassembled payload. */
static bool skip_inner_ext(uint8_t *proto, const uint8_t **p, size_t *len)
{
    for (int i = 0; i < IP6_MAX_EXT; i++) {
        if (*proto != NH_DSTOPTS && *proto != NH_ROUTING && *proto != NH_HOPOPTS)
            return true;
        if (*proto == NH_HOPOPTS || *len < 8)
            return false;
        size_t hl = ((size_t)(*p)[1] + 1) * 8;
        if (hl > *len || (*proto == NH_ROUTING && (*p)[3] != 0))
            return false;
        *proto = (*p)[0];
        *p += hl;
        *len -= hl;
    }
    return false;
}

void ip6_input(const uint8_t *eth_src, const uint8_t *eth_dst, const uint8_t *p, size_t len)
{
    UNUSED(eth_dst);
    struct ip6_info ip;
    if (ip6_parse_hdr(p, len, &ip) != IP6_OK) {
        g_net.rx_dropped++;
        return;
    }
    rx6++;
    if (ip6_is_multicast(&ip.src) || !dst_is_ours(&ip.dst))
        return;
    const uint8_t *payload = p + ip.off;
    size_t plen = ip.len;
    uint8_t proto = ip.proto;
    if (ip.frag && (ip.frag_off || ip.frag_more)) {
        struct reasm_key k;
        memset(&k, 0, sizeof k);
        k.v6 = 1;
        k.src = ip.src;
        k.dst = ip.dst;
        k.id = ip.frag_id;
        const uint8_t *whole;
        size_t wlen;
        /* The fragmentable part may be at most 65535 - (unfragmentable
         * part beyond the fixed header) - 8 (the Fragment header). */
        uint32_t max = 65535u - (uint32_t)(ip.unfrag_len - IP6_HDR_LEN) - 8u;
        int r = reasm_input(&g_reasm, &k, ip.frag_off, ip.frag_more, ip.frag_nh, payload, plen, max, time_ms(),
                            &whole, &wlen, &proto);
        if (r != REASM_DONE)
            return;
        payload = whole;
        plen = wlen;
        if (!skip_inner_ext(&proto, &payload, &plen))
            return;
    }
    if (proto == NH_ICMP6) {
        if (plen < 4)
            return;
        if (!net_pf_allows(PF_DIR_IN, &ip.src, &ip.dst, proto, payload, plen))
            return;
        icmp6_input(&ip, eth_src, payload, plen);
        return;
    }
    if (!ip6_is_local(&ip.dst))
        return; /* TCP/UDP only to our (non-tentative) unicast addresses */
    if (!net_pf_allows(PF_DIR_IN, &ip.src, &ip.dst, proto, payload, plen))
        return;
    neigh_learn(&ip.src, eth_src, false);
    if (proto == NH_UDP)
        udp_input2(&ip.src, &ip.dst, payload, plen);
    else if (proto == NH_TCP)
        tcp_input2(&ip.src, &ip.dst, payload, plen);
}

/* ---- timers and start-up ------------------------------------------------------------- */

void ip6_init(void)
{
    memset(addrs, 0, sizeof addrs);
    memset(neigh, 0, sizeof neigh);
}

void ip6_start(void)
{
    /* Link-local address from the MAC (RFC 4862 5.3) */
    struct netaddr ll = { { 0xFE, 0x80 } };
    uint8_t iid[8];
    slaac_eui64(g_net.mac, iid);
    slaac_address(&ll, iid, &ll);
    struct v6addr *e = addr_add(&ll, 64, AF_LL, UINT64_MAX, UINT64_MAX);
    if (e) {
        /* RFC 4862 5.4.2: wait a random 0-1 s before the first probe */
        e->dad_at = time_ms() + net_random32() % 1000;
        log_addr("tentative", e);
    }
    started = true;
}

void ip6_timers(uint64_t now)
{
    if (!started)
        return;
    for (int i = 0; i < V6_ADDRS; i++) {
        struct v6addr *e = &addrs[i];
        if (!e->used)
            continue;
        if (now >= e->valid_until) {
            log_addr("expired", e);
            e->used = false;
            continue;
        }
        if (!(e->flags & AF_TENTATIVE) || now < e->dad_at)
            continue;
        if (e->dad_left > 0) {
            send_ns(&e->a, true);
            e->dad_left--;
            e->dad_at = now + RETRANS_MS;
        } else {
            e->flags &= (uint8_t)~AF_TENTATIVE; /* no answer: the address is ours */
            log_addr("valid", e);
            if ((e->flags & AF_LL) && !rs_sent)
                rs_next = now;
        }
    }
    /* Router solicitation once the link-local address is usable. */
    const struct v6addr *ll = addr_ll();
    if (ll && !ra_seen && rs_sent < MAX_RS && rs_next && now >= rs_next) {
        uint8_t m[16];
        size_t n = nd_build_rs(m, sizeof m, &ll->a, &ip6_all_routers, g_net.mac);
        uint8_t mac[6];
        ip6_multicast_mac(&ip6_all_routers, mac);
        if (n)
            send_raw6(&ll->a, &ip6_all_routers, NH_ICMP6, m, n, 255, mac);
        rs_sent++;
        rs_next = now + RS_INTERVAL_MS;
    }
    /* Incomplete neighbor entries: probe up to 3 times, then forget. */
    for (int i = 0; i < NEIGH_ENTRIES; i++) {
        struct neigh *n = &neigh[i];
        if (!n->used || n->valid || now - n->last_probe < RETRANS_MS)
            continue;
        if (n->probes >= 3) {
            n->used = false;
            continue;
        }
        n->probes++;
        n->last_probe = now;
        send_ns(&n->ip, false);
    }
}

void net_info6(struct aurora_netinfo6 *o)
{
    memset(o, 0, sizeof *o);
    uint64_t now = time_ms();
    o->ipv6_up = ip6_ready();
    o->mtu = mtu6;
    int n = 0;
    for (int i = 0; i < V6_ADDRS && n < 6; i++) {
        const struct v6addr *e = &addrs[i];
        if (!e->used)
            continue;
        memcpy(o->addr[n].addr, e->a.b, 16);
        o->addr[n].prefix_len = e->plen;
        o->addr[n].flags = (uint8_t)(((e->flags & AF_LL) ? 1 : 0) | ((e->flags & AF_SLAAC) ? 2 : 0) |
                                     ((e->flags & AF_TEMP) ? 4 : 0) | ((e->flags & AF_TENTATIVE) ? 8 : 0));
        o->addr[n].valid_s = e->valid_until == UINT64_MAX ? INFINITE_S : (uint32_t)((e->valid_until - now) / 1000);
        o->addr[n].preferred_s = e->pref_until == UINT64_MAX ? INFINITE_S
                                 : e->pref_until > now     ? (uint32_t)((e->pref_until - now) / 1000)
                                                           : 0;
        n++;
    }
    o->naddr = (uint8_t)n;
    o->has_router = now < router_until;
    memcpy(o->router, router.b, 16);
    o->ndns = (uint8_t)ndns6;
    for (int i = 0; i < ndns6; i++)
        memcpy(o->dns[i], dns6[i].b, 16);
    o->rx6 = rx6;
    o->tx6 = tx6;
    o->ns_sent = ns_sent;
    o->na_sent = na_sent;
    o->ra_received = ra_received;
    o->dad_failures = dad_failures;
}
