#ifndef AURORA_SYSIO_H
#define AURORA_SYSIO_H
/* 2.0d: operations on an open descriptor, shared by the system calls
 * (core/syscall.c) and the asynchronous I/O ring (core/aio.c), so that both
 * paths run the same code and the same checks (merge note for 1.3's
 * sandbox: a check for any of these belongs inside them). The caller holds
 * a reference on the file. Results are values or AE_/VFS_ errors. */
#include "types.h"

struct process;
struct file;

long sysio_read(struct process *p, struct file *f, uint64_t ubuf, uint64_t len);
long sysio_write(struct process *p, struct file *f, uint64_t ubuf, uint64_t len);
long sysio_pread(struct process *p, struct file *f, uint64_t ubuf, uint64_t len, uint64_t off);
long sysio_pwrite(struct process *p, struct file *f, uint64_t ubuf, uint64_t len, uint64_t off);
long sysio_fsync(struct process *p, struct file *f);
int sysio_poll(struct file *f, int events);
long sysio_send(struct process *p, struct file *f, uint64_t ubuf, uint64_t len);
long sysio_recv(struct process *p, struct file *f, uint64_t ubuf, uint64_t len, uint64_t timeout_ms);
long sysio_accept(struct process *p, struct file *listener, uint64_t flags);
long sysio_connect(struct process *p, struct file *f, uint32_t ip_be, uint16_t port, uint64_t timeout_ms);

#endif
