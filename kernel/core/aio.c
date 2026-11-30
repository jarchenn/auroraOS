/* 2.0d: asynchronous I/O rings, kernel half (core/aio.h).
 *
 * A ring is a descriptor (FK_AIO) owning a struct aio_ring: the shared
 * region (a shared-memory object marked nofork, mapped read/write into the
 * process at setup), the portable ring state (core/aio_ring.c) and the list
 * of parked operations. The kernel reaches the region only through its own
 * mapping of those pages (shm_kptr, the direct map), never through the user
 * mapping: the program can unmap or reprotect its view without the kernel
 * ever faulting. Buffers named by SQEs are ordinary user memory and go
 * through copy_to_user/copy_from_user (the uaccess helpers) inside the
 * shared descriptor operations (core/sysio.h).
 *
 * Execution model (D-2.0d-2): operations run in the context of a thread of
 * the owning process, inside SYS_AIO_ENTER. Each new SQE is tried once with
 * task->aio_nowait set, which turns every blocking point into AE_AGAIN; an
 * operation that would block is parked and retried on later entries and
 * whenever a waiting entry is woken (the poll wait queue, the nearest
 * TIMEOUT deadline, a 10 ms tick while network sockets are involved). There
 * is no kernel worker, so no operation ever runs outside its process's
 * address space or credentials.
 *
 * Concurrency: all of this runs under the BKL. Submission and retries for
 * one ring are serialized by r->busy (a thread-owned flag; FSYNC, CONNECT
 * and device reads may sleep with it held, dropping the BKL); waiting
 * happens without it. */
#include "core/aio.h"
#include "core/aio_ring.h"
#include "core/sysio.h"
#include "core/file.h"
#include "core/process.h"
#include "core/sched.h"
#include "core/time.h"
#include "core/log.h"
#include "memory/uvm.h"
#include "arch/x86_64/io.h"
#include "kalloc.h"
#include "lib.h"

#define AIO_MAX_RINGS_GLOBAL 64
#define AIO_NET_POLL_MS 10

struct aio_op {
    struct aio_op *next;
    struct aurora_aio_sqe sqe; /* the validated copy; the shared slot is never read again */
    struct file *f;            /* the descriptor's open file, referenced while parked */
    uint64_t deadline_ms;      /* TIMEOUT */
    uint64_t target;           /* TIMEOUT: completion count to reach (0 = none) */
    struct aurora_sockaddr sa; /* CONNECT */
};

struct aio_ring {
    int owner; /* pid */
    int slot;
    struct shm_obj *shm;
    struct aio_core core;
    struct aurora_aio_cqe *backlog;
    struct aio_op *parked, *parked_tail;
    struct task *busy;
    int lock_waiters, waiters;
    bool polled;      /* someone poll()ed the ring descriptor */
    bool posted;      /* CQEs posted since the last wakeup */
    bool net_parked;  /* a parked operation waits on a network socket */
    uint64_t next_deadline;
    uint64_t completions;
    struct aurora_aio_stats st;
};

static struct aio_ring *rings[AIO_MAX_RINGS_GLOBAL];
static uint32_t n_rings, n_parked;

uint32_t aio_rings_open(void) { return n_rings; }
uint32_t aio_ops_parked(void) { return n_parked; }

static void *ring_at(void *ctx, uint64_t off) { return shm_kptr(ctx, off); }

/* ---- the per-ring lock ------------------------------------------------------- */

static int ring_lock(struct aio_ring *r, bool wait)
{
    struct task *self = sched_current();
    while (r->busy) {
        if (!wait)
            return AE_AGAIN;
        if (task_interrupted(self))
            return AE_INTR;
        r->lock_waiters++;
        uint64_t fl = irq_save();
        if (r->busy)
            sched_wait_on(r, 0);
        irq_restore(fl);
        r->lock_waiters--;
    }
    r->busy = self;
    return 0;
}

static void ring_unlock(struct aio_ring *r)
{
    r->busy = NULL;
    if (r->lock_waiters)
        sched_wake_all(r);
    /* Threads waiting for completions sleep on the poll wait queue. */
    if (r->posted && (r->waiters || r->polled))
        file_poll_wake();
    r->posted = false;
}

/* ---- completions ------------------------------------------------------------- */

static void post(struct aio_ring *r, uint64_t user_data, long res)
{
    long e = errno_from(res);
    if (e > INT32_MAX)
        e = INT32_MAX;
    aio_cq_post(&r->core, user_data, (int32_t)e, 0);
    r->completions++;
    r->st.completed++;
    r->posted = true;
}

static void unpark(struct aio_ring *r, struct aio_op *prev, struct aio_op *op)
{
    if (prev)
        prev->next = op->next;
    else
        r->parked = op->next;
    if (r->parked_tail == op)
        r->parked_tail = prev;
    r->core.parked--;
    n_parked--;
}

static void finish(struct aio_ring *r, struct aio_op *op, long res)
{
    if (op->f)
        file_put(op->f);
    post(r, op->sqe.user_data, res);
    kfree(op);
}

static void note_wait(struct aio_ring *r, const struct aio_op *op)
{
    if (op->sqe.opcode == AURORA_AIO_OP_TIMEOUT && (!r->next_deadline || op->deadline_ms < r->next_deadline))
        r->next_deadline = op->deadline_ms;
    if (op->f && op->f->kind == FK_SOCKET)
        r->net_parked = true;
}

/* ---- operations -------------------------------------------------------------- */

static bool needs_fd(uint8_t op)
{
    switch (op) {
    case AURORA_AIO_OP_READ: case AURORA_AIO_OP_WRITE: case AURORA_AIO_OP_FSYNC: case AURORA_AIO_OP_POLL:
    case AURORA_AIO_OP_SEND: case AURORA_AIO_OP_RECV: case AURORA_AIO_OP_ACCEPT: case AURORA_AIO_OP_CONNECT:
        return true;
    default:
        return false;
    }
}

static bool parkable(uint8_t op)
{
    switch (op) {
    case AURORA_AIO_OP_READ: case AURORA_AIO_OP_WRITE: case AURORA_AIO_OP_POLL: case AURORA_AIO_OP_SEND:
    case AURORA_AIO_OP_RECV: case AURORA_AIO_OP_ACCEPT: case AURORA_AIO_OP_TIMEOUT:
        return true;
    default:
        return false;
    }
}

/* One attempt. AE_AGAIN means "would block" (park, or retry later). */
static long run_op(struct aio_ring *r, struct process *p, struct aio_op *op)
{
    const struct aurora_aio_sqe *s = &op->sqe;
    switch (s->opcode) {
    case AURORA_AIO_OP_NOP:
        return 0;
    case AURORA_AIO_OP_TIMEOUT:
        if (op->target && r->completions >= op->target)
            return 0;
        return time_ms() >= op->deadline_ms ? AE_TIME : AE_AGAIN;
    case AURORA_AIO_OP_POLL: {
        int m = sysio_poll(op->f, (int)(s->op_flags & 0xffff));
        return m ? m : AE_AGAIN;
    }
    case AURORA_AIO_OP_FSYNC:
        return sysio_fsync(p, op->f); /* may sleep on the disk (bounded) */
    case AURORA_AIO_OP_CONNECT:
        /* Runs to completion: the TCP client has no non-blocking connect
         * (D-2.0d-6); bounded by the timeout in `off`. */
        return sysio_connect(p, op->f, op->sa.ipv4_be, op->sa.port, s->off);
    default:
        break;
    }
    struct task *t = sched_current();
    t->aio_nowait = true;
    long res;
    switch (s->opcode) {
    case AURORA_AIO_OP_READ:
        res = s->off == AURORA_AIO_OFF_CURRENT ? sysio_read(p, op->f, s->addr, s->len)
                                               : sysio_pread(p, op->f, s->addr, s->len, s->off);
        break;
    case AURORA_AIO_OP_WRITE:
        res = s->off == AURORA_AIO_OFF_CURRENT ? sysio_write(p, op->f, s->addr, s->len)
                                               : sysio_pwrite(p, op->f, s->addr, s->len, s->off);
        break;
    case AURORA_AIO_OP_SEND: res = sysio_send(p, op->f, s->addr, s->len); break;
    case AURORA_AIO_OP_RECV: res = sysio_recv(p, op->f, s->addr, s->len, 0); break;
    case AURORA_AIO_OP_ACCEPT: res = sysio_accept(p, op->f, s->op_flags); break;
    default: res = AE_INVAL; break;
    }
    t->aio_nowait = false;
    return res;
}

static long cancel(struct aio_ring *r, uint64_t user_data, bool all)
{
    long n = 0;
    struct aio_op *prev = NULL, *op = r->parked;
    while (op) {
        struct aio_op *next = op->next;
        if (op->sqe.user_data == user_data) {
            unpark(r, prev, op);
            finish(r, op, AE_CANCELED);
            r->st.cancelled++;
            n++;
            if (!all)
                break;
        } else {
            prev = op;
        }
        op = next;
    }
    if (!n)
        return AE_NOTFOUND; /* -ENOENT */
    return all ? n : 0;
}

/* Operation-specific checks and the copies of user arguments that must not
 * change later (timespec, sockaddr). */
static long prepare(struct aio_ring *r, struct process *p, struct aio_op *op)
{
    const struct aurora_aio_sqe *s = &op->sqe;
    if (needs_fd(s->opcode)) {
        /* 2.0b: fd is a descriptor or a handle value; the entry must hold
         * the rights the operation needs (the same table as the system
         * calls, core/handle.c), so a ring never does more than a call. */
        int err;
        struct file *f = proc_handle_get(p, s->fd, handle_aio_rights(s->opcode), &err);
        if (!f)
            return err;
        if (f->kind == FK_AIO)
            return AE_INVAL; /* no operations on rings: no reference cycles */
        op->f = f;
    }
    switch (s->opcode) {
    case AURORA_AIO_OP_READ:
    case AURORA_AIO_OP_WRITE:
    case AURORA_AIO_OP_SEND:
    case AURORA_AIO_OP_RECV:
        if (s->len > INT32_MAX || s->op_flags)
            return AE_INVAL;
        if (s->opcode >= AURORA_AIO_OP_SEND && s->off)
            return AE_INVAL;
        return 0;
    case AURORA_AIO_OP_POLL:
        return (s->op_flags & ~0xffffu) ? AE_INVAL : 0;
    case AURORA_AIO_OP_ACCEPT:
        return (s->op_flags & ~(uint32_t)(AURORA_O_CLOEXEC | AURORA_O_NONBLOCK)) ? AE_INVAL : 0;
    case AURORA_AIO_OP_FSYNC:
        return s->op_flags ? AE_INVAL : 0;
    case AURORA_AIO_OP_CONNECT:
        if (s->op_flags || s->len < sizeof op->sa)
            return AE_INVAL;
        if (op->f->kind != FK_SOCKET)
            return AE_NOTSOCK;
        return copy_from_user(p, &op->sa, s->addr, sizeof op->sa) ? AE_FAULT : 0;
    case AURORA_AIO_OP_TIMEOUT: {
        struct aurora_timespec ts;
        if (s->op_flags || s->fd)
            return AE_INVAL;
        if (copy_from_user(p, &ts, s->addr, sizeof ts))
            return AE_FAULT;
        if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000 || ts.sec > (1ll << 32))
            return AE_INVAL;
        uint64_t ms = (uint64_t)ts.sec * 1000 + ((uint64_t)ts.nsec + 999999) / 1000000;
        op->deadline_ms = time_ms() + ms;
        op->target = s->off ? r->completions + s->off : 0;
        return 0;
    }
    default:
        return 0;
    }
}

static void submit_one(struct aio_ring *r, struct process *p, const struct aurora_aio_sqe *s)
{
    r->st.submitted++;
    if (aio_sqe_check(s)) {
        r->core.invalid++;
        r->st.invalid++;
        r->core.hdr->sq_invalid = (uint32_t)r->core.invalid;
        post(r, s->user_data, AE_INVAL);
        return;
    }
    if (s->opcode == AURORA_AIO_OP_CANCEL) {
        long res = (s->op_flags & ~AURORA_AIO_CANCEL_ALL) || s->fd ? AE_INVAL
                                                                   : cancel(r, s->addr, s->op_flags & AURORA_AIO_CANCEL_ALL);
        post(r, s->user_data, res);
        return;
    }
    struct aio_op op;
    memset(&op, 0, sizeof op);
    op.sqe = *s;
    long res = prepare(r, p, &op);
    if (res) {
        post(r, s->user_data, res);
        return;
    }
    if (op.f)
        file_ref(op.f);
    res = run_op(r, p, &op);
    if (res == AE_AGAIN && parkable(s->opcode) && !(s->flags & AURORA_AIO_SQE_NOWAIT)) {
        struct aio_op *h = kmalloc(sizeof *h);
        if (h) {
            *h = op;
            h->next = NULL;
            if (r->parked_tail)
                r->parked_tail->next = h;
            else
                r->parked = h;
            r->parked_tail = h;
            r->core.parked++;
            n_parked++;
            r->st.parked_total++;
            note_wait(r, h);
            return;
        }
        res = AE_NOMEM;
    }
    if (op.f)
        file_put(op.f);
    post(r, s->user_data, res);
}

/* Retries every parked operation once (twice if completions may have
 * satisfied a counting TIMEOUT). Called with the ring locked. */
static void run_parked(struct aio_ring *r, struct process *p)
{
    for (int pass = 0; pass < 2 && r->parked; pass++) {
        uint64_t before = r->completions;
        bool counting = false;
        r->next_deadline = 0;
        r->net_parked = false;
        struct aio_op *prev = NULL, *op = r->parked;
        while (op) {
            struct aio_op *next = op->next;
            r->st.retries++;
            long res = run_op(r, p, op);
            if (res == AE_AGAIN) {
                note_wait(r, op);
                counting |= op->sqe.opcode == AURORA_AIO_OP_TIMEOUT && op->target;
                prev = op;
            } else {
                unpark(r, prev, op);
                finish(r, op, res);
            }
            op = next;
        }
        if (!counting || r->completions == before)
            break;
    }
}

/* ---- system calls ------------------------------------------------------------- */

static struct aio_ring *ring_of(struct process *p, int fd, struct file **out)
{
    struct file *f = proc_fd_get(p, fd);
    if (!f || f->kind != FK_AIO || f->aio->owner != p->pid)
        return NULL;
    *out = f;
    return f->aio;
}

long aio_setup(struct process *p, uint64_t uparams)
{
    struct aurora_aio_params pr;
    if (copy_from_user(p, &pr, uparams, sizeof pr))
        return AE_FAULT;
    if (pr.flags & ~AURORA_AIO_SETUP_CLOEXEC)
        return AE_INVAL;
    for (size_t i = 0; i < ARRAY_LEN(pr.reserved); i++)
        if (pr.reserved[i])
            return AE_INVAL;
    struct aio_layout l;
    if (aio_layout_compute(pr.sq_entries, pr.cq_entries, &l))
        return AE_INVAL;
    int slot = -1;
    uint32_t mine = 0;
    for (int i = 0; i < AIO_MAX_RINGS_GLOBAL; i++) {
        if (!rings[i]) {
            if (slot < 0)
                slot = i;
        } else if (rings[i]->owner == p->pid) {
            mine++;
        }
    }
    if (mine >= AURORA_AIO_MAX_RINGS)
        return AE_MFILE;
    if (slot < 0)
        return VFS_EMFILE; /* ENFILE: no ring left in the system */
    struct aio_ring *r = kzalloc(sizeof *r);
    struct aurora_aio_cqe *backlog = kzalloc((size_t)l.cq_entries * sizeof *backlog);
    struct shm_obj *shm = shm_create(l.size);
    struct file *f = file_new(FK_AIO, AURORA_O_RDWR);
    if (!r || !backlog || !shm || !f) {
        if (f)
            kfree(f);
        if (shm)
            shm_put(shm);
        if (backlog)
            kfree(backlog);
        if (r)
            kfree(r);
        return AE_NOMEM;
    }
    shm->nofork = true;
    r->shm = shm;
    r->backlog = backlog;
    r->owner = p->pid;
    r->slot = slot;
    aio_core_init(&r->core, &l, ring_at, shm, backlog);
    r->st.sq_entries = l.sq_entries;
    r->st.cq_entries = l.cq_entries;
    rings[slot] = r;
    n_rings++;
    f->aio = r; /* from here on file_put(f) frees everything */
    uint64_t base = p->mm.mmap_base ? p->mm.mmap_base : AURORA_MMAP_BASE;
    uint64_t at = mm_find_gap(&p->mm, base, l.size);
    if (!at || mm_map_shared(&p->mm, at, l.size, VMA_R | VMA_W, shm, 0)) {
        file_put(f);
        return AE_NOMEM;
    }
    int fd = proc_fd_install(p, f, 0, (pr.flags & AURORA_AIO_SETUP_CLOEXEC) != 0);
    if (fd < 0) {
        mm_unmap(&p->mm, at, l.size);
        file_put(f);
        return fd;
    }
    pr.cq_entries = l.cq_entries;
    pr.features = AURORA_AIO_FEAT_NOWAIT | AURORA_AIO_FEAT_BACKLOG;
    pr.ring_addr = at;
    pr.ring_size = l.size;
    pr.sqes_off = l.sqes_off;
    pr.cqes_off = l.cqes_off;
    if (copy_to_user(p, uparams, &pr, sizeof pr)) {
        proc_fd_close(p, fd);
        mm_unmap(&p->mm, at, l.size);
        return AE_FAULT;
    }
    TEST_EVENT("AIO_SETUP pid=%d fd=%d sq=%u cq=%u", p->pid, fd, l.sq_entries, l.cq_entries);
    return fd;
}

void aio_ring_release(struct aio_ring *r)
{
    if (!r)
        return;
    /* Nobody can see these completions any more: drop the operations. */
    while (r->parked) {
        struct aio_op *op = r->parked;
        unpark(r, NULL, op);
        if (op->f)
            file_put(op->f);
        kfree(op);
    }
    if (r->slot >= 0 && rings[r->slot] == r) {
        rings[r->slot] = NULL;
        n_rings--;
    }
    shm_put(r->shm); /* the pages live on while the program still maps them */
    kfree(r->backlog);
    kfree(r);
}

int aio_ring_poll(struct aio_ring *r, int events)
{
    r->polled = true;
    int m = 0;
    if (aio_cq_count(&r->core) || r->core.bl_count)
        m |= AURORA_POLLIN;
    if (aio_sq_space(&r->core))
        m |= AURORA_POLLOUT;
    return m & events;
}

/* Lock held: move the backlog in, retry parked operations. */
static void progress(struct aio_ring *r, struct process *p)
{
    aio_cq_flush(&r->core);
    if (r->parked)
        run_parked(r, p);
}

long aio_enter(struct process *p, int fd, uint64_t to_submit, uint64_t min_complete, uint64_t flags,
               int64_t timeout_ns)
{
    struct file *f;
    struct aio_ring *r = ring_of(p, fd, &f);
    if (!r)
        return proc_fd_get(p, fd) ? AE_INVAL : AE_BADF;
    if (flags || min_complete > r->core.cq_entries)
        return AE_INVAL;
    file_ref(f); /* the ring outlives a concurrent close of the descriptor */
    struct task *t = sched_current();
    long ret = ring_lock(r, true);
    if (ret) {
        file_put(f);
        return ret;
    }
    r->st.enters++;
    aio_core_republish(&r->core); /* repair kernel-owned fields the program may have written */
    progress(r, p);
    uint32_t submitted = 0;
    if (to_submit) {
        uint32_t n;
        if (aio_sq_pending(&r->core, &n)) {
            ret = AE_INVAL; /* sq_tail ran more than sq_entries ahead */
        } else {
            n = (uint32_t)MIN((uint64_t)n, to_submit);
            while (submitted < n && aio_can_admit(&r->core)) {
                struct aurora_aio_sqe s;
                aio_sq_take(&r->core, &s);
                submitted++;
                submit_one(r, p, &s);
            }
            aio_sq_publish(&r->core);
            if (n && !submitted)
                ret = AE_BUSY; /* in-flight limit: reap completions first */
        }
        /* What this batch did may have made parked operations ready (a
         * WRITE after a READ on the same pipe, completions a counting
         * TIMEOUT waits for): retry them now rather than after a wakeup
         * that has already happened. */
        if (submitted && r->parked)
            run_parked(r, p);
    }
    ring_unlock(r);
    if (ret || !min_complete || timeout_ns == 0) {
        file_put(f);
        return ret ? ret : (long)submitted;
    }
    uint64_t now = time_ms();
    uint64_t deadline = UINT64_MAX;
    if (timeout_ns > 0) {
        uint64_t ms = ((uint64_t)timeout_ns + 999999) / 1000000;
        deadline = now + MIN(ms, 3600000ull * 24 * 365);
    }
    for (;;) {
        if (aio_cq_count(&r->core) >= min_complete)
            break;
        if (task_interrupted(t)) {
            if (!submitted)
                ret = AE_INTR;
            break;
        }
        now = time_ms();
        if (now >= deadline) {
            if (!submitted)
                ret = AE_TIME;
            break;
        }
        uint64_t wait = deadline == UINT64_MAX ? 0 : deadline - now;
        if (r->next_deadline) {
            uint64_t w = r->next_deadline > now ? r->next_deadline - now : 1;
            if (!wait || w < wait)
                wait = w;
        }
        if (r->net_parked && (!wait || wait > AIO_NET_POLL_MS))
            wait = AIO_NET_POLL_MS;
        r->waiters++;
        r->st.waits++;
        uint64_t fl = irq_save();
        sched_wait_on(&g_poll_wq, wait);
        irq_restore(fl);
        r->waiters--;
        if (ring_lock(r, false) == 0) {
            progress(r, p);
            ring_unlock(r);
        }
    }
    file_put(f);
    return ret ? ret : (long)submitted;
}

long aio_stats(struct process *p, int fd, uint64_t ustats)
{
    struct file *f;
    struct aio_ring *r = ring_of(p, fd, &f);
    if (!r)
        return proc_fd_get(p, fd) ? AE_INVAL : AE_BADF;
    struct aurora_aio_stats s = r->st;
    s.overflowed = r->core.overflowed;
    s.parked_now = r->core.parked;
    s.backlog_now = r->core.bl_count;
    s.rings_open = n_rings;
    s.ops_parked = n_parked;
    return copy_to_user(p, ustats, &s, sizeof s);
}
