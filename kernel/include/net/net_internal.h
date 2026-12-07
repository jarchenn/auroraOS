#ifndef AURORA_NET_INTERNAL_H
#define AURORA_NET_INTERNAL_H
#include "net/net.h"
#include "net/proto.h"
#include "net/proto6.h"
#include "net/netdev.h"

#define ETH_TYPE_IP 0x0800
#define ETH_TYPE_ARP 0x0806
#define ETH_TYPE_IPV6 0x86DD
#define IP_PROTO_ICMP 1
#define IP_PROTO_TCP 6
#define IP_PROTO_UDP 17
#define IP_PROTO_ICMP6 58
#define IP_BROADCAST 0xFFFFFFFFu

extern struct net_config g_net;

/* Ethernet output (stack.c): 0, or -1 when the NIC queue is full. */
int eth_send(const uint8_t dst[6], uint16_t type, const void *payload, size_t len);
/* Wakes sleepers on obj and any poll() (sockets have poll wake-ups since 1.5). */
void net_wake(const void *obj);

/* Sends an IPv4 packet. Returns 0, AE_HOSTUNREACH when the next hop's MAC
 * is unknown (an ARP request is sent; callers in task context use
 * arp_resolve() first), AE_PERM when the packet filter blocks it, or
 * AE_AGAIN when the NIC's queue is full. Never blocks. */
int ip_send(uint32_t dst, uint8_t proto, const void *payload, size_t len);
/* Blocks (task context) until the next hop for dst is in the ARP cache. */
int arp_resolve(uint32_t dst, uint64_t timeout_ms);

/* ---- 1.5 IPv6 (net/ipv6.c) ---- */
void ip6_init(void);
void ip6_start(void);                    /* in the network task: DAD, router solicitation */
void ip6_timers(uint64_t now_ms);
void ip6_input(const uint8_t *eth_src, const uint8_t *eth_dst, const uint8_t *p, size_t len);
/* Like ip_send. src NULL: source address selection (RFC 6724, simplified). */
int ip6_send(const struct netaddr *src, const struct netaddr *dst, uint8_t nh, const void *payload, size_t len);
int nd_resolve(const struct netaddr *dst, uint64_t timeout_ms);
bool ip6_select_source(const struct netaddr *dst, struct netaddr *out);
bool ip6_is_local(const struct netaddr *a);
bool ip6_ready(void);
bool ip6_dns_server(struct netaddr *out);
bool ip6_wants_mac(const uint8_t mac[6]); /* multicast groups we listen to */

/* ---- dual-stack helpers (stack.c) ---- */
/* Source address for a destination; false when there is none. */
bool net_source_for(const struct netaddr *dst, struct netaddr *src);
bool net_is_local(const struct netaddr *a);
/* Sends an upper-layer segment to either family (checksum already set). */
int net_send_l4(const struct netaddr *src, const struct netaddr *dst, uint8_t proto, const void *seg, size_t len);
int net_resolve_l2(const struct netaddr *dst, uint64_t timeout_ms);
uint16_t net_l4_checksum(const struct netaddr *src, const struct netaddr *dst, uint8_t proto, const void *seg,
                         size_t len);
/* Upper-layer dispatch after reassembly and the packet filter. */
void udp_input2(const struct netaddr *src, const struct netaddr *dst, const uint8_t *p, size_t len);
/* Packet-filter check of an upper-layer segment (dir: PF_DIR_IN/OUT). */
bool net_pf_allows(int dir, const struct netaddr *src, const struct netaddr *dst, uint8_t proto, const uint8_t *seg,
                   size_t len);
/* Reassembly of IPv4 and IPv6 fragments (one table, net/frag.c). */
struct reasm_table;
extern struct reasm_table g_reasm;

/* ---- TCP (net/tcp.c) ---- */
struct tcb;
void tcp_input2(const struct netaddr *src, const struct netaddr *dst, const uint8_t *seg, size_t len);
void tcp_timers(uint64_t now_ms);
struct tcb *tcp_open(void);
void tcp_set_family(struct tcb *t, bool v4only, bool v6only);
int tcp_bind(struct tcb *t, const struct netaddr *a, uint16_t port);
int tcp_listen(struct tcb *t, int backlog);
/* Returns a new TCB (accepted connection), NULL with *err otherwise. */
struct tcb *tcp_accept(struct tcb *t, bool nonblock, int *err);
int tcp_connect2(struct tcb *t, const struct netaddr *ip, uint16_t port, uint64_t timeout_ms, bool nonblock);
long tcp_send(struct tcb *t, const void *buf, uint64_t len, bool nonblock);
long tcp_recv(struct tcb *t, void *buf, uint64_t len, uint64_t timeout_ms, bool nonblock, bool peek);
void tcp_close(struct tcb *t);
int tcp_shutdown(struct tcb *t, int how);
int tcp_active_count(void);
const char *tcp_state_name(const struct tcb *t);
int tcp_poll(const struct tcb *t); /* bit 0 readable, 1 writable, 2 hung up */
void tcp_describe(const struct tcb *t, char *buf, size_t cap);
void tcp_names(const struct tcb *t, struct netaddr *la, uint16_t *lp, struct netaddr *ra, uint16_t *rp);
int tcp_take_error(struct tcb *t);
uint32_t tcp_readable(const struct tcb *t);
struct aurora_tcpinfo;
void tcp_info(const struct tcb *t, struct aurora_tcpinfo *out);
bool tcp_port_in_use(uint16_t port);
uint64_t tcp_listen_drops(void);
uint64_t tcp_syns_received(void);

#endif
