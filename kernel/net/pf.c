/* 1.5: stateful packet filter (see net/pf.h). Portable: the kernel, the
 * host tests, the fuzzer and pfctl (user space) all link this file. */
#include "net/pf.h"
#include "net/proto.h"
#include "lib.h"

#define TCP_FIN 0x01
#define TCP_SYN 0x02
#define TCP_RST 0x04
#define TCP_ACK 0x10

/* State lifetimes (ms), refreshed by every packet of the state. */
#define PF_TCP_OPEN_MS (24ull * 3600 * 1000)
#define PF_TCP_SYN_MS 30000ull
#define PF_TCP_CLOSING_MS 30000ull
#define PF_TCP_RST_MS 2000ull
#define PF_UDP_MS 60000ull
#define PF_ICMP_MS 20000ull

void pf_init(struct pf *pf) { memset(pf, 0, sizeof *pf); }

int pf_validate_rule(const struct aurora_pf_rule *r)
{
    if (r->action > 1 || r->dir > 2 || (r->af != 0 && r->af != 4 && r->af != 6) || r->quick > 1 ||
        r->keep_state > 1 || r->src_len > 128 || r->dst_len > 128)
        return -1;
    if (r->sport_lo > r->sport_hi || r->dport_lo > r->dport_hi)
        return -1;
    if (r->spare[0] || r->spare[1])
        return -1; /* 1.0b: room for 1.x, must be zero */
    bool ports = r->sport_hi || r->dport_hi;
    if (ports && r->proto != 6 && r->proto != 17)
        return -1;
    if (r->af == 4 && ((r->src_len && r->src_len < 96) || (r->dst_len && r->dst_len < 96)))
        return -1;
    return 0;
}

void pf_flush_states(struct pf *pf)
{
    for (int i = 0; i < PF_MAX_STATES; i++)
        pf->states[i].used = false;
}

int pf_load(struct pf *pf, const struct aurora_pf_rule *rules, int n, bool default_block)
{
    if (n < 0 || n > PF_MAX_RULES)
        return -1;
    for (int i = 0; i < n; i++)
        if (pf_validate_rule(&rules[i]))
            return -1;
    memcpy(pf->rules, rules, (size_t)n * sizeof rules[0]);
    pf->nrules = n;
    pf->default_block = default_block;
    pf_flush_states(pf);
    return 0;
}

static bool addr_match(const uint8_t *rule_addr, uint8_t len, const struct netaddr *a)
{
    if (!len)
        return true;
    struct netaddr r;
    memcpy(r.b, rule_addr, 16);
    return ip6_prefix_eq(&r, a, len);
}

static bool port_match(uint16_t lo, uint16_t hi, uint16_t p)
{
    if (!lo && !hi)
        return true;
    return p >= lo && p <= hi;
}

static bool rule_match(const struct aurora_pf_rule *r, const struct pf_pkt *p)
{
    if (r->dir && r->dir != p->dir)
        return false;
    if (r->af && r->af != p->af)
        return false;
    if (r->proto && r->proto != p->proto)
        return false;
    if (!addr_match(r->src, r->src_len, &p->src) || !addr_match(r->dst, r->dst_len, &p->dst))
        return false;
    if (p->proto == 6 || p->proto == 17) {
        if (!port_match(r->sport_lo, r->sport_hi, p->sport) || !port_match(r->dport_lo, r->dport_hi, p->dport))
            return false;
    } else if (r->sport_hi || r->dport_hi) {
        return false;
    }
    return true;
}

static bool is_icmp(uint8_t proto) { return proto == 1 || proto == 58; }

/* Does packet p belong to state s? forward = same direction as the
 * packet that created the state. */
static bool state_match(const struct pf_state *s, const struct pf_pkt *p, bool *forward)
{
    if (s->proto != p->proto || s->af != p->af)
        return false;
    if (is_icmp(p->proto)) {
        /* Echo: request and reply carry the same identifier. */
        if (s->lport != p->sport)
            return false;
        if (netaddr_eq(&s->laddr, &p->src) && netaddr_eq(&s->raddr, &p->dst) && p->dir == s->dir) {
            *forward = true;
            return true;
        }
        if (netaddr_eq(&s->laddr, &p->dst) && netaddr_eq(&s->raddr, &p->src) && p->dir != s->dir) {
            *forward = false;
            return true;
        }
        return false;
    }
    if (p->dir == s->dir && s->lport == p->sport && s->rport == p->dport && netaddr_eq(&s->laddr, &p->src) &&
        netaddr_eq(&s->raddr, &p->dst)) {
        *forward = true;
        return true;
    }
    if (p->dir != s->dir && s->lport == p->dport && s->rport == p->sport && netaddr_eq(&s->laddr, &p->dst) &&
        netaddr_eq(&s->raddr, &p->src)) {
        *forward = false;
        return true;
    }
    return false;
}

static uint64_t state_lifetime(const struct pf_state *s, uint8_t flags)
{
    if (s->proto == 6) {
        if (flags & TCP_RST)
            return PF_TCP_RST_MS;
        if (s->tcp_fin)
            return PF_TCP_CLOSING_MS;
        if ((flags & (TCP_SYN | TCP_ACK)) == TCP_SYN)
            return PF_TCP_SYN_MS;
        return PF_TCP_OPEN_MS;
    }
    if (s->proto == 17)
        return PF_UDP_MS;
    return PF_ICMP_MS;
}

static bool implicit_pass(const struct pf_pkt *p)
{
    /* Neighbor discovery and router discovery (RFC 4861) */
    if (p->proto == 58 && p->icmp_type >= 133 && p->icmp_type <= 137)
        return true;
    /* The DHCP client's replies */
    if (p->proto == 17 && p->dir == PF_DIR_IN && p->sport == 67 && p->dport == 68)
        return true;
    if (p->proto == 17 && p->dir == PF_DIR_OUT && p->sport == 68 && p->dport == 67)
        return true;
    return false;
}

static bool icmp_echo_query(const struct pf_pkt *p)
{
    return (p->proto == 1 && p->icmp_type == 8) || (p->proto == 58 && p->icmp_type == 128);
}

void pf_expire(struct pf *pf, uint64_t now)
{
    for (int i = 0; i < PF_MAX_STATES; i++)
        if (pf->states[i].used && now >= pf->states[i].expires)
            pf->states[i].used = false;
}

int pf_state_count(const struct pf *pf, uint64_t now)
{
    int n = 0;
    for (int i = 0; i < PF_MAX_STATES; i++)
        n += pf->states[i].used && now < pf->states[i].expires;
    return n;
}

int pf_test(struct pf *pf, const struct pf_pkt *p, uint64_t now)
{
    if (!pf->enabled)
        return PF_PASS;
    /* 1. states */
    for (int i = 0; i < PF_MAX_STATES; i++) {
        struct pf_state *s = &pf->states[i];
        bool fwd;
        if (!s->used)
            continue;
        if (now >= s->expires) {
            s->used = false;
            continue;
        }
        if (!state_match(s, p, &fwd))
            continue;
        if (is_icmp(p->proto) && fwd != icmp_echo_query(p))
            continue; /* only requests forward, replies back */
        if (p->proto == 6 && (p->tcp_flags & TCP_FIN))
            s->tcp_fin |= fwd ? 1 : 2;
        s->packets++;
        s->expires = now + state_lifetime(s, p->proto == 6 ? p->tcp_flags : 0);
        pf->state_hits++;
        pf->passed++;
        return PF_PASS;
    }
    if (implicit_pass(p)) {
        pf->implicit++;
        pf->passed++;
        return PF_PASS;
    }
    /* 2. rules: last match wins, `quick` stops */
    const struct aurora_pf_rule *hit = NULL;
    for (int i = 0; i < pf->nrules; i++) {
        if (!rule_match(&pf->rules[i], p))
            continue;
        hit = &pf->rules[i];
        if (hit->quick)
            break;
    }
    int action = hit ? hit->action : (pf->default_block ? PF_BLOCK : PF_PASS);
    if (action == PF_BLOCK) {
        pf->blocked++;
        return PF_BLOCK;
    }
    pf->passed++;
    /* 3. new state: TCP only from a connection's first segment (SYN
     * without ACK), ICMP only for echo requests, UDP from any datagram. */
    bool want = hit && hit->keep_state;
    if (want && p->proto == 6 && (p->tcp_flags & (TCP_SYN | TCP_ACK | TCP_RST)) != TCP_SYN)
        want = false;
    if (want && is_icmp(p->proto) && !icmp_echo_query(p))
        want = false;
    if (want && p->proto != 6 && p->proto != 17 && !is_icmp(p->proto))
        want = false;
    if (want) {
        struct pf_state *slot = NULL;
        for (int i = 0; i < PF_MAX_STATES; i++)
            if (!pf->states[i].used || now >= pf->states[i].expires) {
                slot = &pf->states[i];
                break;
            }
        if (!slot) {
            pf->state_full++;
        } else {
            memset(slot, 0, sizeof *slot);
            slot->used = true;
            slot->proto = p->proto;
            slot->af = p->af;
            slot->dir = p->dir;
            slot->laddr = p->src;
            slot->raddr = p->dst;
            slot->lport = p->sport;
            slot->rport = p->dport;
            slot->packets = 1;
            slot->expires = now + state_lifetime(slot, p->proto == 6 ? p->tcp_flags : 0);
            pf->states_created++;
        }
    }
    return PF_PASS;
}

/* ---- pf.conf parser -------------------------------------------------------------- */

struct lexer {
    const char *p;
    char tok[64];
};

static bool lex_next(struct lexer *lx)
{
    while (*lx->p == ' ' || *lx->p == '\t' || *lx->p == '\r')
        lx->p++;
    if (!*lx->p || *lx->p == '\n' || *lx->p == '#')
        return false;
    size_t n = 0;
    while (*lx->p && *lx->p != ' ' && *lx->p != '\t' && *lx->p != '\r' && *lx->p != '\n' && *lx->p != '#') {
        if (n + 1 < sizeof lx->tok)
            lx->tok[n++] = *lx->p;
        else
            n = sizeof lx->tok; /* too long: poison */
        lx->p++;
    }
    if (n >= sizeof lx->tok) {
        lx->tok[0] = 1; /* not a valid token */
        lx->tok[1] = 0;
        return true;
    }
    lx->tok[n] = 0;
    return true;
}

static bool parse_uint(const char *s, uint32_t max, uint32_t *out)
{
    uint32_t v = 0;
    if (!*s)
        return false;
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            return false;
        v = v * 10 + (uint32_t)(*s - '0');
        if (v > max)
            return false;
    }
    *out = v;
    return true;
}

static bool parse_ports(const char *s, uint16_t *lo, uint16_t *hi)
{
    char a[16];
    const char *colon = strchr(s, ':');
    uint32_t x, y;
    if (!colon) {
        if (!parse_uint(s, 65535, &x) || x == 0)
            return false;
        *lo = *hi = (uint16_t)x;
        return true;
    }
    size_t n = (size_t)(colon - s);
    if (n == 0 || n >= sizeof a)
        return false;
    memcpy(a, s, n);
    a[n] = 0;
    if (!parse_uint(a, 65535, &x) || !parse_uint(colon + 1, 65535, &y) || x == 0 || y < x)
        return false;
    *lo = (uint16_t)x;
    *hi = (uint16_t)y;
    return true;
}

/* ADDR or ADDR/LEN; sets af (4/6) of the address. */
static bool parse_addr(const char *s, uint8_t addr[16], uint8_t *len, uint8_t *af)
{
    char a[64];
    const char *slash = strchr(s, '/');
    size_t n = slash ? (size_t)(slash - s) : strlen(s);
    if (n == 0 || n >= sizeof a)
        return false;
    memcpy(a, s, n);
    a[n] = 0;
    struct netaddr na;
    uint32_t v4;
    bool is4 = ip_parse(a, &v4);
    if (is4)
        na = netaddr_from_v4(v4);
    else if (!ip6_parse(a, &na) || netaddr_is_v4(&na))
        return false; /* (a v4-mapped address must be written as IPv4) */
    uint32_t pl = is4 ? 32 : 128;
    if (slash && !parse_uint(slash + 1, is4 ? 32 : 128, &pl))
        return false;
    uint32_t bits = is4 ? 96 + pl : pl;
    /* Clear host bits so the stored prefix is canonical. */
    for (uint32_t i = bits; i < 128; i++)
        na.b[i / 8] &= (uint8_t)~(0x80u >> (i % 8));
    memcpy(addr, na.b, 16);
    *len = (uint8_t)bits;
    if (bits == 0) /* ::/0 matches everything: same as any */
        *len = 0;
    *af = is4 ? 4 : 6;
    return true;
}

static int perr(char *err, size_t cap, const char *msg, const char *tok)
{
    if (err)
        k_snprintf(err, cap, "%s%s%s%s", msg, tok ? " '" : "", tok ? tok : "", tok ? "'" : "");
    return -1;
}

static int parse_rule(struct lexer *lx, struct aurora_pf_rule *r, char *err, size_t cap)
{
    memset(r, 0, sizeof *r);
    r->action = !strcmp(lx->tok, "block") ? 1 : 0;
    r->keep_state = r->action == 0; /* pass keeps state by default (pf) */
    int stage = 0; /* 0 modifiers, 1 after from, 2 after to */
    uint8_t af_src = 0, af_dst = 0;
    while (lex_next(lx)) {
        const char *t = lx->tok;
        if (!strcmp(t, "in") || !strcmp(t, "out")) {
            if (stage || r->dir)
                return perr(err, cap, "misplaced", t);
            r->dir = t[0] == 'i' ? 1 : 2;
        } else if (!strcmp(t, "quick")) {
            r->quick = 1;
        } else if (!strcmp(t, "log")) {
            /* accepted for compatibility; there is no pflog device */
        } else if (!strcmp(t, "inet") || !strcmp(t, "inet6")) {
            if (r->af)
                return perr(err, cap, "duplicate address family", t);
            r->af = t[4] == '6' ? 6 : 4;
        } else if (!strcmp(t, "proto")) {
            if (!lex_next(lx))
                return perr(err, cap, "proto needs a protocol", NULL);
            uint32_t n;
            if (!strcmp(lx->tok, "tcp"))
                r->proto = 6;
            else if (!strcmp(lx->tok, "udp"))
                r->proto = 17;
            else if (!strcmp(lx->tok, "icmp"))
                r->proto = 1;
            else if (!strcmp(lx->tok, "icmp6") || !strcmp(lx->tok, "ipv6-icmp"))
                r->proto = 58;
            else if (parse_uint(lx->tok, 255, &n) && n)
                r->proto = (uint8_t)n;
            else
                return perr(err, cap, "unknown protocol", lx->tok);
        } else if (!strcmp(t, "all")) {
            if (stage)
                return perr(err, cap, "misplaced", t);
            stage = 2;
        } else if (!strcmp(t, "from") || !strcmp(t, "to")) {
            bool from = t[0] == 'f';
            if ((from && stage >= 1) || (!from && stage >= 2))
                return perr(err, cap, "misplaced", t);
            stage = from ? 1 : 2;
            if (!lex_next(lx))
                return perr(err, cap, "address expected after", from ? "from" : "to");
            if (strcmp(lx->tok, "any")) {
                bool ok = from ? parse_addr(lx->tok, r->src, &r->src_len, &af_src)
                               : parse_addr(lx->tok, r->dst, &r->dst_len, &af_dst);
                if (!ok)
                    return perr(err, cap, "bad address", lx->tok);
            }
        } else if (!strcmp(t, "port")) {
            if (stage == 0)
                return perr(err, cap, "port must follow from/to", NULL);
            if (!lex_next(lx))
                return perr(err, cap, "port needs a number", NULL);
            bool ok = stage == 1 ? parse_ports(lx->tok, &r->sport_lo, &r->sport_hi)
                                 : parse_ports(lx->tok, &r->dport_lo, &r->dport_hi);
            if (!ok)
                return perr(err, cap, "bad port", lx->tok);
        } else if (!strcmp(t, "keep") || !strcmp(t, "no")) {
            bool keep = t[0] == 'k';
            if (!lex_next(lx) || strcmp(lx->tok, "state"))
                return perr(err, cap, "expected 'state' after", t);
            if (r->action == 1 && keep)
                return perr(err, cap, "block rules cannot keep state", NULL);
            r->keep_state = keep;
        } else {
            return perr(err, cap, "unexpected", t);
        }
    }
    if (af_src && af_dst && af_src != af_dst)
        return perr(err, cap, "source and destination families differ", NULL);
    uint8_t aaf = af_src ? af_src : af_dst;
    if (aaf) {
        if (r->af && r->af != aaf)
            return perr(err, cap, "address does not match the address family", NULL);
        r->af = aaf;
    }
    if ((r->sport_hi || r->dport_hi) && r->proto != 6 && r->proto != 17)
        return perr(err, cap, "ports need proto tcp or udp", NULL);
    if (r->proto == 1 && r->af == 6)
        return perr(err, cap, "icmp is IPv4; use icmp6", NULL);
    if (r->proto == 58 && r->af == 4)
        return perr(err, cap, "icmp6 is IPv6; use icmp", NULL);
    if (r->proto == 1)
        r->af = 4;
    if (r->proto == 58)
        r->af = 6;
    return pf_validate_rule(r) ? perr(err, cap, "invalid rule", NULL) : 0;
}

int pf_parse(const char *text, struct aurora_pf_rule *out, int max, bool *default_block, int *err_line, char *err,
             size_t err_cap)
{
    int n = 0, line = 1;
    *default_block = false;
    if (err && err_cap)
        err[0] = 0;
    const char *p = text;
    while (*p) {
        struct lexer lx = { p, { 0 } };
        if (lex_next(&lx)) {
            if (!strcmp(lx.tok, "set")) {
                if (!lex_next(&lx) || strcmp(lx.tok, "default") || !lex_next(&lx) ||
                    (strcmp(lx.tok, "pass") && strcmp(lx.tok, "block"))) {
                    *err_line = line;
                    return perr(err, err_cap, "expected 'set default pass|block'", NULL);
                }
                *default_block = lx.tok[0] == 'b';
                if (lex_next(&lx)) {
                    *err_line = line;
                    return perr(err, err_cap, "unexpected", lx.tok);
                }
            } else if (!strcmp(lx.tok, "pass") || !strcmp(lx.tok, "block")) {
                if (n >= max) {
                    *err_line = line;
                    return perr(err, err_cap, "too many rules", NULL);
                }
                if (parse_rule(&lx, &out[n], err, err_cap)) {
                    *err_line = line;
                    return -1;
                }
                n++;
            } else {
                *err_line = line;
                return perr(err, err_cap, "unknown keyword", lx.tok);
            }
        }
        /* next line */
        while (*p && *p != '\n')
            p++;
        if (*p == '\n') {
            p++;
            line++;
        }
    }
    return n;
}

static void fmt_addr(const uint8_t a[16], uint8_t len, char *buf, size_t cap)
{
    if (!len) {
        str_copy(buf, "any", cap);
        return;
    }
    struct netaddr na;
    memcpy(na.b, a, 16);
    char s[NETADDR_STRLEN];
    bool v4 = netaddr_is_v4(&na) && len >= 96;
    netaddr_format(&na, s, sizeof s);
    if (len == 128)
        k_snprintf(buf, cap, "%s", s);
    else
        k_snprintf(buf, cap, "%s/%u", s, v4 ? (unsigned)len - 96 : (unsigned)len);
}

static void fmt_ports(uint16_t lo, uint16_t hi, char *buf, size_t cap)
{
    if (!lo && !hi)
        buf[0] = 0;
    else if (lo == hi)
        k_snprintf(buf, cap, " port %u", lo);
    else
        k_snprintf(buf, cap, " port %u:%u", lo, hi);
}

void pf_format_rule(const struct aurora_pf_rule *r, char *buf, size_t cap)
{
    char src[64], dst[64], sp[24], dp[24], proto[16];
    fmt_addr(r->src, r->src_len, src, sizeof src);
    fmt_addr(r->dst, r->dst_len, dst, sizeof dst);
    fmt_ports(r->sport_lo, r->sport_hi, sp, sizeof sp);
    fmt_ports(r->dport_lo, r->dport_hi, dp, sizeof dp);
    proto[0] = 0;
    if (r->proto == 6)
        str_copy(proto, " proto tcp", sizeof proto);
    else if (r->proto == 17)
        str_copy(proto, " proto udp", sizeof proto);
    else if (r->proto == 1)
        str_copy(proto, " proto icmp", sizeof proto);
    else if (r->proto == 58)
        str_copy(proto, " proto icmp6", sizeof proto);
    else if (r->proto)
        k_snprintf(proto, sizeof proto, " proto %u", r->proto);
    k_snprintf(buf, cap, "%s%s%s%s%s from %s%s to %s%s%s", r->action ? "block" : "pass",
               r->dir == 1 ? " in" : r->dir == 2 ? " out" : "", r->quick ? " quick" : "",
               r->af == 4 ? " inet" : r->af == 6 ? " inet6" : "", proto, src, sp, dst, dp,
               r->action ? "" : (r->keep_state ? " keep state" : " no state"));
}
