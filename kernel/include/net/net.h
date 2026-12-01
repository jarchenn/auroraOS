#ifndef AURORA_NET_H
#define AURORA_NET_H
#include "types.h"
#include "net/proto6.h"

/* Network stack public interface. IPv4 addresses are in network byte
 * order ("_be"); ports are host order. 1.5: dual-stack calls take a
 * struct netaddr (IPv4 as ::ffff:a.b.c.d). All blocking calls take a
 * timeout and run in a task context (never from IRQ handlers). */

struct net_config {
    bool up;          /* driver present and link initialised */
    bool configured;  /* IPv4 address assigned (DHCP) */
    uint8_t mac[6];
    uint32_t ip, netmask, gateway, dns; /* network byte order */
    uint64_t rx_packets, tx_packets, rx_dropped, tx_errors;
    char driver[24];
};

void net_init(void);                 /* probe NIC, start the network task */
const struct net_config *net_info(void);
int net_dhcp(uint64_t timeout_ms);    /* (re)acquire an address */
/* 1.4: after S3 the link went down and up: confirm the lease again with a
 * new DHCP exchange (the address stays usable meanwhile). Called with the
 * network task frozen. */
void net_resume(void);
int net_ping(uint32_t ip, uint16_t seq, uint64_t timeout_ms, uint64_t *rtt_ms);
int net_resolve(const char *name, uint32_t *ip, uint64_t timeout_ms);
int net_resolve_via(const char *name, uint32_t server, uint16_t port, uint32_t *ip, uint64_t timeout_ms);
bool net_parse_ip(const char *s, uint32_t *ip);
void net_format_ip(uint32_t ip, char *buf, size_t cap);

/* 1.5: A/AAAA lookups through `server` (NULL: the configured IPv4 server,
 * else the IPv6 one). Returns the number of addresses (> 0) or an error. */
int net_resolve2(const char *name, uint16_t qtype, const struct netaddr *server, uint16_t port, struct netaddr *out,
                 int max, uint64_t timeout_ms);
int net_ping6(const struct netaddr *dst, uint16_t seq, uint64_t timeout_ms, uint64_t *rtt_ms);
struct aurora_netinfo6;
void net_info6(struct aurora_netinfo6 *out);

/* Sockets (TCP and UDP). Handles are small integers >= 0. The 0.4 calls
 * (IPv4 only) remain as wrappers. */
int sock_open(uint32_t type);
int sock_connect(int s, uint32_t ip, uint16_t port, uint64_t timeout_ms);
long sock_send(int s, const void *buf, uint64_t len);
long sock_recv(int s, void *buf, uint64_t len, uint64_t timeout_ms);
int sock_bind(int s, uint16_t port);
long sock_sendto(int s, const void *buf, uint64_t len, uint32_t ip, uint16_t port);
long sock_recvfrom(int s, void *buf, uint64_t len, uint32_t *ip, uint16_t *port, uint64_t timeout_ms);
int sock_close(int s);
int sock_poll(int s); /* bit 0 readable, 1 writable, 2 hung up/error */
int sock_count(void);
const char *net_strerror(int err);

/* 1.5 dual-stack socket calls. `family` is AURORA_AF_INET or _INET6;
 * nonblock makes a call return AE_AGAIN (AE_INPROGRESS for connect)
 * instead of sleeping. */
#define SOCKF_NONBLOCK 1
#define SOCKF_PEEK 2
int sock_open2(int family, uint32_t type);
int sock_bind2(int s, const struct netaddr *a, uint16_t port);
int sock_listen(int s, int backlog);
int sock_accept(int s, struct netaddr *peer, uint16_t *pport, int flags); /* -> new socket handle */
int sock_connect2(int s, const struct netaddr *a, uint16_t port, uint64_t timeout_ms, int flags);
long sock_send2(int s, const void *buf, uint64_t len, int flags);
long sock_recv2(int s, void *buf, uint64_t len, uint64_t timeout_ms, int flags);
long sock_sendto2(int s, const void *buf, uint64_t len, const struct netaddr *dst, uint16_t port, int flags);
long sock_recvfrom2(int s, void *buf, uint64_t len, struct netaddr *from, uint16_t *port, uint64_t timeout_ms,
                    int flags);
int sock_name(int s, int peer, struct netaddr *a, uint16_t *port);
long sock_option(int s, int op, int64_t value, void *out); /* AURORA_SO_* */
int sock_shutdown(int s, int how);
int sock_family(int s);

/* 0.8b UDP log streaming (net/netlog.c). */
void netlog_configure(void);
void netlog_poll(void);
int arp_try(uint32_t dst); /* 0 if the next hop's MAC is known, else asks */

/* 1.5: the stack's one source of randomness (net/netrand.c): TCP initial
 * sequence numbers, ephemeral ports, DNS IDs and IPv6 temporary
 * addresses. A stopgap until 0.9's CSPRNG is merged (D-1.5-4). */
void net_random_bytes(void *buf, size_t len);
uint32_t net_random32(void);

/* 1.5 packet filter control (net/stack.c). */
struct aurora_pf_rule;
struct aurora_pf_status;
struct aurora_pf_stateinfo;
int net_pf_load(const struct aurora_pf_rule *rules, int n, bool default_block);
void net_pf_enable(bool on);
void net_pf_status(struct aurora_pf_status *out);
int net_pf_rules(struct aurora_pf_rule *out, int cap);
int net_pf_states(struct aurora_pf_stateinfo *out, int cap);
void net_pf_flush(void);

#endif
