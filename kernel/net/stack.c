/* Network stack core: Ethernet, ARP, IPv4, ICMP, UDP sockets, DHCP, DNS and
 * the network task. All packet processing happens in the network task;
 * blocking calls run in the caller's task and are woken by it.
 *
 * 1.5: dual-stack sockets (IPv4 addresses as ::ffff:a.b.c.d, IPv6 in
 * net/ipv6.c), IPv4 fragment reassembly (net/frag.c), the packet filter
 * hooks (net/pf.c), AAAA lookups, non-blocking sockets and poll wake-ups. */
#include "net/net_internal.h"
#include "net/frag.h"
#include "net/pf.h"
#include "core/sched.h"
#include "core/time.h"
#include "core/log.h"
#include "core/file.h"
#include "drivers/pci.h"
#include "abi/aurora_abi.h"
#include "core/process.h"
#include "kalloc.h"
#include "lib.h"
#include "core/trace.h"

struct net_config g_net;
static struct task *net_task_ptr;
static uint8_t txbuf[ETH_FRAME_MAX];
static struct netdev ndev; /* 0.8g: the NIC in use */

void net_set_device(const struct netdev *d) { ndev = *d; }
static const uint8_t bcast_mac[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
struct reasm_table g_reasm;
static struct pf g_pf;

const struct net_config *net_info(void) { return &g_net; }
bool net_parse_ip(const char *s, uint32_t *ip) { return ip_parse(s, ip); }
void net_format_ip(uint32_t ip, char *buf, size_t cap) { ip_format(ip, buf, cap); }

const char *net_strerror(int err)
{
    switch (err) {
    case AE_TIMEDOUT: return "timed out";
    case AE_CONNREFUSED: return "connection refused";
    case AE_HOSTUNREACH: return "host unreachable";
    case AE_NETDOWN: return "network is down";
    case AE_NOTFOUND: return "name not found";
    case AE_CONNRESET: return "connection reset";
    case AE_ADDRINUSE: return "address in use";
    case AE_BADF: return "bad socket";
    case AE_INVAL: return "invalid argument";
    case AE_NETUNREACH: return "network unreachable";
    case AE_PERM: return "blocked by the packet filter";
    default: return "network error";
    }
}

void net_wake(const void *obj)
{
    sched_wake_all(obj);
    file_poll_wake();
}

/* ---- Ethernet / ARP --------------------------------------------------------- */

#define ARP_ENTRIES 16
static struct arp_entry { /* named: see D-1.1-12 */
    uint32_t ip;
    uint8_t mac[6];
    uint64_t when;
    bool valid;
} arp[ARP_ENTRIES];
static int arp_wait_obj;

int eth_send(const uint8_t dst[6], uint16_t type, const void *payload, size_t len)
{
    if (len + 14 > ETH_FRAME_MAX)
        return -1;
    memcpy(txbuf, dst, 6);
    memcpy(txbuf + 6, g_net.mac, 6);
    txbuf[12] = (uint8_t)(type >> 8);
    txbuf[13] = (uint8_t)type;
    memcpy(txbuf + 14, payload, len);
    TRACE(AURORA_TRC_NET, AURORA_TR_NET_TX, len + 14, 0);
    if (!ndev.send || ndev.send(txbuf, len + 14)) {
        g_net.tx_errors++;
        return -1;
    }
    g_net.tx_packets++;
    return 0;
}

static bool arp_lookup(uint32_t ip, uint8_t mac[6])
{
    for (int i = 0; i < ARP_ENTRIES; i++)
        if (arp[i].valid && arp[i].ip == ip) {
            memcpy(mac, arp[i].mac, 6);
            return true;
        }
    return false;
}

static void arp_learn(uint32_t ip, const uint8_t mac[6])
{
    if (!ip || ip == IP_BROADCAST)
        return;
    int slot = 0;
    uint64_t oldest = UINT64_MAX;
    for (int i = 0; i < ARP_ENTRIES; i++) {
        if (arp[i].valid && arp[i].ip == ip) {
            slot = i;
            break;
        }
        if (!arp[i].valid) {
            slot = i;
            oldest = 0;
        } else if (oldest && arp[i].when < oldest) {
            oldest = arp[i].when;
            slot = i;
        }
    }
    arp[slot].ip = ip;
    memcpy(arp[slot].mac, mac, 6);
    arp[slot].when = time_ms();
    arp[slot].valid = true;
    sched_wake_all(&arp_wait_obj);
}

static void arp_request(uint32_t ip)
{
    uint8_t p[28];
    p[0] = 0; p[1] = 1; p[2] = 0x08; p[3] = 0x00; p[4] = 6; p[5] = 4; p[6] = 0; p[7] = 1;
    memcpy(p + 8, g_net.mac, 6);
    memcpy(p + 14, &g_net.ip, 4);
    memset(p + 18, 0, 6);
    memcpy(p + 24, &ip, 4);
    eth_send(bcast_mac, ETH_TYPE_ARP, p, sizeof p);
}

static void arp_input(const uint8_t *p, size_t len)
{
    if (len < 28 || p[0] != 0 || p[1] != 1 || p[2] != 0x08 || p[3] != 0 || p[4] != 6 || p[5] != 4)
        return;
    uint16_t op = (uint16_t)(p[6] << 8 | p[7]);
    uint32_t spa, tpa;
    memcpy(&spa, p + 14, 4);
    memcpy(&tpa, p + 24, 4);
    if (g_net.configured && tpa == g_net.ip) {
        arp_learn(spa, p + 8);
        if (op == 1) {
            uint8_t r[28];
            memcpy(r, p, 6);
            r[6] = 0;
            r[7] = 2;
            memcpy(r + 8, g_net.mac, 6);
            memcpy(r + 14, &g_net.ip, 4);
            memcpy(r + 18, p + 8, 6);
            memcpy(r + 24, &spa, 4);
            eth_send(p + 8, ETH_TYPE_ARP, r, sizeof r);
        }
    } else if (op == 2) {
        arp_learn(spa, p + 8);
    }
}

static uint32_t next_hop(uint32_t dst)
{
    if (dst == IP_BROADCAST || !g_net.netmask)
        return dst;
    return ((dst & g_net.netmask) == (g_net.ip & g_net.netmask)) ? dst : g_net.gateway;
}

int arp_resolve(uint32_t dst, uint64_t timeout_ms)
{
    if (!g_net.up)
        return AE_NETDOWN;
    uint32_t hop = next_hop(dst);
    if (hop == IP_BROADCAST)
        return 0;
    uint8_t mac[6];
    uint64_t deadline = time_ms() + timeout_ms;
    while (!arp_lookup(hop, mac)) {
        if (time_ms() >= deadline)
            return AE_HOSTUNREACH;
        arp_request(hop);
        sched_wait_on(&arp_wait_obj, MIN(500ull, deadline - time_ms() + 1));
    }
    return 0;
}

/* 0.8b: non-blocking variant for the network task itself (netlog), which
 * cannot wait for a reply only it would receive. */
int arp_try(uint32_t dst)
{
    static uint64_t last_req;
    if (!g_net.up)
        return AE_NETDOWN;
    uint32_t hop = next_hop(dst);
    uint8_t mac[6];
    if (hop == IP_BROADCAST || arp_lookup(hop, mac))
        return 0;
    if (time_ms() - last_req >= 500) {
        last_req = time_ms();
        arp_request(hop);
    }
    return AE_AGAIN;
}

/* ---- packet filter glue ------------------------------------------------------ */

bool net_pf_allows(int dir, const struct netaddr *src, const struct netaddr *dst, uint8_t proto, const uint8_t *seg,
                   size_t len)
{
    if (!g_pf.enabled)
        return true;
    struct pf_pkt p;
    memset(&p, 0, sizeof p);
    p.dir = (uint8_t)dir;
    p.af = netaddr_is_v4(src) ? 4 : 6;
    p.proto = proto;
    p.src = *src;
    p.dst = *dst;
    if ((proto == IP_PROTO_TCP || proto == IP_PROTO_UDP) && len >= 4) {
        p.sport = (uint16_t)(seg[0] << 8 | seg[1]);
        p.dport = (uint16_t)(seg[2] << 8 | seg[3]);
        if (proto == IP_PROTO_TCP && len >= 14)
            p.tcp_flags = seg[13];
    } else if ((proto == IP_PROTO_ICMP || proto == IP_PROTO_ICMP6) && len >= 8) {
        p.icmp_type = seg[0];
        p.sport = p.dport = (uint16_t)(seg[4] << 8 | seg[5]);
    } else if ((proto == IP_PROTO_ICMP || proto == IP_PROTO_ICMP6) && len >= 1) {
        p.icmp_type = seg[0];
    }
    return pf_test(&g_pf, &p, time_ms()) == PF_PASS;
}

int net_pf_load(const struct aurora_pf_rule *rules, int n, bool default_block)
{
    return pf_load(&g_pf, rules, n, default_block) ? AE_INVAL : 0;
}
void net_pf_enable(bool on)
{
    g_pf.enabled = on;
    if (!on)
        pf_flush_states(&g_pf);
    klog("pf: %s (%d rules, default %s)", on ? "enabled" : "disabled", g_pf.nrules, g_pf.default_block ? "block" : "pass");
}
void net_pf_flush(void) { pf_flush_states(&g_pf); }

void net_pf_status(struct aurora_pf_status *o)
{
    memset(o, 0, sizeof *o);
    o->enabled = g_pf.enabled;
    o->default_block = g_pf.default_block;
    o->nrules = (uint16_t)g_pf.nrules;
    o->nstates = (uint32_t)pf_state_count(&g_pf, time_ms());
    o->passed = g_pf.passed;
    o->blocked = g_pf.blocked;
    o->state_hits = g_pf.state_hits;
    o->states_created = g_pf.states_created;
    o->implicit_passes = g_pf.implicit;
    o->state_table_full = g_pf.state_full;
}

int net_pf_rules(struct aurora_pf_rule *out, int cap)
{
    int n = MIN(cap, g_pf.nrules);
    memcpy(out, g_pf.rules, (size_t)n * sizeof out[0]);
    return n;
}

int net_pf_states(struct aurora_pf_stateinfo *out, int cap)
{
    uint64_t now = time_ms();
    int n = 0;
    for (int i = 0; i < PF_MAX_STATES && n < cap; i++) {
        const struct pf_state *s = &g_pf.states[i];
        if (!s->used || now >= s->expires)
            continue;
        memset(&out[n], 0, sizeof out[n]);
        out[n].proto = s->proto;
        out[n].af = s->af;
        out[n].dir = s->dir;
        out[n].lport = s->lport;
        out[n].rport = s->rport;
        memcpy(out[n].laddr, s->laddr.b, 16);
        memcpy(out[n].raddr, s->raddr.b, 16);
        out[n].packets = s->packets;
        uint64_t left = s->expires - now;
        out[n].expires_ms = left > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)left;
        n++;
    }
    return n;
}

/* ---- IPv4 ---------------------------------------------------------------- */

static uint16_t ip_id = 1;

int ip_send(uint32_t dst, uint8_t proto, const void *payload, size_t len)
{
    if (!g_net.up)
        return AE_NETDOWN;
    if (len + 20 > NET_MTU)
        return AE_MSGSIZE;
    if (g_pf.enabled) {
        struct netaddr s = netaddr_from_v4(g_net.ip), d = netaddr_from_v4(dst);
        if (!net_pf_allows(PF_DIR_OUT, &s, &d, proto, payload, len))
            return AE_PERM;
    }
    uint8_t mac[6];
    uint32_t hop = next_hop(dst);
    if (dst == IP_BROADCAST) {
        memcpy(mac, bcast_mac, 6);
    } else if (!arp_lookup(hop, mac)) {
        arp_request(hop);
        return AE_HOSTUNREACH;
    }
    static uint8_t pkt[NET_MTU];
    uint8_t *h = pkt;
    h[0] = 0x45;
    h[1] = 0;
    uint16_t total = (uint16_t)(20 + len);
    h[2] = (uint8_t)(total >> 8);
    h[3] = (uint8_t)total;
    h[4] = (uint8_t)(ip_id >> 8);
    h[5] = (uint8_t)ip_id;
    ip_id++;
    h[6] = 0x40; /* don't fragment */
    h[7] = 0;
    h[8] = 64;
    h[9] = proto;
    h[10] = h[11] = 0;
    memcpy(h + 12, &g_net.ip, 4);
    memcpy(h + 16, &dst, 4);
    uint16_t c = inet_checksum(h, 20);
    memcpy(h + 10, &c, 2);
    memcpy(pkt + 20, payload, len);
    return eth_send(mac, ETH_TYPE_IP, pkt, total) ? AE_AGAIN : 0;
}

/* ---- dual-stack helpers ------------------------------------------------------ */

bool net_source_for(const struct netaddr *dst, struct netaddr *src)
{
    if (netaddr_is_v4(dst)) {
        if (!g_net.configured)
            return false;
        *src = netaddr_from_v4(g_net.ip);
        return true;
    }
    return ip6_select_source(dst, src);
}

bool net_is_local(const struct netaddr *a)
{
    if (netaddr_is_v4(a))
        return g_net.configured && netaddr_v4(a) == g_net.ip;
    return ip6_is_local(a);
}

int net_send_l4(const struct netaddr *src, const struct netaddr *dst, uint8_t proto, const void *seg, size_t len)
{
    if (netaddr_is_v4(dst)) {
        if (!g_net.configured && netaddr_v4(dst) != IP_BROADCAST)
            return AE_NETDOWN;
        return ip_send(netaddr_v4(dst), proto, seg, len);
    }
    return ip6_send(src, dst, proto, seg, len);
}

int net_resolve_l2(const struct netaddr *dst, uint64_t timeout_ms)
{
    if (netaddr_is_v4(dst)) {
        if (!g_net.configured && netaddr_v4(dst) != IP_BROADCAST)
            return AE_NETDOWN;
        return arp_resolve(netaddr_v4(dst), timeout_ms);
    }
    if (!ip6_ready())
        return AE_NETDOWN;
    return nd_resolve(dst, timeout_ms);
}

uint16_t net_l4_checksum(const struct netaddr *src, const struct netaddr *dst, uint8_t proto, const void *seg,
                         size_t len)
{
    if (netaddr_is_v4(dst))
        return l4_checksum(netaddr_v4(src), netaddr_v4(dst), proto, seg, len);
    return l4_checksum6(src, dst, proto, seg, len);
}

/* ---- ICMP --------------------------------------------------------------- */

#define PING_SLOTS 8
static struct {
    bool used, replied;
    uint16_t id, seq;
    uint32_t ip;
    uint64_t sent, rtt;
} pings[PING_SLOTS];
static uint16_t ping_id = 0x4155;

static void icmp_input(uint32_t src, const uint8_t *p, size_t len)
{
    if (len < 8 || inet_checksum(p, len) != 0)
        return;
    if (p[0] == 8 && p[1] == 0) { /* echo request: answer */
        static uint8_t r[NET_MTU];
        if (len > sizeof r - 20)
            return;
        memcpy(r, p, len);
        r[0] = 0;
        r[2] = r[3] = 0;
        uint16_t c = inet_checksum(r, len);
        memcpy(r + 2, &c, 2);
        ip_send(src, IP_PROTO_ICMP, r, len);
    } else if (p[0] == 0 && p[1] == 0) { /* echo reply */
        uint16_t id = (uint16_t)(p[4] << 8 | p[5]), seq = (uint16_t)(p[6] << 8 | p[7]);
        for (int i = 0; i < PING_SLOTS; i++) {
            if (pings[i].used && !pings[i].replied && pings[i].id == id && pings[i].seq == seq && pings[i].ip == src) {
                pings[i].replied = true;
                pings[i].rtt = time_ms() - pings[i].sent;
                sched_wake_all(&pings[i]);
            }
        }
    }
}

int net_ping(uint32_t ip, uint16_t seq, uint64_t timeout_ms, uint64_t *rtt_ms)
{
    if (!g_net.configured)
        return AE_NETDOWN;
    int r = arp_resolve(ip, MIN(timeout_ms, 3000ull));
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
    pings[slot].used = true;
    pings[slot].replied = false;
    pings[slot].id = ping_id++;
    pings[slot].seq = seq;
    pings[slot].ip = ip;
    uint8_t m[64];
    memset(m, 0, sizeof m);
    m[0] = 8;
    m[4] = (uint8_t)(pings[slot].id >> 8);
    m[5] = (uint8_t)pings[slot].id;
    m[6] = (uint8_t)(seq >> 8);
    m[7] = (uint8_t)seq;
    memcpy(m + 8, "Aurora ping payload 0123456789abcdefghijklmnopqrstuvwxyz", 56);
    uint16_t c = inet_checksum(m, sizeof m);
    memcpy(m + 2, &c, 2);
    pings[slot].sent = time_ms();
    r = ip_send(ip, IP_PROTO_ICMP, m, sizeof m);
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

/* ---- UDP and the socket table ------------------------------------------- */

#define MAX_SOCKETS 64
#define DGRAM_QUEUE 16
#define DGRAM_QBYTES (192u * 1024u)
#define DGRAM_MAX 65507u /* largest IPv4 UDP payload (after reassembly) */
#define UDP_SEND_MAX4 1472u
#define UDP_SEND_MAX6 1452u
#define EPHEMERAL_LO 49152u

struct datagram {
    struct netaddr ip;
    uint16_t port;
    uint32_t len;
    uint8_t *data; /* kmalloc'd */
};

struct socket {
    bool used;
    uint8_t type;
    uint8_t family;
    bool v6only, connected, reuse, shut_rd;
    struct netaddr laddr; /* any (::) unless bound to an address */
    uint16_t lport;
    struct netaddr raddr; /* UDP connect() */
    uint16_t rport;
    struct tcb *tcb;
    struct datagram q[DGRAM_QUEUE];
    int qh, qn;
    uint32_t qbytes;
    uint32_t dropped;
};

static struct socket socks[MAX_SOCKETS];

static struct socket *sock_get(int s)
{
    return (s >= 0 && s < MAX_SOCKETS && socks[s].used) ? &socks[s] : NULL;
}

int sock_count(void)
{
    int n = 0;
    for (int i = 0; i < MAX_SOCKETS; i++)
        n += socks[i].used;
    return n;
}

int sock_family(int s)
{
    struct socket *k = sock_get(s);
    return k ? k->family : AE_BADF;
}

static bool udp_port_used(uint16_t port)
{
    for (int i = 0; i < MAX_SOCKETS; i++)
        if (socks[i].used && socks[i].type == AURORA_SOCK_UDP && socks[i].lport == port)
            return true;
    return false;
}

static uint16_t pick_ephemeral(bool tcp)
{
    /* RFC 6056 algorithm 1: a random port, probing upwards on collision. */
    uint32_t span = 65536u - EPHEMERAL_LO;
    uint32_t start = net_random32() % span;
    for (uint32_t i = 0; i < span; i++) {
        uint16_t p = (uint16_t)(EPHEMERAL_LO + (start + i) % span);
        if (tcp ? !tcp_port_in_use(p) : !udp_port_used(p))
            return p;
    }
    return 0;
}

static void dgram_free(struct socket *k)
{
    for (int i = 0; i < k->qn; i++)
        kfree(k->q[(k->qh + i) % DGRAM_QUEUE].data);
    k->qn = 0;
    k->qh = 0;
    k->qbytes = 0;
}

int sock_open2(int family, uint32_t type)
{
    if (!g_net.up)
        return AE_NETDOWN;
    if (type != AURORA_SOCK_TCP && type != AURORA_SOCK_UDP)
        return AE_INVAL;
    if (family != AURORA_AF_INET && family != AURORA_AF_INET6)
        return AE_AFNOSUPPORT;
    for (int i = 0; i < MAX_SOCKETS; i++) {
        if (!socks[i].used) {
            memset(&socks[i], 0, sizeof socks[i]);
            socks[i].used = true;
            socks[i].type = (uint8_t)type;
            socks[i].family = (uint8_t)family;
            if (family == AURORA_AF_INET)
                socks[i].laddr = netaddr_from_v4(0);
            if (type == AURORA_SOCK_TCP) {
                socks[i].tcb = tcp_open();
                if (!socks[i].tcb) {
                    socks[i].used = false;
                    return AE_PROCLIM;
                }
                tcp_set_family(socks[i].tcb, family == AURORA_AF_INET, false);
            }
            return i;
        }
    }
    return AE_PROCLIM;
}

int sock_open(uint32_t type) { return sock_open2(AURORA_AF_INET, type); }

/* An address is usable by a socket of this family (v4 sockets: mapped
 * addresses only; v6-only sockets: no mapped addresses). */
static bool family_ok(const struct socket *k, const struct netaddr *a)
{
    bool v4 = netaddr_is_v4(a);
    if (k->family == AURORA_AF_INET)
        return v4;
    if (k->v6only)
        return !v4;
    return true;
}

int sock_bind2(int s, const struct netaddr *a, uint16_t port)
{
    struct socket *k = sock_get(s);
    if (!k)
        return AE_BADF;
    if (k->lport)
        return AE_INVAL;
    if (!netaddr_is_any(a) && !family_ok(k, a))
        return AE_AFNOSUPPORT;
    if (!netaddr_is_any(a) && !net_is_local(a))
        return AE_ADDRNOTAVAIL;
    if (k->type == AURORA_SOCK_TCP) {
        int r = tcp_bind(k->tcb, a, port);
        if (r == 0) {
            k->laddr = *a;
            uint16_t lp;
            tcp_names(k->tcb, NULL, &lp, NULL, NULL);
            k->lport = lp;
        }
        return r;
    }
    if (port == 0)
        port = pick_ephemeral(false);
    else if (udp_port_used(port))
        return AE_ADDRINUSE;
    if (!port)
        return AE_ADDRINUSE;
    k->laddr = *a;
    k->lport = port;
    return 0;
}

int sock_bind(int s, uint16_t port)
{
    struct socket *k = sock_get(s);
    if (!k || k->type != AURORA_SOCK_UDP)
        return AE_BADF;
    if (port == 0)
        return AE_ADDRINUSE;
    struct netaddr any = k->family == AURORA_AF_INET ? netaddr_from_v4(0) : ip6_unspecified;
    return sock_bind2(s, &any, port);
}

static void udp_autobind(struct socket *k)
{
    if (!k->lport)
        k->lport = pick_ephemeral(false);
}

static int udp_send_raw(const struct netaddr *src, uint16_t sport, const struct netaddr *dst, uint16_t dport,
                        const void *buf, size_t len)
{
    size_t max = netaddr_is_v4(dst) ? UDP_SEND_MAX4 : UDP_SEND_MAX6;
    if (len > max)
        return AE_MSGSIZE;
    static uint8_t seg[8 + UDP_SEND_MAX4];
    seg[0] = (uint8_t)(sport >> 8);
    seg[1] = (uint8_t)sport;
    seg[2] = (uint8_t)(dport >> 8);
    seg[3] = (uint8_t)dport;
    uint16_t ul = (uint16_t)(8 + len);
    seg[4] = (uint8_t)(ul >> 8);
    seg[5] = (uint8_t)ul;
    seg[6] = seg[7] = 0;
    memcpy(seg + 8, buf, len);
    uint16_t c = net_l4_checksum(src, dst, IP_PROTO_UDP, seg, ul);
    if (c == 0)
        c = 0xFFFF;
    memcpy(seg + 6, &c, 2);
    return net_send_l4(src, dst, IP_PROTO_UDP, seg, ul);
}

long sock_sendto2(int s, const void *buf, uint64_t len, const struct netaddr *dst, uint16_t port, int flags)
{
    UNUSED(flags);
    struct socket *k = sock_get(s);
    if (!k)
        return AE_BADF;
    if (k->type == AURORA_SOCK_TCP)
        return sock_send2(s, buf, len, flags);
    struct netaddr to;
    if (dst) {
        to = *dst;
    } else {
        if (!k->connected)
            return AE_NOTCONN;
        to = k->raddr;
        port = k->rport;
    }
    if (port == 0)
        return AE_INVAL;
    if (!family_ok(k, &to))
        return AE_AFNOSUPPORT;
    if (len > (netaddr_is_v4(&to) ? UDP_SEND_MAX4 : UDP_SEND_MAX6))
        return AE_MSGSIZE;
    struct netaddr src;
    if (!netaddr_is_any(&k->laddr))
        src = k->laddr;
    else if (netaddr_is_v4(&to) && netaddr_v4(&to) == IP_BROADCAST)
        src = netaddr_from_v4(g_net.ip);
    else if (!net_source_for(&to, &src))
        return netaddr_is_v4(&to) ? AE_NETDOWN : AE_NETUNREACH;
    udp_autobind(k);
    int r = net_resolve_l2(&to, 3000);
    if (r)
        return r;
    r = udp_send_raw(&src, k->lport, &to, port, buf, (size_t)len);
    return r ? r : (long)len;
}

long sock_sendto(int s, const void *buf, uint64_t len, uint32_t ip, uint16_t port)
{
    struct socket *k = sock_get(s);
    if (!k || k->type != AURORA_SOCK_UDP)
        return AE_BADF;
    if (len > UDP_SEND_MAX4 || port == 0)
        return AE_INVAL;
    if (!g_net.configured && ip != IP_BROADCAST)
        return AE_NETDOWN;
    struct netaddr to = netaddr_from_v4(ip);
    return sock_sendto2(s, buf, len, &to, port, 0);
}

long sock_recvfrom2(int s, void *buf, uint64_t len, struct netaddr *from, uint16_t *port, uint64_t timeout_ms,
                    int flags)
{
    struct socket *k = sock_get(s);
    if (!k)
        return AE_BADF;
    if (k->type == AURORA_SOCK_TCP) {
        if (from || port)
            tcp_names(k->tcb, NULL, NULL, from, port);
        return tcp_recv(k->tcb, buf, len, timeout_ms, (flags & SOCKF_NONBLOCK) != 0, (flags & SOCKF_PEEK) != 0);
    }
    udp_autobind(k);
    uint64_t deadline = time_ms() + (timeout_ms ? timeout_ms : 1ull << 40);
    while (k->qn == 0) {
        if (k->shut_rd)
            return 0;
        if (flags & SOCKF_NONBLOCK)
            return AE_AGAIN;
        uint64_t now = time_ms();
        if (now >= deadline)
            return AE_TIMEDOUT;
        struct task *t = sched_current();
        if (t->proc && process_kill_pending(t->proc))
            return AE_INTR;
        if (task_interrupted(t))
            return AE_INTR;
        sched_wait_on(k, deadline - now);
        if (!sock_get(s))
            return AE_BADF;
    }
    struct datagram *d = &k->q[k->qh];
    uint64_t n = MIN(len, (uint64_t)d->len);
    memcpy(buf, d->data, n);
    if (from)
        *from = d->ip;
    if (port)
        *port = d->port;
    if (!(flags & SOCKF_PEEK)) {
        k->qbytes -= d->len;
        kfree(d->data);
        d->data = NULL;
        k->qh = (k->qh + 1) % DGRAM_QUEUE;
        k->qn--;
    }
    return (long)n;
}

long sock_recvfrom(int s, void *buf, uint64_t len, uint32_t *ip, uint16_t *port, uint64_t timeout_ms)
{
    struct socket *k = sock_get(s);
    if (!k || k->type != AURORA_SOCK_UDP)
        return AE_BADF;
    struct netaddr from;
    long r = sock_recvfrom2(s, buf, len, &from, port, timeout_ms, 0);
    if (r >= 0 && ip)
        *ip = netaddr_is_v4(&from) ? netaddr_v4(&from) : 0;
    return r;
}

void udp_input2(const struct netaddr *src, const struct netaddr *dst, const uint8_t *p, size_t len)
{
    if (len < 8)
        return;
    uint16_t sport = (uint16_t)(p[0] << 8 | p[1]), dport = (uint16_t)(p[2] << 8 | p[3]);
    uint32_t ul = (uint32_t)(p[4] << 8 | p[5]);
    bool v4 = netaddr_is_v4(src);
    if (!v4 && ul == 0 && len > 65535)
        ul = (uint32_t)len; /* jumbogram length (not produced here) */
    if (ul < 8 || ul > len)
        return;
    uint16_t c;
    memcpy(&c, p + 6, 2);
    if (!v4 && c == 0) {
        g_net.rx_dropped++; /* RFC 8200 8.1: a zero UDP checksum is invalid over IPv6 */
        return;
    }
    if (c && net_l4_checksum(src, dst, IP_PROTO_UDP, p, ul) != 0) {
        g_net.rx_dropped++;
        return;
    }
    struct socket *best = NULL;
    for (int i = 0; i < MAX_SOCKETS; i++) {
        struct socket *k = &socks[i];
        if (!k->used || k->type != AURORA_SOCK_UDP || k->lport != dport || k->shut_rd)
            continue;
        if (!family_ok(k, src))
            continue;
        if (!netaddr_is_any(&k->laddr) && !netaddr_eq(&k->laddr, dst))
            continue;
        if (k->connected && (k->rport != sport || !netaddr_eq(&k->raddr, src)))
            continue;
        if (!best || k->connected || !netaddr_is_any(&k->laddr))
            best = k; /* the more specific socket wins */
    }
    if (!best)
        return;
    struct socket *k = best;
    uint32_t dl = MIN(ul - 8, DGRAM_MAX);
    if (k->qn >= DGRAM_QUEUE || k->qbytes + dl > DGRAM_QBYTES) {
        k->dropped++; /* queue full: drop the newest datagram */
        return;
    }
    uint8_t *data = kmalloc(dl ? dl : 1);
    if (!data) {
        k->dropped++;
        return;
    }
    memcpy(data, p + 8, dl);
    struct datagram *d = &k->q[(k->qh + k->qn) % DGRAM_QUEUE];
    d->ip = *src;
    d->port = sport;
    d->len = dl;
    d->data = data;
    k->qbytes += dl;
    k->qn++;
    net_wake(k);
}

/* ---- TCP socket calls ------------------------------------------------------ */

int sock_connect2(int s, const struct netaddr *a, uint16_t port, uint64_t timeout_ms, int flags)
{
    struct socket *k = sock_get(s);
    if (!k)
        return AE_BADF;
    if (!family_ok(k, a))
        return AE_AFNOSUPPORT;
    if (k->type == AURORA_SOCK_UDP) {
        if (netaddr_is_any(a)) { /* AF_UNSPEC-like: dissolve the association */
            k->connected = false;
            return 0;
        }
        udp_autobind(k);
        k->raddr = *a;
        k->rport = port;
        k->connected = true;
        return 0;
    }
    if (netaddr_is_v4(a) ? !g_net.configured : !ip6_ready())
        return AE_NETDOWN;
    bool nonblock = (flags & SOCKF_NONBLOCK) != 0;
    if (!nonblock) {
        int r = net_resolve_l2(a, MIN(timeout_ms, 3000ull));
        if (r)
            return r;
    }
    int r = tcp_connect2(k->tcb, a, port, timeout_ms, nonblock);
    uint16_t lp;
    tcp_names(k->tcb, NULL, &lp, NULL, NULL);
    k->lport = lp;
    return r;
}

int sock_connect(int s, uint32_t ip, uint16_t port, uint64_t timeout_ms)
{
    struct socket *k = sock_get(s);
    if (!k || k->type != AURORA_SOCK_TCP)
        return AE_BADF;
    if (!g_net.configured)
        return AE_NETDOWN;
    struct netaddr a = netaddr_from_v4(ip);
    return sock_connect2(s, &a, port, timeout_ms, 0);
}

int sock_listen(int s, int backlog)
{
    struct socket *k = sock_get(s);
    if (!k)
        return AE_BADF;
    if (k->type != AURORA_SOCK_TCP)
        return AE_OPNOTSUPP;
    if (!k->lport) {
        struct netaddr any = k->family == AURORA_AF_INET ? netaddr_from_v4(0) : ip6_unspecified;
        int r = sock_bind2(s, &any, 0);
        if (r)
            return r;
    }
    return tcp_listen(k->tcb, backlog);
}

int sock_accept(int s, struct netaddr *peer, uint16_t *pport, int flags)
{
    struct socket *k = sock_get(s);
    if (!k)
        return AE_BADF;
    if (k->type != AURORA_SOCK_TCP)
        return AE_OPNOTSUPP;
    int slot = -1;
    for (int i = 0; i < MAX_SOCKETS && slot < 0; i++)
        if (!socks[i].used)
            slot = i;
    if (slot < 0)
        return AE_MFILE;
    int err = 0;
    struct tcb *c = tcp_accept(k->tcb, (flags & SOCKF_NONBLOCK) != 0, &err);
    if (!c)
        return err;
    struct socket *n = &socks[slot];
    if (n->used) { /* taken while we slept: find another */
        slot = -1;
        for (int i = 0; i < MAX_SOCKETS && slot < 0; i++)
            if (!socks[i].used)
                slot = i;
        if (slot < 0) {
            tcp_close(c);
            return AE_MFILE;
        }
        n = &socks[slot];
    }
    memset(n, 0, sizeof *n);
    n->used = true;
    n->type = AURORA_SOCK_TCP;
    n->family = k->family;
    n->v6only = k->v6only;
    n->tcb = c;
    tcp_names(c, &n->laddr, &n->lport, peer, pport);
    return slot;
}

long sock_send2(int s, const void *buf, uint64_t len, int flags)
{
    struct socket *k = sock_get(s);
    if (!k)
        return AE_BADF;
    if (k->type == AURORA_SOCK_UDP)
        return sock_sendto2(s, buf, len, NULL, 0, flags);
    return tcp_send(k->tcb, buf, len, (flags & SOCKF_NONBLOCK) != 0);
}

long sock_send(int s, const void *buf, uint64_t len)
{
    struct socket *k = sock_get(s);
    if (!k || k->type != AURORA_SOCK_TCP)
        return AE_BADF;
    return sock_send2(s, buf, len, 0);
}

long sock_recv2(int s, void *buf, uint64_t len, uint64_t timeout_ms, int flags)
{
    return sock_recvfrom2(s, buf, len, NULL, NULL, timeout_ms, flags);
}

long sock_recv(int s, void *buf, uint64_t len, uint64_t timeout_ms)
{
    return sock_recv2(s, buf, len, timeout_ms, 0);
}

int sock_poll(int s)
{
    struct socket *k = sock_get(s);
    if (!k)
        return 4;
    if (k->type == AURORA_SOCK_UDP)
        return (k->qn || k->shut_rd ? 1 : 0) | 2;
    return k->tcb ? tcp_poll(k->tcb) : 4;
}

int sock_name(int s, int peer, struct netaddr *a, uint16_t *port)
{
    struct socket *k = sock_get(s);
    if (!k)
        return AE_BADF;
    if (k->type == AURORA_SOCK_TCP) {
        struct netaddr ra;
        uint16_t rp;
        tcp_names(k->tcb, peer ? NULL : a, peer ? NULL : port, &ra, &rp);
        if (peer) {
            if (!rp)
                return AE_NOTCONN;
            *a = ra;
            *port = rp;
        }
        return 0;
    }
    if (peer) {
        if (!k->connected)
            return AE_NOTCONN;
        *a = k->raddr;
        *port = k->rport;
        return 0;
    }
    *a = k->laddr;
    *port = k->lport;
    return 0;
}

long sock_option(int s, int op, int64_t value, void *out)
{
    struct socket *k = sock_get(s);
    if (!k)
        return AE_BADF;
    bool set = (op & 0x100) != 0;
    switch (op & 0xFF) {
    case AURORA_SO_ERROR:
        if (set)
            return AE_INVAL;
        return k->tcb ? tcp_take_error(k->tcb) : 0;
    case AURORA_SO_V6ONLY:
        if (!set)
            return k->family == AURORA_AF_INET ? 0 : k->v6only;
        if (k->family != AURORA_AF_INET6)
            return AE_NOPROTOOPT;
        if (k->lport)
            return AE_INVAL;
        k->v6only = value != 0;
        if (k->tcb)
            tcp_set_family(k->tcb, false, k->v6only);
        return 0;
    case AURORA_SO_REUSEADDR:
        if (set)
            k->reuse = value != 0;
        return set ? 0 : k->reuse;
    case AURORA_SO_NODELAY:
    case AURORA_SO_KEEPALIVE:
        return 0; /* accepted (see aurora_abi.h) */
    case AURORA_SO_RCVBUF:
    case AURORA_SO_SNDBUF:
        return set ? 0 : (k->type == AURORA_SOCK_TCP ? 131072 : (long)DGRAM_QBYTES);
    case AURORA_SO_TYPE:
        return k->type;
    case AURORA_SO_NREAD:
        if (k->type == AURORA_SOCK_TCP)
            return (long)tcp_readable(k->tcb);
        return k->qn ? (long)k->q[k->qh].len : 0;
    case AURORA_SO_TCPINFO:
        if (k->type != AURORA_SOCK_TCP || !out)
            return AE_NOPROTOOPT;
        tcp_info(k->tcb, out);
        return 0;
    default:
        return AE_NOPROTOOPT;
    }
}

int sock_shutdown(int s, int how)
{
    struct socket *k = sock_get(s);
    if (!k)
        return AE_BADF;
    if (how < 0 || how > 2)
        return AE_INVAL;
    if (k->type == AURORA_SOCK_UDP) {
        if (how != 1) {
            k->shut_rd = true;
            net_wake(k);
        }
        return 0;
    }
    return tcp_shutdown(k->tcb, how);
}

int sock_close(int s)
{
    struct socket *k = sock_get(s);
    if (!k)
        return AE_BADF;
    if (k->tcb)
        tcp_close(k->tcb); /* the TCB lingers until the FIN handshake ends */
    dgram_free(k);
    k->used = false;
    net_wake(k);
    return 0;
}

/* ---- IP receive ------------------------------------------------------------ */

static void l4_dispatch4(uint32_t src, uint32_t dst, uint8_t proto, const uint8_t *payload, size_t plen)
{
    struct netaddr s = netaddr_from_v4(src), d = netaddr_from_v4(dst);
    if (!net_pf_allows(PF_DIR_IN, &s, &d, proto, payload, plen))
        return;
    switch (proto) {
    case IP_PROTO_ICMP: icmp_input(src, payload, plen); break;
    case IP_PROTO_UDP: udp_input2(&s, &d, payload, plen); break;
    case IP_PROTO_TCP: tcp_input2(&s, &d, payload, plen); break;
    default: break;
    }
}

static void ip_input(const uint8_t *eth_src, const uint8_t *p, size_t len)
{
    if (len < 20 || (p[0] >> 4) != 4)
        return;
    size_t ihl = (size_t)(p[0] & 0x0F) * 4;
    uint16_t total = (uint16_t)(p[2] << 8 | p[3]);
    if (ihl < 20 || total < ihl || total > len || inet_checksum(p, ihl) != 0) {
        g_net.rx_dropped++;
        return;
    }
    uint32_t src, dst;
    memcpy(&src, p + 12, 4);
    memcpy(&dst, p + 16, 4);
    bool for_us = dst == IP_BROADCAST || (g_net.configured && dst == g_net.ip) || !g_net.configured;
    if (!for_us)
        return;
    if (g_net.configured && g_net.netmask && (src & g_net.netmask) == (g_net.ip & g_net.netmask))
        arp_learn(src, eth_src);
    const uint8_t *payload = p + ihl;
    size_t plen = total - ihl;
    uint8_t proto = p[9];
    uint16_t frag = (uint16_t)(p[6] << 8 | p[7]);
    if ((frag & 0x2000) || (frag & 0x1FFF)) {
        /* 1.5: reassembly (net/frag.c) */
        struct reasm_key k;
        memset(&k, 0, sizeof k);
        k.v6 = 0;
        k.proto = proto;
        k.src = netaddr_from_v4(src);
        k.dst = netaddr_from_v4(dst);
        k.id = (uint32_t)(p[4] << 8 | p[5]);
        const uint8_t *whole;
        size_t wlen;
        int r = reasm_input(&g_reasm, &k, (uint32_t)(frag & 0x1FFF) * 8, (frag & 0x2000) != 0, proto, payload, plen,
                            65535u - (uint32_t)ihl, time_ms(), &whole, &wlen, &proto);
        if (r != REASM_DONE) {
            if (r < 0 && r != REASM_E_DUPLICATE)
                g_net.rx_dropped++;
            return;
        }
        payload = whole;
        plen = wlen;
    }
    l4_dispatch4(src, dst, proto, payload, plen);
}

static void net_rx(const uint8_t *f, size_t len)
{
    if (len < 14)
        return;
    TRACE(AURORA_TRC_NET, AURORA_TR_NET_RX, len, 0);
    g_net.rx_packets++;
    if (memcmp(f, g_net.mac, 6) && memcmp(f, bcast_mac, 6) && !ip6_wants_mac(f))
        return;
    uint16_t type = (uint16_t)(f[12] << 8 | f[13]);
    if (type == ETH_TYPE_ARP)
        arp_input(f + 14, len - 14);
    else if (type == ETH_TYPE_IP)
        ip_input(f + 6, f + 14, len - 14);
    else if (type == ETH_TYPE_IPV6)
        ip6_input(f + 6, f, f + 14, len - 14);
}

/* ---- DHCP (runs inside the network task) -------------------------------- */

enum { DH_IDLE, DH_DISCOVER, DH_REQUEST, DH_BOUND, DH_FAILED };
static int dh_state = DH_IDLE;
static int dh_sock = -1;
static uint32_t dh_xid, dh_offer_ip, dh_server;
static uint64_t dh_next;
static int dh_tries;
static int dh_waiters;

static void dhcp_send(uint8_t type)
{
    static uint8_t m[320];
    size_t n = dhcp_build(m, sizeof m, type, dh_xid, g_net.mac, type == DHCP_REQUEST ? dh_offer_ip : 0,
                          type == DHCP_REQUEST ? dh_server : 0);
    /* The checksum's source must be the one ip_send() writes: g_net.ip.
     * That is 0 for the first lease, but still the old address when the
     * lease is renewed (net_dhcp, and net_resume after S3); a pseudo-header
     * of 0 there gave every DISCOVER a bad UDP checksum (merge 1.4+1.5). */
    struct netaddr src = netaddr_from_v4(g_net.ip), dst = netaddr_from_v4(IP_BROADCAST);
    udp_send_raw(&src, 68, &dst, 67, m, n);
}

static void dhcp_start(void)
{
    if (dh_sock < 0) {
        dh_sock = sock_open(AURORA_SOCK_UDP);
        if (dh_sock >= 0)
            socks[dh_sock].lport = 68;
    }
    net_random_bytes(&dh_xid, sizeof dh_xid);
    dh_state = DH_DISCOVER;
    dh_tries = 0;
    dh_next = 0;
}

static void dhcp_tick(uint64_t now)
{
    if (dh_sock < 0 || (dh_state != DH_DISCOVER && dh_state != DH_REQUEST))
        return;
    struct socket *k = &socks[dh_sock];
    while (k->qn) {
        struct datagram *d = &k->q[k->qh];
        struct dhcp_info info;
        bool ok = dhcp_parse(d->data, d->len, dh_xid, g_net.mac, &info) == 0;
        k->qbytes -= d->len;
        kfree(d->data);
        d->data = NULL;
        k->qh = (k->qh + 1) % DGRAM_QUEUE;
        k->qn--;
        if (!ok)
            continue;
        if (dh_state == DH_DISCOVER && info.type == DHCP_OFFER) {
            dh_offer_ip = info.yiaddr;
            dh_server = info.server_id;
            dh_state = DH_REQUEST;
            dh_tries = 0;
            dhcp_send(DHCP_REQUEST);
            dh_next = now + 2000;
        } else if (dh_state == DH_REQUEST && info.type == DHCP_ACK) {
            g_net.ip = info.yiaddr;
            g_net.netmask = info.netmask ? info.netmask : IPV4(255, 255, 255, 0);
            g_net.gateway = info.router;
            g_net.dns = info.dns;
            g_net.configured = true;
            dh_state = DH_BOUND;
            char a[16], gw[16], dns[16];
            ip_format(g_net.ip, a, sizeof a);
            ip_format(g_net.gateway, gw, sizeof gw);
            ip_format(g_net.dns, dns, sizeof dns);
            klog("net: DHCP lease %s gateway %s dns %s (lease %us)", a, gw, dns, info.lease_s);
            TEST_EVENT("NET_UP ip=%s gw=%s dns=%s", a, gw, dns);
            sched_wake_all(&dh_waiters);
            return;
        } else if (dh_state == DH_REQUEST && info.type == DHCP_NAK) {
            dh_state = DH_DISCOVER;
            dh_next = 0;
        }
    }
    if (now >= dh_next) {
        if (++dh_tries > 6) {
            dh_state = DH_FAILED;
            klog("net: DHCP failed (no server answered)");
            sched_wake_all(&dh_waiters);
            return;
        }
        dhcp_send(dh_state == DH_DISCOVER ? DHCP_DISCOVER : DHCP_REQUEST);
        dh_next = now + 1000ull * (uint64_t)dh_tries;
    }
}

int net_dhcp(uint64_t timeout_ms)
{
    if (!g_net.up)
        return AE_NETDOWN;
    if (dh_state != DH_DISCOVER && dh_state != DH_REQUEST) {
        g_net.configured = false;
        dhcp_start();
        sched_wake(net_task_ptr);
    }
    uint64_t deadline = time_ms() + timeout_ms;
    while (dh_state == DH_DISCOVER || dh_state == DH_REQUEST) {
        uint64_t now = time_ms();
        if (now >= deadline)
            return AE_TIMEDOUT;
        sched_wait_on(&dh_waiters, deadline - now);
    }
    return g_net.configured ? 0 : AE_TIMEDOUT;
}

void net_resume(void)
{
    if (!g_net.up || !net_task_ptr)
        return;
    dhcp_start();
    sched_wake(net_task_ptr);
}

/* ---- DNS ---------------------------------------------------------------- */

int net_resolve2(const char *name, uint16_t qtype, const struct netaddr *server, uint16_t port, struct netaddr *out,
                 int max, uint64_t timeout_ms)
{
    if (max <= 0 || (qtype != DNS_TYPE_A && qtype != DNS_TYPE_AAAA))
        return AE_INVAL;
    struct netaddr lit;
    if (netaddr_parse(name, &lit)) {
        if (netaddr_is_v4(&lit) != (qtype == DNS_TYPE_A))
            return AE_NOTFOUND;
        out[0] = lit;
        return 1;
    }
    if (!strcmp(name, "localhost")) {
        if (qtype == DNS_TYPE_A) {
            out[0] = netaddr_from_v4(IPV4(127, 0, 0, 1));
        } else {
            memset(&out[0], 0, sizeof out[0]);
            out[0].b[15] = 1;
        }
        return 1;
    }
    struct netaddr srv;
    if (server) {
        srv = *server;
    } else if (g_net.configured && g_net.dns) {
        srv = netaddr_from_v4(g_net.dns);
    } else if (!ip6_dns_server(&srv)) {
        return (g_net.configured || ip6_ready()) ? AE_NOTFOUND : AE_NETDOWN;
    }
    if (!port)
        port = 53;
    if (netaddr_is_v4(&srv) ? !g_net.configured : !ip6_ready())
        return AE_NETDOWN;
    int s = sock_open2(AURORA_AF_INET6, AURORA_SOCK_UDP);
    if (s < 0)
        return s;
    uint8_t q[300];
    static uint8_t resp[4096];
    int r = AE_TIMEDOUT;
    uint64_t per_try = MAX(timeout_ms / 3, 500ull);
    for (int attempt = 0; attempt < 3 && r == AE_TIMEDOUT; attempt++) {
        uint16_t id = (uint16_t)net_random32();
        int qlen = dns_build_query_type(q, sizeof q, id, name, qtype);
        if (qlen < 0) {
            r = AE_INVAL;
            break;
        }
        long sr = sock_sendto2(s, q, (uint64_t)qlen, &srv, port, 0);
        if (sr < 0) {
            r = (int)sr;
            break;
        }
        uint64_t deadline = time_ms() + per_try;
        for (;;) {
            uint64_t now = time_ms();
            if (now >= deadline)
                break;
            struct netaddr from;
            uint16_t fport;
            long n = sock_recvfrom2(s, resp, sizeof resp, &from, &fport, deadline - now, 0);
            if (n < 0)
                break;
            if (!netaddr_eq(&from, &srv) || fport != port)
                continue;
            int d = dns_parse_addrs(resp, (size_t)n, id, qtype, out, max);
            if (d == DNS_E_MISMATCH)
                continue; /* a late answer to an earlier attempt */
            r = d > 0 ? d : AE_NOTFOUND;
            break;
        }
    }
    sock_close(s);
    return r;
}

int net_resolve_via(const char *name, uint32_t server, uint16_t port, uint32_t *ip, uint64_t timeout_ms)
{
    if (ip_parse(name, ip))
        return 0;
    if (!strcmp(name, "localhost")) {
        *ip = IPV4(127, 0, 0, 1);
        return 0;
    }
    if (!g_net.configured)
        return AE_NETDOWN;
    if (!server)
        return AE_NOTFOUND;
    struct netaddr srv = netaddr_from_v4(server), a;
    int r = net_resolve2(name, DNS_TYPE_A, &srv, port, &a, 1, timeout_ms);
    if (r < 0)
        return r;
    *ip = netaddr_v4(&a);
    return 0;
}

int net_resolve(const char *name, uint32_t *ip, uint64_t timeout_ms)
{
    return net_resolve_via(name, g_net.dns, 53, ip, timeout_ms);
}

/* ---- the network task --------------------------------------------------- */

static void net_main(void *arg)
{
    UNUSED(arg);
    dhcp_start();
    ip6_start();
    uint64_t last_slow = 0;
    for (;;) {
        ndev.poll(net_rx);
        uint64_t now = time_ms();
        dhcp_tick(now);
        tcp_timers(now);
        ip6_timers(now);
        if (now - last_slow >= 1000) {
            last_slow = now;
            reasm_expire(&g_reasm, now);
            pf_expire(&g_pf, now);
        }
        netlog_poll();
        if (ndev.wait)
            ndev.wait(4);
        else
            sched_sleep_ms(4); /* poll at roughly the timer rate */
    }
}

#ifdef AURORA_FUZZ
/* 0.9d: host fuzzer entry. Overwrites the destination MAC so the frame
 * always reaches ip_input, then runs the real receive path. */
void net_rx_fuzz(const uint8_t *frame, size_t len);
void net_rx_fuzz(const uint8_t *frame, size_t len)
{
    static uint8_t buf[ETH_FRAME_MAX];
    if (len > sizeof buf)
        len = sizeof buf;
    memcpy(buf, frame, len);
    if (len >= 6)
        memset(buf, 0, 6); /* g_net.mac is zero in the harness */
    net_rx(buf, len);
}

/* 1.5 host fuzzer entry (tools/fuzz/harness/fuzz_net6.c): the real
 * receive path, with the frame's destination MAC set to ours. */
void net_rx_fuzz6(const uint8_t *frame, size_t len);
void net_rx_fuzz6(const uint8_t *frame, size_t len)
{
    static uint8_t buf[ETH_FRAME_MAX];
    if (len > sizeof buf)
        len = sizeof buf;
    memcpy(buf, frame, len);
    if (len >= 6 && !(buf[0] & 1))
        memcpy(buf, g_net.mac, 6);
    net_rx(buf, len);
}
void tcp_fuzz_reset(void);
void net_fuzz_setup(void);
void net_fuzz_setup(void)
{
    static const uint8_t mac[6] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };
    for (int i = 0; i < MAX_SOCKETS; i++)
        if (socks[i].used)
            dgram_free(&socks[i]);
    memset(socks, 0, sizeof socks);
    memset(arp, 0, sizeof arp);
    tcp_fuzz_reset();
    ndev = (struct netdev){ "fuzz", vnet_send, vnet_poll, NULL };
    memcpy(g_net.mac, mac, 6);
    g_net.up = true;
    g_net.configured = true;
    g_net.ip = IPV4(10, 0, 2, 15);
    g_net.netmask = IPV4(255, 255, 255, 0);
    g_net.gateway = IPV4(10, 0, 2, 2);
    reasm_init(&g_reasm);
    pf_init(&g_pf);
    ip6_init();
    ip6_start();
}
void net_fuzz_pf(const struct aurora_pf_rule *rules, int n, bool default_block);
void net_fuzz_pf(const struct aurora_pf_rule *rules, int n, bool default_block)
{
    pf_load(&g_pf, rules, n, default_block);
    g_pf.enabled = n > 0;
}
#endif

void net_init(void)
{
    netlog_configure();
    reasm_init(&g_reasm);
    pf_init(&g_pf);
    ip6_init();
    if (vnet_init(g_net.mac)) {
        ndev = (struct netdev){ "virtio-net", vnet_send, vnet_poll, NULL };
    } else if (!e1000e_init(g_net.mac, &ndev)) {
        klog("net: no network card");
        return;
    }
    str_copy(g_net.driver, ndev.name, sizeof g_net.driver);
    g_net.up = true;
    klog("net: %s, MAC %02x:%02x:%02x:%02x:%02x:%02x", ndev.name, g_net.mac[0], g_net.mac[1], g_net.mac[2],
         g_net.mac[3], g_net.mac[4], g_net.mac[5]);
    net_task_ptr = task_create("net", net_main, NULL, NULL);
    if (!net_task_ptr)
        klog("net: cannot start the network task");
}
