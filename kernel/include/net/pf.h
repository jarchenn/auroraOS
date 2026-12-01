#ifndef AURORA_NET_PF_H
#define AURORA_NET_PF_H
#include "types.h"
#include "net/proto6.h"
#include "abi/aurora_abi.h"

/* 1.5: a small stateful packet filter, portable (host-tested and fuzzed):
 * the pf.conf parser (also linked into /system/bin/pfctl), rule matching
 * and the state table. The kernel calls pf_test() for every IPv4/IPv6
 * packet after reassembly (in) and before transmission (out).
 *
 * Semantics follow OpenBSD pf where they overlap (D-1.5-8): the last
 * matching rule decides unless a matching rule says `quick`; `pass` keeps
 * state unless it says `no state`; a packet that matches a state is passed
 * without looking at the rules, in either direction. Neighbor discovery
 * (ICMPv6 133-137) and the DHCP client's replies (UDP 67 -> 68) always
 * pass, so `block all` cannot cut the interface off its own link. */

#define PF_MAX_RULES 64
#define PF_MAX_STATES 128

enum { PF_PASS = 0, PF_BLOCK = 1 };
enum { PF_DIR_ANY = 0, PF_DIR_IN = 1, PF_DIR_OUT = 2 };

struct pf_pkt {
    uint8_t dir;   /* PF_DIR_IN / PF_DIR_OUT */
    uint8_t af;    /* 4 or 6 */
    uint8_t proto; /* IP protocol / IPv6 next header */
    struct netaddr src, dst;
    uint16_t sport, dport;  /* TCP/UDP; ICMP: id in both */
    uint8_t tcp_flags;
    uint8_t icmp_type;
};

struct pf_state {
    bool used;
    uint8_t proto, af, dir; /* dir of the packet that created it */
    uint8_t tcp_fin;        /* bit 0: FIN seen from the initiator, bit 1: from the responder */
    struct netaddr laddr, raddr; /* l = the initiator's side as seen in the creating packet's src */
    uint16_t lport, rport;
    uint64_t expires, packets;
};

struct pf {
    bool enabled;
    bool default_block;
    int nrules;
    struct aurora_pf_rule rules[PF_MAX_RULES];
    struct pf_state states[PF_MAX_STATES];
    uint64_t passed, blocked, state_hits, states_created, implicit, state_full;
};

void pf_init(struct pf *pf);
/* Replaces the rule set (validated; returns 0 or AE_INVAL-like -1) and
 * flushes the states. */
int pf_load(struct pf *pf, const struct aurora_pf_rule *rules, int n, bool default_block);
int pf_validate_rule(const struct aurora_pf_rule *r);
int pf_test(struct pf *pf, const struct pf_pkt *p, uint64_t now_ms);
void pf_flush_states(struct pf *pf);
int pf_state_count(const struct pf *pf, uint64_t now_ms);
void pf_expire(struct pf *pf, uint64_t now_ms);

/* ---- pf.conf ----------------------------------------------------------------
 *   set default pass|block
 *   pass|block [in|out] [quick] [inet|inet6] [proto tcp|udp|icmp|icmp6|N]
 *              [all] [from any|ADDR[/LEN] [port P[:Q]]] [to any|ADDR[/LEN] [port P[:Q]]]
 *              [keep state|no state]
 * '#' starts a comment. Addresses are IPv4 or IPv6; a port needs tcp or udp.
 * Returns the number of rules, or -1 with *err_line (1-based) and err. */
int pf_parse(const char *text, struct aurora_pf_rule *out, int max, bool *default_block, int *err_line, char *err,
             size_t err_cap);
/* One rule back as text (for pfctl -s rules). */
void pf_format_rule(const struct aurora_pf_rule *r, char *buf, size_t cap);

#endif
