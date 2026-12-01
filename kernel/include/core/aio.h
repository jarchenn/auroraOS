#ifndef AURORA_AIO_H
#define AURORA_AIO_H
/* 2.0d: asynchronous I/O rings, kernel half (core/aio.c; the portable ring
 * logic is core/aio_ring.h). See docs/async-io.md and the 2.0d section of
 * abi/aurora_abi.h. Everything runs under the BKL. */
#include "types.h"

struct process;
struct aio_ring;

long aio_setup(struct process *p, uint64_t uparams);
long aio_enter(struct process *p, int fd, uint64_t to_submit, uint64_t min_complete, uint64_t flags,
               int64_t timeout_ns);
long aio_stats(struct process *p, int fd, uint64_t ustats);

/* The ring descriptor's last reference went away (file_put): parked
 * operations are dropped (their files released) and the ring is freed. */
void aio_ring_release(struct aio_ring *r);
/* poll() on a ring descriptor: POLLIN when CQEs are waiting, POLLOUT when
 * the SQ has room. */
int aio_ring_poll(struct aio_ring *r, int events);

/* System-wide counts (leak checks, /dev/hwinfo-style diagnostics). */
uint32_t aio_rings_open(void);
uint32_t aio_ops_parked(void);

#endif
