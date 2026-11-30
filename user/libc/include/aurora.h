/* Aurora-specific interfaces for user programs (0.6): the 0.4 socket API,
 * system information and small helpers. Everything POSIX comes from the
 * normal headers (newlib + Aurora's libc layer). */
#ifndef AURORA_H
#define AURORA_H
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <aurora_abi.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Sockets live in the descriptor table (read/write/close/poll work on
 * them); these calls cover connection set-up and datagrams. Timeouts are in
 * milliseconds (0 = the call's default). Errors: -1 with errno. */
int aurora_socket(uint32_t type); /* AURORA_SOCK_TCP / AURORA_SOCK_UDP */
int aurora_connect(int fd, uint32_t ip_be, uint16_t port, uint64_t timeout_ms);
long aurora_send(int fd, const void *buf, size_t len);
long aurora_recv(int fd, void *buf, size_t len, uint64_t timeout_ms);
int aurora_resolve(const char *name, uint32_t *ip_be, uint64_t timeout_ms);
int aurora_resolve_via(const char *name, uint32_t *ip_be, uint64_t timeout_ms, uint32_t server_be, uint16_t port);
int aurora_bind(int fd, uint16_t port);
long aurora_sendto(int fd, const void *buf, size_t len, uint32_t ip_be, uint16_t port);
long aurora_recvfrom(int fd, void *buf, size_t len, struct aurora_sockaddr *from, uint64_t timeout_ms);
int aurora_netinfo(struct aurora_netinfo *out);
long aurora_ping(uint32_t ip_be, uint16_t seq, uint64_t timeout_ms); /* round trip ms */
bool aurora_parse_ipv4(const char *s, uint32_t *ip_be);
void aurora_format_ipv4(uint32_t ip_be, char *buf, size_t cap);

/* 1.5: IPv6 and the packet filter (aurora_abi.h). The BSD socket API
 * (<sys/socket.h>, <netdb.h>) covers everything else. */
int aurora_netinfo6(struct aurora_netinfo6 *out);
long aurora_ping6(const struct aurora_sockaddr6 *dst, uint16_t seq, uint64_t timeout_ms); /* round trip ms */
int aurora_resolve2(const char *name, int qtype, struct aurora_sockaddr6 *out, int max, const struct aurora_resolve *opt);
long aurora_pf(int op, void *arg, uint64_t n);

uint64_t aurora_uptime_ms(void);
int aurora_sysinfo(struct aurora_sysinfo *out);

/* 1.7 storage: removable media, PFS snapshots, quotas (aurora_abi.h). */
int aurora_media_list(struct aurora_media *out, unsigned max);
int aurora_media_eject(const char *name);
int aurora_media_mount(const char *dev);
int aurora_snapshot(int op, const char *name, const void *arg, unsigned len);
int aurora_quota_get(unsigned uid, struct aurora_quota *out);
int aurora_quota_set(unsigned uid, uint64_t limit);

/* 1.3 accounts, elevation, sandboxing, audit (aurora_abi.h, docs/security.md). */
int aurora_auth(int op, const char *user, const char *password, struct aurora_account *out);
int aurora_account_list(struct aurora_account *out, unsigned max); /* -> total count */
int aurora_account_add(const struct aurora_account_req *req);       /* root -> uid */
int aurora_account_passwd(const struct aurora_account_req *req);
int aurora_account_delete(const char *name);
int aurora_account_policy(void);                                    /* AURORA_POLICY_* */
/* Looks an account up by name or uid (0 found, -1 with errno ENOENT). */
int aurora_account_find(const char *name, uint32_t uid, struct aurora_account *out);
int aurora_sandbox_apply(const struct aurora_sandbox *sb);
int aurora_sandbox_get(struct aurora_sandbox *sb);

/* 2.0b capability handles (aurora_abi.h, docs/capabilities.md). A handle
 * is accepted wherever a descriptor is; these return handle values. */
int aurora_handle_dup(int h, uint32_t rights, int flags);
int aurora_handle_reduce(int h, uint32_t rights);
int aurora_handle_info(int h, struct aurora_handle_info *out);
int aurora_handle_close(int h);
int aurora_handle_send(int sock, struct aurora_hmsg *m);
int aurora_handle_recv(int sock, struct aurora_hmsg *m);
int aurora_handle_sandbox(const struct aurora_sandbox *sb, const struct aurora_handle_grant *g, unsigned n);
int aurora_device_open(const char *name, int flags);
int aurora_device_mmio(int dev, unsigned index, int flags);
int aurora_device_irq(int dev, unsigned index, int flags);
int aurora_device_dma(int dev, uint64_t bytes, int flags);
/* 2.0c: user-space drivers (docs/drivers.md) */
int aurora_device_info(int dev, struct aurora_device_info *out);
int aurora_device_ring(int dev, int flags);
long aurora_device_pio(int dev, struct aurora_pio *io);
int aurora_device_ctl(int dev, unsigned op, uint64_t arg);
int aurora_drv_supervise(void);
int aurora_audit(const char *text);
int aurora_audit_stats(struct aurora_audit_stats *out);
/* Reads a password: from the controlling terminal with echo off, or from
 * standard input when from_stdin (no prompt is shown then). Returns its
 * length, or -1 (EOF, error, or longer than cap - 1). */
int aurora_read_password(const char *prompt, char *buf, size_t cap, bool from_stdin);

/* 0.7: shared memory and local message sockets (see aurora_abi.h). flags:
 * O_CLOEXEC / O_NONBLOCK for the new descriptors. */
int aurora_shm_create(size_t size, int flags);
int aurora_socketpair(int fds[2], int flags);
int aurora_local_listen(const char *name, int backlog, int flags);
int aurora_local_connect(const char *name, int flags);
int aurora_accept(int fd, int flags);
/* msg_flags: AURORA_MSG_DONTWAIT. recvmsg: *nfds is the room in fds on
 * entry and the number received on return; *out_flags gets MSG_TRUNC. */
long aurora_sendmsg(int fd, const void *buf, size_t len, const int *fds, unsigned nfds, unsigned msg_flags);
long aurora_recvmsg(int fd, void *buf, size_t len, int *fds, unsigned *nfds, unsigned msg_flags, unsigned *out_flags);
/* Test builds: prints "@@<text>" on the serial log (no-op otherwise). */
void aurora_test_event(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int aurora_power(int how); /* 1 restart, 2 power off, 3 suspend (root) */
int aurora_power_status(struct aurora_power_status *out); /* 1.4 */
int aurora_klog(struct aurora_klog *out);
int aurora_cpuinfo(struct aurora_cpus *out);
int aurora_proclist(struct aurora_procs *out);
long aurora_testop(int op, long arg, void *out); /* test builds, root */
/* Native process creation with an explicit descriptor map and flags
 * (AURORA_SPAWN_*): returns the pid or -1 with errno. */
int aurora_spawn(const char *path, char *const argv[], char *const envp[], const struct aurora_spawn *attr);
uint32_t crc32_update(uint32_t crc, const void *data, size_t len);
/* 1.8: tracing (AURORA_TRACE_*), user tracepoints, profiler (AURORA_PROF_*); root */
long aurora_trace(int op, uint64_t arg, void *buf, size_t len);
void aurora_trace_mark(uint64_t id, uint64_t arg);
long aurora_prof(int op, uint64_t arg, void *buf, size_t len);

#ifdef __cplusplus
}
#endif
#endif
