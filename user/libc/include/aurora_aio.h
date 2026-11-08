/* 2.0d: a small ring library for Aurora's asynchronous I/O interface
 * (abi/aurora_abi.h, docs/async-io.md). Original code; the shape follows
 * the familiar submission/completion-queue pattern:
 *
 *     struct aring r;
 *     aring_queue_init(64, &r, 0);
 *     struct aurora_aio_sqe *s = aring_get_sqe(&r);
 *     aring_prep_read(s, fd, buf, sizeof buf, 0);
 *     aring_sqe_set_data(s, 42);
 *     aring_submit_and_wait(&r, 1);
 *     struct aurora_aio_cqe *c;
 *     aring_peek_cqe(&r, &c);            // c->user_data == 42, c->res = bytes
 *     aring_cqe_seen(&r, c);
 *     aring_queue_exit(&r);
 *
 * Every function returns 0 / a count, or a negative errno (it does not set
 * errno). One struct aring is meant for one thread at a time (guard it with
 * a mutex to share it); the kernel side is safe for any use. */
#ifndef AURORA_AIO_LIB_H
#define AURORA_AIO_LIB_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <aurora_abi.h>
#ifdef __cplusplus
extern "C" {
#endif

/* The system call instruction; host tests define this to a simulator. */
#ifndef AURORA_AIO_SYSCALL
static inline long aring__sys(long n, long a, long b, long c, long d, long e)
{
    long r;
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8) : "memory");
    return r;
}
#define AURORA_AIO_SYSCALL(n, a, b, c, d, e) aring__sys((n), (long)(a), (long)(b), (long)(c), (long)(d), (long)(e))
#endif

struct aring {
    int fd;
    uint32_t features;
    struct aurora_aio_ring *hdr;
    struct aurora_aio_sqe *sqes;
    struct aurora_aio_cqe *cqes;
    uint32_t sq_entries, sq_mask, cq_entries, cq_mask;
    uint32_t sqe_tail; /* next SQE to hand out (published by aring_submit*) */
    void *map;
    size_t map_size;
};

/* ---- raw system calls -------------------------------------------------------- */

static inline long aring_sys_setup(struct aurora_aio_params *p)
{
    return AURORA_AIO_SYSCALL(SYS_AIO_SETUP, p, 0, 0, 0, 0);
}
static inline long aring_sys_enter(int fd, unsigned to_submit, unsigned min_complete, unsigned flags,
                                   int64_t timeout_ns)
{
    return AURORA_AIO_SYSCALL(SYS_AIO_ENTER, fd, to_submit, min_complete, flags, timeout_ns);
}
static inline long aring_sys_stats(int fd, struct aurora_aio_stats *s)
{
    return AURORA_AIO_SYSCALL(SYS_AIO_STATS, fd, s, 0, 0, 0);
}

/* ---- set-up ---------------------------------------------------------------------- */

/* Fills `r` from a successful SYS_AIO_SETUP (also used by the host tests). */
static inline void aring_attach(struct aring *r, int fd, const struct aurora_aio_params *p)
{
    memset(r, 0, sizeof *r);
    r->fd = fd;
    r->features = p->features;
    r->map = (void *)(uintptr_t)p->ring_addr;
    r->map_size = (size_t)p->ring_size;
    r->hdr = (struct aurora_aio_ring *)r->map;
    r->sqes = (struct aurora_aio_sqe *)((char *)r->map + p->sqes_off);
    r->cqes = (struct aurora_aio_cqe *)((char *)r->map + p->cqes_off);
    r->sq_entries = p->sq_entries;
    r->sq_mask = p->sq_entries - 1;
    r->cq_entries = p->cq_entries;
    r->cq_mask = p->cq_entries - 1;
    r->sqe_tail = __atomic_load_n(&r->hdr->sq_tail, __ATOMIC_RELAXED);
}

/* Creates a ring with `entries` SQEs (power of two) and 2x CQEs.
 * flags: AURORA_AIO_SETUP_*. Defined in libaurora (aio.c). */
int aring_queue_init(unsigned entries, struct aring *r, unsigned flags);
/* p->sq_entries / cq_entries / flags in; the rest is filled in. */
int aring_queue_init_params(struct aring *r, struct aurora_aio_params *p);
/* Unmaps the region and closes the descriptor (parked operations are
 * cancelled by the kernel). */
void aring_queue_exit(struct aring *r);

/* ---- submission ------------------------------------------------------------------ */

/* SQEs handed out but not yet consumed by the kernel. */
static inline uint32_t aring_sq_ready(const struct aring *r)
{
    return r->sqe_tail - __atomic_load_n(&r->hdr->sq_head, __ATOMIC_ACQUIRE);
}
static inline uint32_t aring_sq_space_left(const struct aring *r) { return r->sq_entries - aring_sq_ready(r); }

/* A zeroed SQE, or NULL if the SQ is full (submit first). */
static inline struct aurora_aio_sqe *aring_get_sqe(struct aring *r)
{
    if (aring_sq_ready(r) >= r->sq_entries)
        return NULL;
    struct aurora_aio_sqe *s = &r->sqes[r->sqe_tail & r->sq_mask];
    r->sqe_tail++;
    memset(s, 0, sizeof *s);
    return s;
}

static inline void aring__prep(struct aurora_aio_sqe *s, uint8_t op, int fd, const void *addr, uint32_t len,
                               uint64_t off)
{
    s->opcode = op;
    s->fd = fd;
    s->addr = (uint64_t)(uintptr_t)addr;
    s->len = len;
    s->off = off;
}
static inline void aring_sqe_set_data(struct aurora_aio_sqe *s, uint64_t data) { s->user_data = data; }
static inline void aring_sqe_set_flags(struct aurora_aio_sqe *s, uint8_t flags) { s->flags = flags; }
static inline void aring_prep_nop(struct aurora_aio_sqe *s) { aring__prep(s, AURORA_AIO_OP_NOP, 0, 0, 0, 0); }
/* off = AURORA_AIO_OFF_CURRENT reads at (and advances) the descriptor's offset. */
static inline void aring_prep_read(struct aurora_aio_sqe *s, int fd, void *buf, uint32_t len, uint64_t off)
{
    aring__prep(s, AURORA_AIO_OP_READ, fd, buf, len, off);
}
static inline void aring_prep_write(struct aurora_aio_sqe *s, int fd, const void *buf, uint32_t len, uint64_t off)
{
    aring__prep(s, AURORA_AIO_OP_WRITE, fd, buf, len, off);
}
static inline void aring_prep_fsync(struct aurora_aio_sqe *s, int fd) { aring__prep(s, AURORA_AIO_OP_FSYNC, fd, 0, 0, 0); }
static inline void aring_prep_poll(struct aurora_aio_sqe *s, int fd, unsigned events)
{
    aring__prep(s, AURORA_AIO_OP_POLL, fd, 0, 0, 0);
    s->op_flags = events & 0xffff;
}
static inline void aring_prep_send(struct aurora_aio_sqe *s, int fd, const void *buf, uint32_t len)
{
    aring__prep(s, AURORA_AIO_OP_SEND, fd, buf, len, 0);
}
static inline void aring_prep_recv(struct aurora_aio_sqe *s, int fd, void *buf, uint32_t len)
{
    aring__prep(s, AURORA_AIO_OP_RECV, fd, buf, len, 0);
}
/* flags: O_CLOEXEC | O_NONBLOCK for the accepted descriptor. */
static inline void aring_prep_accept(struct aurora_aio_sqe *s, int fd, unsigned flags)
{
    aring__prep(s, AURORA_AIO_OP_ACCEPT, fd, 0, 0, 0);
    s->op_flags = flags;
}
/* `sa` must stay valid until aring_submit returns (it is copied then). */
static inline void aring_prep_connect(struct aurora_aio_sqe *s, int fd, const struct aurora_sockaddr *sa,
                                      uint64_t timeout_ms)
{
    aring__prep(s, AURORA_AIO_OP_CONNECT, fd, sa, sizeof *sa, timeout_ms);
}
/* Completes with -ETIME after *ts (relative), or with 0 once `count` other
 * completions were posted (count 0: time only). `ts` is copied at submit. */
static inline void aring_prep_timeout(struct aurora_aio_sqe *s, const struct aurora_timespec *ts, uint64_t count)
{
    aring__prep(s, AURORA_AIO_OP_TIMEOUT, 0, ts, sizeof *ts, count);
}
/* Cancels the parked operation(s) whose user_data is `target`. */
static inline void aring_prep_cancel(struct aurora_aio_sqe *s, uint64_t target, unsigned flags)
{
    aring__prep(s, AURORA_AIO_OP_CANCEL, 0, 0, 0, 0);
    s->addr = target;
    s->op_flags = flags;
}

/* Publishes the SQEs handed out so far (release store of sq_tail). */
static inline uint32_t aring__flush_sq(struct aring *r)
{
    __atomic_store_n(&r->hdr->sq_tail, r->sqe_tail, __ATOMIC_RELEASE);
    return aring_sq_ready(r);
}

/* Returns the number of SQEs the kernel consumed, or -errno. With nothing
 * to submit it still enters if CQEs wait in the kernel backlog, which moves
 * them into the CQ. */
static inline int aring_submit(struct aring *r)
{
    uint32_t n = aring__flush_sq(r);
    if (!n && !(__atomic_load_n(&r->hdr->flags, __ATOMIC_ACQUIRE) & AURORA_AIO_RING_CQ_OVERFLOW))
        return 0;
    return (int)aring_sys_enter(r->fd, n, 0, 0, 0);
}
/* Submits and waits until at least `wait_nr` CQEs are available. */
static inline int aring_submit_and_wait(struct aring *r, unsigned wait_nr)
{
    uint32_t n = aring__flush_sq(r);
    return (int)aring_sys_enter(r->fd, n, wait_nr, 0, -1);
}
static inline int aring_submit_and_wait_timeout(struct aring *r, unsigned wait_nr, int64_t timeout_ns)
{
    uint32_t n = aring__flush_sq(r);
    return (int)aring_sys_enter(r->fd, n, wait_nr, 0, timeout_ns);
}

/* ---- completion ------------------------------------------------------------------ */

static inline uint32_t aring_cq_ready(const struct aring *r)
{
    return __atomic_load_n(&r->hdr->cq_tail, __ATOMIC_ACQUIRE) - r->hdr->cq_head;
}
/* CQEs are waiting in the kernel backlog (the CQ was full): consume, then
 * enter (any aring_submit / wait call) to move them in. */
static inline int aring_cq_overflowed(const struct aring *r)
{
    return (__atomic_load_n(&r->hdr->flags, __ATOMIC_ACQUIRE) & AURORA_AIO_RING_CQ_OVERFLOW) != 0;
}

/* 0 and *out = the next CQE, or -EAGAIN if there is none. */
static inline int aring_peek_cqe(struct aring *r, struct aurora_aio_cqe **out)
{
    uint32_t head = r->hdr->cq_head;
    if (__atomic_load_n(&r->hdr->cq_tail, __ATOMIC_ACQUIRE) == head) {
        *out = NULL;
        return -AURORA_EAGAIN;
    }
    *out = &r->cqes[head & r->cq_mask];
    return 0;
}
/* Up to `max` CQEs without consuming them; returns how many. */
static inline unsigned aring_peek_batch_cqe(struct aring *r, struct aurora_aio_cqe **out, unsigned max)
{
    uint32_t head = r->hdr->cq_head;
    uint32_t n = __atomic_load_n(&r->hdr->cq_tail, __ATOMIC_ACQUIRE) - head;
    if (n > max)
        n = max;
    for (uint32_t i = 0; i < n; i++)
        out[i] = &r->cqes[(head + i) & r->cq_mask];
    return n;
}
static inline void aring_cq_advance(struct aring *r, unsigned n)
{
    __atomic_store_n(&r->hdr->cq_head, r->hdr->cq_head + n, __ATOMIC_RELEASE);
}
static inline void aring_cqe_seen(struct aring *r, struct aurora_aio_cqe *c)
{
    (void)c;
    aring_cq_advance(r, 1);
}

/* Waits for the next CQE (timeout_ns < 0: forever). 0, -ETIME, -EINTR, ... */
static inline int aring_wait_cqe_timeout(struct aring *r, struct aurora_aio_cqe **out, int64_t timeout_ns)
{
    for (;;) {
        if (aring_peek_cqe(r, out) == 0)
            return 0;
        long e = aring_sys_enter(r->fd, 0, 1, 0, timeout_ns);
        if (e < 0 && aring_peek_cqe(r, out) != 0)
            return (int)e;
        if (timeout_ns == 0)
            return aring_peek_cqe(r, out);
    }
}
static inline int aring_wait_cqe(struct aring *r, struct aurora_aio_cqe **out)
{
    return aring_wait_cqe_timeout(r, out, -1);
}

static inline int aring_stats(const struct aring *r, struct aurora_aio_stats *st)
{
    return (int)aring_sys_stats(r->fd, st);
}

#ifdef __cplusplus
}
#endif
#endif
