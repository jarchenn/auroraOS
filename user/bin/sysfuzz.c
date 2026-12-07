/* 0.9d: coverage-guided system-call fuzzer (guest side).
 *
 * Each worker thread drives random system calls with random arguments,
 * using per-task kernel coverage (SYS_KCOV, -fsanitize-coverage=trace-pc in
 * the fuzz build) as feedback: an input that reaches a new kernel PC is kept
 * in a small corpus and mutated; inputs that do not are dropped. This is the
 * classic coverage-guided loop, run inside QEMU against the real kernel.
 *
 * Arguments are drawn from a pool that mixes wild values with pointers into
 * a scratch buffer and a few live descriptors, so the calls exercise the
 * pointer/length validation paths without the fuzzer itself crashing. A
 * handful of syscalls that would end or wedge the worker (exit, execve,
 * fork bombs, blocking waits, power) are masked out.
 *
 * Findings: a system call must never crash the kernel (the harness watches
 * the serial log for a panic, a lock-validator report or a UBSan report). A
 * worker also polls the kernel's UBSan report counter; when it rises, the
 * worker prints the stack hash of the coverage that produced it
 * (@@FUZZ_FINDING), and the harness deduplicates findings by that hash.
 *
 * 2.0d: the asynchronous I/O ring calls (320-329) are in the pool, and every
 * worker owns a ring that it drives with garbage: random (half plausible)
 * SQEs naming its live descriptors, sq_tail/cq_head (and the kernel-owned
 * header fields) overwritten with random values, and SYS_AIO_ENTER with
 * random counts and short timeouts, all under coverage feedback.
 *
 * 2.0b: the handle calls (300-319) are in the pool too (dup/reduce/info/
 * close on live and random values, send/receive over the worker's local
 * sockets, device/MMIO/IRQ/DMA handles); SYS_HANDLE_SANDBOX is masked.
 *
 * Markers: @@FUZZ_PROGRESS every second (iterations, corpus size, coverage,
 * ring rounds), @@FUZZ_FINDING on a new UBSan report.
 *
 * Usage: sysfuzz [--threads N] [--seconds S] [--seed H]
 */
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <stdarg.h>
#include <signal.h>
#include <sys/mman.h>
#include <aurora_abi.h>
#include <aurora.h>
#include <aurora09.h>
#include <aurora_aio.h>

/* sysfuzz runs with stdout on the serial console (init execs it directly in
 * the fuzz build), so its markers go out through printf, which is reliable
 * regardless of the GUI. Redirect the test-event calls to printf. */
static void fmark(const char *fmt, ...)
{
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    printf("@@%s\n", b);
}
#define aurora_test_event fmark

int pipe2(int fds[2], int flags); /* libc layer (not declared by newlib) */

#define COV_CAP 4096
#define SCRATCH 8192
#define POOL 32
#define CORPUS 256
#define ARGS 6

static volatile int running = 1;
/* 1.0 T-17: no worker fuzzes until every worker has its mappings and every
 * thread exists: random mmap/mprotect in the sandbox split it into many VMAs,
 * and at the per-process limit (UVM_MAX_VMAS) the late setup got ENOMEM. */
static volatile int go;
static int ready;
static uint64_t g_seed;

/* A large reserved region that memory-management syscalls are confined to,
 * so the fuzzer can exercise mmap/munmap/mprotect without ever unmapping or
 * reprotecting its own code, stack or heap. */
static uintptr_t g_sandbox;
static size_t g_sandbox_size;

/* Coverage seen across all workers (bitset over a hash of the PC). */
#define COVMAP (1u << 20)
static uint8_t covmap[COVMAP / 8];
static pthread_mutex_t cov_lock = PTHREAD_MUTEX_INITIALIZER;

static uint64_t last_ubsan;
static uint64_t total_iters, total_new, findings, total_ring;
static pthread_mutex_t stat_lock = PTHREAD_MUTEX_INITIALIZER;

/* System calls that would end or wedge a worker, or reset the machine. */
static int masked(long nr)
{
    switch (nr) {
    case SYS_EXIT: case SYS_THREAD_EXIT: case SYS_EXECVE: case SYS_FORK:
    case SYS_SPAWN: case SYS_POWER: case SYS_WAITPID: case SYS_NANOSLEEP:
    case SYS_SIGSUSPEND: case SYS_FUTEX: case SYS_POLL: case SYS_YIELD:
    case SYS_SET_FSBASE: case SYS_SIGRETURN: case SYS_KCOV: case SYS_SETUID:
    case SYS_SETGID: case SYS_SETSID:
    /* Would spin up a thread at a user-controlled (garbage) entry point. */
    case SYS_THREAD_CREATE:
    /* Could redirect fd 1 (the serial marker channel) onto something else. */
    case SYS_DUP3:
    /* 2.0b: would close every descriptor but the granted ones (the marker
     * channel included) and confine the fuzzer. */
    case SYS_HANDLE_SANDBOX:
        return 1;
    /* Keep the fuzzer process itself alive and benign: no signals to itself
     * or others, no disposition/mask changes, no clock stepping. */
    case SYS_KILL: case SYS_SIGACTION: case SYS_SIGPROCMASK: case SYS_ALARM:
    case SYS_CLOCK_SETTIME: case SYS_SETPGID: case SYS_HARDEN:
    /* brk and shm would move/replace the fuzzer's own heap; mmap/munmap/
     * mprotect are allowed but confined to the sandbox (sanitize_mem). */
    case SYS_BRK: case SYS_SHM_CREATE:
    /* 1.0 T-17: the fuzzer runs as root, so a random setrlimit could lower its
     * own RLIMIT_AS/NOFILE and kill it (mmap and page faults then fail). */
    case SYS_SETRLIMIT:
        return 1;
    default:
        return 0;
    }
}

struct worker {
    uint64_t seed;
    uint8_t *scratch;
    uint64_t *cov;
    long fds[12];
    int nfds;
    /* corpus of argument tuples that reached new coverage */
    struct { long nr; long a[ARGS]; } corpus[CORPUS];
    int ncorp;
    struct aring ring; /* 2.0d */
    int have_ring;
    uint64_t ring_rounds;
    /* published for the stall detector in main */
    volatile long cur_nr;
    volatile long cur_a[ARGS];
    volatile uint64_t beats;
};

static uint64_t xr(uint64_t *s)
{
    uint64_t x = *s;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *s = x;
    return x;
}

static long rand_arg(struct worker *w)
{
    uint64_t r = xr(&w->seed);
    switch (r % 8) {
    case 0: return 0;
    case 1: return (long)(r >> 8);                        /* wild value */
    case 2: return (long)(uintptr_t)(w->scratch + (r % SCRATCH)); /* in-bounds ptr */
    case 3: return (long)(uintptr_t)w->scratch - 4096;    /* just below scratch */
    case 4: return (long)(r % SCRATCH);                   /* small length */
    case 5: return w->nfds ? w->fds[r % (uint64_t)w->nfds] : (long)(r & 7); /* a live fd */
    case 6: return (long)(0x7fffffffffff0000ull + (r & 0xffff)); /* near the user top */
    default: return (long)((int32_t)r);                   /* signed-ish */
    }
}

/* Confines a memory-management call's address/length to the sandbox so it
 * can never touch the fuzzer's own mappings. */
static void sanitize_mem(struct worker *w, long nr, long a[ARGS])
{
    if (!g_sandbox)
        return;
    if (nr == SYS_MMAP || nr == SYS_MUNMAP || nr == SYS_MPROTECT) {
        uint64_t off = (xr(&w->seed) % (uint64_t)(g_sandbox_size - 65536)) & ~4095ull;
        a[0] = (long)(g_sandbox + off);                       /* addr in the sandbox */
        a[1] = (long)((xr(&w->seed) % 16 + 1) * 4096);        /* a few pages */
        if (nr == SYS_MMAP) {
            /* keep MAP_FIXED within the sandbox; random prot/flags otherwise */
            a[3] = (long)((a[3] & ~(long)AURORA_MAP_SHARED) | AURORA_MAP_PRIVATE | AURORA_MAP_ANONYMOUS |
                          AURORA_MAP_FIXED);
            a[4] = -1;
        }
    }
}

/* Keeps a worker from parking forever in a legitimately blocking call (a
 * blocked worker is not a kernel hang, it just stops fuzzing): every
 * descriptor the fuzzer creates is non-blocking, message calls do not wait,
 * and network timeouts are clamped to a few milliseconds. */
static void sanitize_block(long nr, long a[ARGS])
{
    switch (nr) {
    case SYS_OPEN: a[1] |= AURORA_O_NONBLOCK; break;
    case SYS_PIPE2: case SYS_SOCKETPAIR: a[1] |= AURORA_O_NONBLOCK; break;
    case SYS_LOCAL_LISTEN: a[2] |= AURORA_O_NONBLOCK; break;
    case SYS_LOCAL_CONNECT: case SYS_ACCEPT: case SYS_SHM_CREATE: a[1] |= AURORA_O_NONBLOCK; break;
    case SYS_CONNECT: a[3] = a[3] & 31; break;      /* timeout_ms */
    case SYS_RECV: a[3] = a[3] & 31; break;
    case SYS_RECVFROM: a[4] = a[4] & 31; break;
    case SYS_RESOLVE: a[2] = a[2] & 31; break;
    case SYS_PING: a[2] = a[2] & 31; break;
    case SYS_FCNTL:
        if (a[1] == AURORA_F_SETFL)
            a[2] |= AURORA_O_NONBLOCK; /* never make a descriptor blocking again */
        break;
    case SYS_AIO_ENTER: a[4] = a[4] & 0x1FFFFF; break; /* wait at most ~2 ms, never forever */
    case SYS_DEVICE_IRQ: a[2] |= AURORA_O_NONBLOCK; break; /* 2.0b: an IRQ read must not wait */
    case SYS_HANDLE_REDUCE: /* 2.0b: keep the write right of fd 1 (the marker channel) */
        if (a[0] >= 0 && a[0] < 3)
            a[0] += 3;
        break;
    default: break;
    }
}

static long do_syscall(long nr, long a, long b, long c, long d, long e, long f);

/* 2.0d: one round of ring garbage on the worker's own ring. */
static void ring_round(struct worker *w, uint64_t *cov, long *ncov)
{
    *ncov = 0;
    if (w->have_ring <= 0)
        return; /* never made, or its descriptor was closed by a random close() */
    struct aring *r = &w->ring;
    unsigned k = (unsigned)(xr(&w->seed) % 9);
    for (unsigned i = 0; i < k; i++) {
        struct aurora_aio_sqe *s = aring_get_sqe(r);
        if (!s)
            break;
        uint64_t *q = (uint64_t *)s;
        for (int j = 0; j < 8; j++)
            q[j] = (uint64_t)rand_arg(w);
        if (xr(&w->seed) & 1) { /* plausible: past the generic checks */
            s->opcode = (uint8_t)(xr(&w->seed) % (AURORA_AIO_OP_COUNT + 1));
            s->flags = (uint8_t)(xr(&w->seed) & 1);
            s->reserved0 = 0;
            s->reserved[0] = s->reserved[1] = s->reserved[2] = 0;
            s->fd = (int32_t)(w->nfds ? w->fds[xr(&w->seed) % (uint64_t)w->nfds] : 3);
            s->len = (uint32_t)(xr(&w->seed) % SCRATCH);
            s->off = (xr(&w->seed) & 1) ? AURORA_AIO_OFF_CURRENT : s->off % 70000;
            s->op_flags &= (xr(&w->seed) & 1) ? 0xffffu : 0u;
        }
        if (s->opcode == AURORA_AIO_OP_CONNECT)
            s->off = 1 + (s->off & 3); /* connect timeout: a few ms */
    }
    uint64_t c = xr(&w->seed) % 32;
    __atomic_store_n(&r->hdr->sq_tail, c == 0 ? (uint32_t)xr(&w->seed) : r->sqe_tail, __ATOMIC_RELEASE);
    if (c == 1)
        __atomic_store_n(&r->hdr->cq_head, (uint32_t)xr(&w->seed), __ATOMIC_RELEASE);
    if (c == 2) {
        r->hdr->sq_head = (uint32_t)xr(&w->seed);
        r->hdr->cq_tail = (uint32_t)xr(&w->seed);
        r->hdr->sq_mask = (uint32_t)xr(&w->seed);
    }
    aurora_kcov(AURORA_KCOV_ENABLE, COV_CAP, NULL);
    long e = do_syscall(SYS_AIO_ENTER, r->fd, (long)(xr(&w->seed) % 24), (long)(xr(&w->seed) % 3),
                        (xr(&w->seed) % 8) == 0 ? (long)xr(&w->seed) : 0, (long)(xr(&w->seed) % 2000000), 0);
    *ncov = aurora_kcov(AURORA_KCOV_READ, COV_CAP, cov);
    aurora_kcov(AURORA_KCOV_DISABLE, 0, NULL);
    w->ring_rounds++;
    /* The kernel trusts none of our indexes and rewrites the fields it owns
     * on every entry: resynchronize with them. The region is never unmapped
     * or remade (a new one could land in a hole of the memory sandbox,
     * which random munmap/mmap calls would then take away). */
    if (e == -AURORA_EBADF) {
        w->have_ring = -1;
        return;
    }
    if (c == 2) /* scribbled on kernel-owned fields: one entry repairs them */
        do_syscall(SYS_AIO_ENTER, r->fd, 0, 0, 0, 0, 0);
    uint32_t khead = __atomic_load_n(&r->hdr->sq_head, __ATOMIC_ACQUIRE);
    r->sqe_tail = khead;
    __atomic_store_n(&r->hdr->sq_tail, khead, __ATOMIC_RELEASE);
    __atomic_store_n(&r->hdr->cq_head, __atomic_load_n(&r->hdr->cq_tail, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
}

static long do_syscall(long nr, long a, long b, long c, long d, long e, long f)
{
    long r;
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    register long r9 __asm__("r9") = f;
    __asm__ volatile("int $0x80"
                     : "=a"(r)
                     : "a"(nr), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                     : "memory", "rcx", "r11");
    return r;
}

/* Folds the coverage buffer into the shared map; returns how many PCs were new. */
static int fold_cov(const uint64_t *cov, long n)
{
    int added = 0;
    pthread_mutex_lock(&cov_lock);
    for (long i = 0; i < n; i++) {
        uint32_t h = (uint32_t)((cov[i] * 0x9E3779B97F4A7C15ull) >> 44) & (COVMAP - 1);
        if (!(covmap[h / 8] & (1u << (h % 8)))) {
            covmap[h / 8] |= (uint8_t)(1u << (h % 8));
            added++;
        }
    }
    pthread_mutex_unlock(&cov_lock);
    return added;
}

static uint64_t stack_hash(const uint64_t *cov, long n)
{
    uint64_t h = 0xcbf29ce484222325ull;
    for (long i = 0; i < n && i < 32; i++)
        h = (h ^ cov[i]) * 0x100000001b3ull;
    return h;
}

static void *worker_main(void *arg)
{
    struct worker *w = arg;
    /* The scratch buffer that syscalls may write into lives in its own
     * mapping between two PROT_NONE guard pages: a random read() with a huge
     * length then fails with EFAULT instead of overwriting the fuzzer's own
     * coverage buffer and corpus (which an earlier version did). */
    uint8_t *region = mmap(NULL, SCRATCH + 2 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (region == MAP_FAILED) {
        aurora_test_event("FUZZ_WORKER_FAILED mmap errno=%d", errno);
        __atomic_add_fetch(&ready, 1, __ATOMIC_SEQ_CST);
        return NULL;
    }
    mprotect(region, 4096, PROT_NONE);
    mprotect(region + 4096 + SCRATCH, 4096, PROT_NONE);
    w->scratch = region + 4096;
    w->cov = malloc(COV_CAP * sizeof(uint64_t));
    memset(w->scratch, 0x41, SCRATCH);
    /* Live descriptors for fd arguments. Never 0/1/2: the fuzzer must not
     * write to the serial console (it would corrupt the marker channel and
     * could leak the kcov buffer's kernel pointers). */
    long fd = open("/dev/null", O_RDWR | O_NONBLOCK, 0);
    if (fd >= 0)
        w->fds[w->nfds++] = fd;
    fd = open("/system/bin/sh", O_RDONLY | O_NONBLOCK, 0);
    if (fd >= 0)
        w->fds[w->nfds++] = fd;
    fd = open("/home", O_RDONLY | O_NONBLOCK, 0); /* a directory */
    if (fd >= 0)
        w->fds[w->nfds++] = fd;
    /* Merge 0.8+0.9: the 0.8 device nodes (registered nodes, core/devnode.c),
     * read-only so the fuzzer cannot write a disk or trigger the
     * /dev/pstore forced panic: read/lseek/ioctl/poll/fstat with random
     * arguments still reach every dev8 path and the drivers' ioctls. */
    static const char *const dev8[] = { "/dev/hwinfo", "/dev/disks", "/dev/pstore", "/dev/boot/kernel" };
    for (unsigned i = 0; i < sizeof dev8 / sizeof dev8[0] && w->nfds < (int)(sizeof w->fds / sizeof w->fds[0]); i++) {
        fd = open(dev8[i], O_RDONLY | O_NONBLOCK, 0);
        if (fd >= 0)
            w->fds[w->nfds++] = fd;
    }
    int pfd[2];
    if (pipe2(pfd, O_NONBLOCK) == 0) {
        w->fds[w->nfds++] = pfd[0];
        w->fds[w->nfds++] = pfd[1];
    }
    __atomic_add_fetch(&ready, 1, __ATOMIC_SEQ_CST);
    while (!go)
        usleep(1000);
    long iters = 0, newcov = 0;
    while (running) {
        /* Pick an input: mutate a corpus entry, or draw a fresh one. */
        long nr, a[ARGS];
        if ((xr(&w->seed) & 7) == 0) { /* 2.0d: a round of ring garbage */
            long n = 0;
            w->beats++;
            ring_round(w, w->cov, &n);
            iters++;
            if (n > 0) {
                int added = fold_cov(w->cov, n);
                newcov += added;
            }
            continue;
        }
        if (w->ncorp && (xr(&w->seed) & 3)) {
            int i = (int)(xr(&w->seed) % (uint64_t)w->ncorp);
            nr = w->corpus[i].nr;
            memcpy(a, w->corpus[i].a, sizeof a);
            int k = (int)(xr(&w->seed) % ARGS);
            a[k] = rand_arg(w);
        } else {
            do {
                nr = (long)(xr(&w->seed) % SYS_COUNT_09);
                uint64_t pick = xr(&w->seed) & 15;
                if (pick == 0) /* 2.0d: the ring calls, 320-329 */
                    nr = SYS_AIO_FIRST + (long)(xr(&w->seed) % (SYS_AIO_LAST - SYS_AIO_FIRST + 1));
                else if (pick == 1) /* 2.0b: the handle calls, 300-319 */
                    nr = SYS_HANDLE_FIRST + (long)(xr(&w->seed) % (SYS_HANDLE_LAST - SYS_HANDLE_FIRST + 1));
            } while (masked(nr));
            for (int k = 0; k < ARGS; k++)
                a[k] = rand_arg(w);
        }
        sanitize_mem(w, nr, a);
        sanitize_block(nr, a);
        /* Collect coverage for this one call. */
        w->cur_nr = nr;
        for (int k = 0; k < ARGS; k++)
            w->cur_a[k] = a[k];
        w->beats++;
        aurora_kcov(AURORA_KCOV_ENABLE, COV_CAP, NULL);
        do_syscall(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
        long n = aurora_kcov(AURORA_KCOV_READ, COV_CAP, w->cov);
        aurora_kcov(AURORA_KCOV_DISABLE, 0, NULL);
        iters++;
        if (n > 0) {
            int added = fold_cov(w->cov, n);
            if (added && w->ncorp < CORPUS) {
                w->corpus[w->ncorp].nr = nr;
                memcpy(w->corpus[w->ncorp].a, a, sizeof a);
                w->ncorp++;
                newcov += added;
            }
            /* A new UBSan report is a finding; dedup by stack hash. */
            long ub = aurora_harden(AURORA_HARDEN_UBSAN_COUNT, 0, NULL);
            if (ub > 0) {
                pthread_mutex_lock(&stat_lock);
                if ((uint64_t)ub > last_ubsan) {
                    last_ubsan = (uint64_t)ub;
                    findings++;
                    aurora_test_event("FUZZ_FINDING kind=ubsan stackhash=%016llx nr=%ld",
                                      (unsigned long long)stack_hash(w->cov, n), nr);
                }
                pthread_mutex_unlock(&stat_lock);
            }
        }
        if ((iters & 0x1FF) == 0) {
            pthread_mutex_lock(&stat_lock);
            total_iters += iters;
            total_new += newcov;
            iters = newcov = 0;
            pthread_mutex_unlock(&stat_lock);
        }
    }
    pthread_mutex_lock(&stat_lock);
    total_iters += iters;
    total_new += newcov;
    total_ring += w->ring_rounds;
    pthread_mutex_unlock(&stat_lock);
    return NULL;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    int threads = 2, seconds = 60;
    g_seed = 0x9e3779b97f4a7c15ull;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--threads") && i + 1 < argc)
            threads = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc)
            seconds = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--seed") && i + 1 < argc)
            g_seed = strtoull(argv[++i], NULL, 0);
    }
    /* Block every blockable signal so a stray self-directed signal (from a
     * random syscall that slipped through) cannot kill the fuzzer. */
    sigset_t all;
    sigfillset(&all);
    sigprocmask(SIG_BLOCK, &all, NULL);
    /* fd 0 is the console: a random read(0) would block forever. Make the
     * console description non-blocking too (dups of fd 1/2 share it). */
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
        dup2(devnull, 0);
        if (devnull != 0)
            close(devnull);
    }
    fcntl(1, F_SETFL, fcntl(1, F_GETFL) | O_NONBLOCK);
    fcntl(2, F_SETFL, fcntl(2, F_GETFL) | O_NONBLOCK);
    if (aurora_kcov(AURORA_KCOV_AVAILABLE, 0, NULL) <= 0) {
        aurora_test_event("FUZZ_NOCOV coverage unavailable (build the fuzz variant)");
        return 1;
    }
    if (threads < 1)
        threads = 1;
    if (threads > 8)
        threads = 8;
    /* Reserve the memory-syscall sandbox. */
    g_sandbox_size = 64 * 1024 * 1024;
    void *sb = mmap(NULL, g_sandbox_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (sb != MAP_FAILED)
        g_sandbox = (uintptr_t)sb;
    aurora_test_event("FUZZ_START threads=%d seconds=%d syscalls=%d", threads, seconds, SYS_COUNT_09);
    static struct worker workers[8];
    pthread_t tid[8];
    /* 2.0d: one ring per worker, made before any worker runs (so before the
     * sandbox has holes) and moved to a high descriptor that random calls
     * are unlikely to close. */
    for (int i = 0; i < threads; i++) {
        struct aring *r = &workers[i].ring;
        if (aring_queue_init(16, r, 0) == 0) {
            int hi = 60 - i;
            if (dup2(r->fd, hi) == hi) {
                close(r->fd);
                r->fd = hi;
            }
            workers[i].have_ring = 1;
        }
    }
    for (int i = 0; i < threads; i++) {
        workers[i].seed = g_seed + (uint64_t)i * 0x1000193u + 1;
        pthread_create(&tid[i], NULL, worker_main, &workers[i]);
    }
    while (__atomic_load_n(&ready, __ATOMIC_SEQ_CST) < threads)
        usleep(1000);
    go = 1;
    uint64_t start = aurora_uptime_ms();
    uint64_t next = start + 1000;
    while (aurora_uptime_ms() - start < (uint64_t)seconds * 1000) {
        if (aurora_uptime_ms() >= next) {
            next += 1000;
            pthread_mutex_lock(&stat_lock);
            uint64_t it = total_iters, nw = total_new, fd = findings;
            pthread_mutex_unlock(&stat_lock);
            uint32_t cov = 0;
            for (size_t b = 0; b < sizeof covmap; b++)
                for (int k = 0; k < 8; k++)
                    cov += (covmap[b] >> k) & 1;
            uint64_t beats = 0;
            for (int i = 0; i < threads; i++)
                beats += workers[i].beats;
            uint64_t rr = 0;
            for (int i = 0; i < threads; i++)
                rr += workers[i].ring_rounds;
            /* The fuzzer's own memory: its RLIMIT_AS (random setrlimit
             * calls can lower it) and its resident size. */
            struct aurora_rlimit as = { 0, 0 };
            aurora_getrlimit(AURORA_RLIMIT_AS, &as);
            static struct aurora_procs ps;
            uint64_t rss = 0;
            if (aurora_proclist(&ps) == 0)
                for (uint32_t i = 0; i < ps.n; i++)
                    if (ps.p[i].pid == getpid())
                        rss = ps.p[i].mem_kib;
            aurora_test_event("FUZZ_PROGRESS t=%llu iters=%llu coverage=%u corpus_new=%llu findings=%llu ring_rounds=%llu "
                              "as_limit=%llx rss_kib=%llu",
                              (unsigned long long)((aurora_uptime_ms() - start) / 1000),
                              (unsigned long long)(beats > it ? beats : it), cov, (unsigned long long)nw,
                              (unsigned long long)fd, (unsigned long long)rr, (unsigned long long)as.cur,
                              (unsigned long long)rss);
            /* Stall detector: a worker whose beat counter did not move for
             * 10 s is reported with the call it is stuck in. */
            static uint64_t lastbeat[8], stuck_for[8];
            for (int i = 0; i < threads; i++) {
                if (workers[i].beats == lastbeat[i]) {
                    if (++stuck_for[i] == 10)
                        aurora_test_event("FUZZ_STUCK worker=%d nr=%ld a0=%lx a1=%lx a2=%lx a3=%lx", i,
                                          workers[i].cur_nr, (unsigned long)workers[i].cur_a[0],
                                          (unsigned long)workers[i].cur_a[1], (unsigned long)workers[i].cur_a[2],
                                          (unsigned long)workers[i].cur_a[3]);
                } else {
                    stuck_for[i] = 0;
                }
                lastbeat[i] = workers[i].beats;
            }
        }
        usleep(100000);
    }
    running = 0;
    for (int i = 0; i < threads; i++)
        pthread_join(tid[i], NULL);
    uint32_t cov = 0;
    for (size_t b = 0; b < sizeof covmap; b++)
        for (int k = 0; k < 8; k++)
            cov += (covmap[b] >> k) & 1;
    aurora_test_event("FUZZ_DONE iters=%llu coverage=%u findings=%llu seconds=%d ring_rounds=%llu",
                      (unsigned long long)total_iters, cov, (unsigned long long)findings, seconds,
                      (unsigned long long)total_ring);
    return 0;
}
