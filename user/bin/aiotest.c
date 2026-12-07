/* 2.0d: acceptance tests and benchmarks for the asynchronous I/O rings
 * (driven by tools/aio_test.py). Every scenario prints
 *   @@AIO_RESULT test=<name> ok=<0|1> checks=<n> failed=<n> <details>
 * and each failed check as @@AIO_FAIL test=<name> what=<...>.
 *
 * Usage: aiotest basic | overflow | threads [N] | cancel | exitleak [ROUNDS]
 *        | inherit | signal | garbage [ITERS] | bench [OPS]
 *        | probefd FD   (helper: exit 0 if FD is not open)
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <aurora.h>
#include <aurora_aio.h>

int pipe2(int fds[2], int flags);
extern char **environ;

static const char *g_test = "?";
static int g_checks, g_failed;

#define EXPECT(cond, ...)                                                      \
    do {                                                                       \
        g_checks++;                                                            \
        if (!(cond)) {                                                         \
            g_failed++;                                                        \
            char _b[160];                                                      \
            snprintf(_b, sizeof _b, __VA_ARGS__);                              \
            aurora_test_event("AIO_FAIL test=%s line=%d what=%s", g_test, __LINE__, _b); \
        }                                                                      \
    } while (0)

static void begin(const char *name)
{
    g_test = name;
    g_checks = g_failed = 0;
}

static int finish(const char *extra)
{
    aurora_test_event("AIO_RESULT test=%s ok=%d checks=%d failed=%d %s", g_test, g_failed == 0, g_checks, g_failed,
                      extra ? extra : "");
    return g_failed ? 1 : 0;
}

/* Waits for `n` CQEs and stores res by user_data (< 256) in res[]; returns
 * how many arrived. */
static int collect(struct aring *r, int n, int32_t *res, int64_t timeout_ns)
{
    int got = 0;
    while (got < n) {
        struct aurora_aio_cqe *c;
        int e = aring_wait_cqe_timeout(r, &c, timeout_ns);
        if (e < 0)
            break;
        if (c->user_data < 256)
            res[c->user_data] = c->res;
        aring_cqe_seen(r, c);
        got++;
    }
    return got;
}

static struct aurora_aio_sqe *sqe(struct aring *r, uint64_t ud)
{
    struct aurora_aio_sqe *s = aring_get_sqe(r);
    if (!s) {
        aring_submit(r);
        s = aring_get_sqe(r);
    }
    if (s)
        aring_sqe_set_data(s, ud);
    return s;
}

static uint64_t now_ms(void) { return aurora_uptime_ms(); }

static void global_counts(uint32_t *rings, uint32_t *ops)
{
    struct aring probe;
    *rings = *ops = 0xFFFFFFFF;
    if (aring_queue_init(1, &probe, 0))
        return;
    struct aurora_aio_stats st;
    if (aring_stats(&probe, &st) == 0) {
        *rings = st.rings_open - 1; /* not counting the probe */
        *ops = st.ops_parked;
    }
    aring_queue_exit(&probe);
}

/* ---- basic -------------------------------------------------------------------- */

static int t_basic(void)
{
    begin("basic");
    struct aring r;
    int32_t res[256];
    int rc = aring_queue_init(32, &r, 0);
    EXPECT(rc == 0, "setup rc=%d", rc);
    if (rc)
        return finish("");
    EXPECT(r.sq_entries == 32 && r.cq_entries == 64, "sizes %u/%u", r.sq_entries, r.cq_entries);
    EXPECT(r.features & AURORA_AIO_FEAT_BACKLOG, "features %x", r.features);

    /* Files: pwrite/pread at offsets, then the descriptor's own offset. */
    int fd = open("/home/aio_basic.dat", O_RDWR | O_CREAT | O_TRUNC, 0644);
    EXPECT(fd >= 0, "open errno=%d", errno);
    char a[100], b[50], rb[400];
    for (int i = 0; i < 100; i++)
        a[i] = (char)('A' + i % 26);
    memset(b, 'z', sizeof b);
    memset(rb, 0x55, sizeof rb);
    memset(res, 0x7f, sizeof res);
    aring_prep_write(sqe(&r, 1), fd, a, 100, 0);
    aring_prep_write(sqe(&r, 2), fd, b, 50, 200);
    aring_prep_read(sqe(&r, 3), fd, rb, 400, 0);
    aring_prep_fsync(sqe(&r, 4), fd);
    aring_prep_nop(sqe(&r, 5));
    rc = aring_submit_and_wait(&r, 5);
    EXPECT(rc == 5, "submit rc=%d", rc);
    EXPECT(collect(&r, 5, res, 2000000000ll) == 5, "5 completions");
    EXPECT(res[1] == 100 && res[2] == 50 && res[3] == 250, "rw res %d %d %d", res[1], res[2], res[3]);
    EXPECT(res[4] == 0 && res[5] == 0, "fsync/nop res %d %d", res[4], res[5]);
    int zeros = 1;
    for (int i = 100; i < 200; i++)
        zeros &= rb[i] == 0;
    EXPECT(!memcmp(rb, a, 100) && zeros && !memcmp(rb + 200, b, 50), "file content");
    EXPECT(lseek(fd, 0, SEEK_CUR) == 0, "pwrite/pread moved the offset to %ld", (long)lseek(fd, 0, SEEK_CUR));
    aring_prep_read(sqe(&r, 6), fd, rb, 10, AURORA_AIO_OFF_CURRENT);
    aring_submit_and_wait(&r, 1);
    collect(&r, 1, res, 2000000000ll);
    EXPECT(res[6] == 10 && !memcmp(rb, a, 10), "read at the current offset res=%d", res[6]);
    EXPECT(lseek(fd, 0, SEEK_CUR) == 10, "current offset advanced to %ld", (long)lseek(fd, 0, SEEK_CUR));

    /* A pipe: POLL and READ park until a plain write() makes them ready. */
    int p[2];
    pipe2(p, 0);
    char pb[16] = { 0 };
    aring_prep_poll(sqe(&r, 10), p[0], POLLIN);
    aring_prep_read(sqe(&r, 11), p[0], pb, 16, AURORA_AIO_OFF_CURRENT);
    rc = aring_submit(&r);
    EXPECT(rc == 2, "pipe submit rc=%d", rc);
    struct aurora_aio_stats st;
    aring_stats(&r, &st);
    EXPECT(aring_cq_ready(&r) == 0 && st.parked_now == 2, "parked: ready=%u parked=%u", aring_cq_ready(&r),
           st.parked_now);
    write(p[1], "ping", 4);
    EXPECT(collect(&r, 2, res, 2000000000ll) == 2, "pipe completions");
    EXPECT((res[10] & POLLIN) && res[11] == 4 && !memcmp(pb, "ping", 4), "poll=%x read=%d", res[10], res[11]);

    /* Local sockets: RECV parks, SEND (in the same submission) completes it. */
    int sv[2];
    aurora_socketpair(sv, 0);
    char sb[16] = { 0 };
    aring_prep_recv(sqe(&r, 20), sv[1], sb, sizeof sb);
    aring_prep_send(sqe(&r, 21), sv[0], "msg", 3);
    aring_submit_and_wait(&r, 2);
    EXPECT(collect(&r, 2, res, 2000000000ll) == 2, "socket completions");
    EXPECT(res[20] == 3 && res[21] == 3 && !memcmp(sb, "msg", 3), "send=%d recv=%d", res[21], res[20]);

    /* ACCEPT on a listening local socket. */
    int lfd = aurora_local_listen("aiotest.basic", 4, 0);
    EXPECT(lfd >= 0, "listen errno=%d", errno);
    aring_prep_accept(sqe(&r, 30), lfd, O_CLOEXEC);
    aring_submit(&r);
    EXPECT(aring_cq_ready(&r) == 0, "accept parked");
    int cfd = aurora_local_connect("aiotest.basic", 0);
    EXPECT(collect(&r, 1, res, 2000000000ll) == 1, "accept completion");
    EXPECT(res[30] >= 0 && (fcntl(res[30], F_GETFD) & FD_CLOEXEC), "accept res=%d", res[30]);
    if (res[30] >= 0)
        close(res[30]);
    close(cfd);

    /* TIMEOUT: by time, and by completion count. */
    struct aurora_timespec ts = { 0, 50 * 1000000 };
    uint64_t t0 = now_ms();
    aring_prep_timeout(sqe(&r, 40), &ts, 0);
    aring_submit_and_wait(&r, 1);
    collect(&r, 1, res, 2000000000ll);
    uint64_t el = now_ms() - t0;
    EXPECT(res[40] == -AURORA_ETIME && el >= 45 && el < 1000, "timeout res=%d after %llu ms", res[40],
           (unsigned long long)el);
    struct aurora_timespec ten = { 10, 0 };
    t0 = now_ms();
    aring_prep_timeout(sqe(&r, 41), &ten, 2);
    aring_prep_nop(sqe(&r, 42));
    aring_prep_nop(sqe(&r, 43));
    aring_submit_and_wait(&r, 3);
    collect(&r, 3, res, 2000000000ll);
    el = now_ms() - t0;
    EXPECT(res[41] == 0 && el < 2000, "count timeout res=%d after %llu ms", res[41], (unsigned long long)el);

    /* CANCEL: a parked RECV, and a user_data nobody has. */
    aring_prep_recv(sqe(&r, 50), sv[1], sb, sizeof sb);
    aring_prep_cancel(sqe(&r, 51), 50, 0);
    aring_prep_cancel(sqe(&r, 52), 999, 0);
    aring_submit_and_wait(&r, 3);
    collect(&r, 3, res, 2000000000ll);
    EXPECT(res[50] == -AURORA_ECANCELED && res[51] == 0 && res[52] == -AURORA_ENOENT, "cancel %d %d %d", res[50],
           res[51], res[52]);

    /* Error codes. */
    aring_prep_read(sqe(&r, 60), 999, rb, 4, 0);                        /* not open */
    aring_prep_read(sqe(&r, 61), r.fd, rb, 4, 0);                       /* the ring itself */
    aring_prep_read(sqe(&r, 62), p[0], rb, 4, 0);                       /* pread on a pipe */
    aring_prep_nop(sqe(&r, 63));
    r.sqes[(r.sqe_tail - 1) & r.sq_mask].opcode = 99;                     /* unknown opcode */
    aring_prep_read(sqe(&r, 64), p[0], rb, 4, AURORA_AIO_OFF_CURRENT);  /* NOWAIT, empty pipe */
    aring_sqe_set_flags(&r.sqes[(r.sqe_tail - 1) & r.sq_mask], AURORA_AIO_SQE_NOWAIT);
    aring_prep_recv(sqe(&r, 65), fd, rb, 4);                            /* not a socket */
    aring_prep_read(sqe(&r, 66), fd, (void *)0x10, 4, 0);               /* bad buffer */
    struct aurora_timespec bad = { 0, 2000000000 };
    aring_prep_timeout(sqe(&r, 67), &bad, 0);                           /* nsec out of range */
    aring_prep_timeout(sqe(&r, 68), (void *)0x10, 0);                   /* bad timespec pointer */
    aring_prep_nop(sqe(&r, 69));
    r.sqes[(r.sqe_tail - 1) & r.sq_mask].reserved[1] = 1;                 /* reserved field set */
    aring_submit_and_wait(&r, 10);
    EXPECT(collect(&r, 10, res, 2000000000ll) == 10, "error completions");
    EXPECT(res[60] == -AURORA_EBADF, "bad fd %d", res[60]);
    EXPECT(res[61] == -AURORA_EINVAL, "ring as target %d", res[61]);
    EXPECT(res[62] == -AURORA_ESPIPE, "pread on pipe %d", res[62]);
    EXPECT(res[63] == -AURORA_EINVAL, "unknown opcode %d", res[63]);
    EXPECT(res[64] == -AURORA_EAGAIN, "nowait %d", res[64]);
    EXPECT(res[65] == -AURORA_ENOTSOCK, "recv on file %d", res[65]);
    EXPECT(res[66] == -AURORA_EFAULT, "bad buffer %d", res[66]);
    EXPECT(res[67] == -AURORA_EINVAL, "bad timespec %d", res[67]);
    EXPECT(res[68] == -AURORA_EFAULT, "bad timespec ptr %d", res[68]);
    EXPECT(res[69] == -AURORA_EINVAL, "reserved %d", res[69]);
    aring_stats(&r, &st);
    EXPECT(st.invalid >= 2 && r.hdr->sq_invalid >= 2, "invalid counted %llu/%u", (unsigned long long)st.invalid,
           r.hdr->sq_invalid);

    /* A sq_tail far ahead of the kernel's head is refused; restoring it works. */
    __atomic_store_n(&r.hdr->sq_tail, r.hdr->sq_head + 1000, __ATOMIC_RELEASE);
    long e = aring_sys_enter(r.fd, 1, 0, 0, 0);
    EXPECT(e == -AURORA_EINVAL, "garbage tail enter=%ld", e);
    __atomic_store_n(&r.hdr->sq_tail, r.sqe_tail, __ATOMIC_RELEASE);
    aring_prep_nop(sqe(&r, 70));
    EXPECT(aring_submit_and_wait(&r, 1) == 1, "ring usable after a bad tail");
    collect(&r, 1, res, 2000000000ll);

    /* poll() on the ring descriptor; enter argument errors. */
    aring_prep_nop(sqe(&r, 71));
    aring_submit(&r);
    struct pollfd pf = { r.fd, POLLIN, 0 };
    EXPECT(poll(&pf, 1, 0) == 1 && (pf.revents & POLLIN), "poll on ring revents=%x", pf.revents);
    collect(&r, 1, res, 2000000000ll);
    EXPECT(aring_sys_enter(r.fd, 0, 0, 1, 0) == -AURORA_EINVAL, "enter flags");
    EXPECT(aring_sys_enter(r.fd, 0, 65, 0, 0) == -AURORA_EINVAL, "min_complete > cq");
    EXPECT(aring_sys_enter(fd, 0, 0, 0, 0) == -AURORA_EINVAL, "enter on a file");
    EXPECT(aring_sys_enter(999, 0, 0, 0, 0) == -AURORA_EBADF, "enter on a bad fd");
    EXPECT(aring_sys_enter(r.fd, 0, 1, 0, 30 * 1000000ll) == -AURORA_ETIME, "wait timeout");

    /* Set-up argument errors and the per-process ring limit. */
    struct aurora_aio_params pp;
    memset(&pp, 0, sizeof pp);
    pp.sq_entries = 3;
    EXPECT(aring_sys_setup(&pp) == -AURORA_EINVAL, "sq not a power of two");
    pp.sq_entries = 8;
    pp.reserved[3] = 1;
    EXPECT(aring_sys_setup(&pp) == -AURORA_EINVAL, "reserved set");
    EXPECT(aring_sys_setup((void *)0x10) == -AURORA_EFAULT, "bad params pointer");
    struct aring more[AURORA_AIO_MAX_RINGS];
    int made = 0;
    for (unsigned i = 0; i < AURORA_AIO_MAX_RINGS; i++)
        if (aring_queue_init(4, &more[i], 0) == 0)
            made++;
    EXPECT(made == AURORA_AIO_MAX_RINGS - 1, "rings made %d", made);
    struct aring extra;
    rc = aring_queue_init(4, &extra, 0);
    EXPECT(rc == -AURORA_EMFILE, "ring limit rc=%d", rc);
    for (int i = 0; i < made; i++)
        aring_queue_exit(&more[i]);

    aring_stats(&r, &st);
    char extra_s[160];
    snprintf(extra_s, sizeof extra_s, "submitted=%llu completed=%llu parked_total=%llu retries=%llu",
             (unsigned long long)st.submitted, (unsigned long long)st.completed,
             (unsigned long long)st.parked_total, (unsigned long long)st.retries);
    close(lfd);
    close(sv[0]);
    close(sv[1]);
    close(p[0]);
    close(p[1]);
    close(fd);
    unlink("/home/aio_basic.dat");
    aring_queue_exit(&r);
    return finish(extra_s);
}

/* ---- overflow ----------------------------------------------------------------- */

static int t_overflow(void)
{
    begin("overflow");
    struct aring r;
    struct aurora_aio_params pp;
    memset(&pp, 0, sizeof pp);
    pp.sq_entries = 8;
    pp.cq_entries = 8;
    int rc = aring_queue_init_params(&r, &pp);
    EXPECT(rc == 0, "setup %d", rc);
    if (rc)
        return finish("");
    uint64_t ud = 0;
    for (int round = 0; round < 2; round++) {
        for (int i = 0; i < 8; i++)
            aring_prep_nop(sqe(&r, ud++));
        rc = aring_submit(&r);
        EXPECT(rc == 8, "round %d submit %d", round, rc);
    }
    EXPECT(aring_cq_ready(&r) == 8, "cq ready %u", aring_cq_ready(&r));
    EXPECT(aring_cq_overflowed(&r), "overflow flag");
    EXPECT(r.hdr->cq_overflow == 8, "overflow count %u", r.hdr->cq_overflow);
    struct aurora_aio_stats st;
    aring_stats(&r, &st);
    EXPECT(st.backlog_now == 8, "backlog %u", st.backlog_now);
    aring_prep_nop(sqe(&r, ud++));
    rc = aring_submit(&r);
    EXPECT(rc == -AURORA_EBUSY, "in-flight limit rc=%d", rc);
    uint64_t want = 0;
    int bad = 0;
    for (int guard = 0; guard < 100 && want < ud; guard++) {
        struct aurora_aio_cqe *c;
        while (aring_peek_cqe(&r, &c) == 0) {
            bad += c->user_data != want || c->res != 0;
            want++;
            aring_cqe_seen(&r, c);
        }
        aring_submit(&r);
    }
    EXPECT(want == ud && !bad, "drained %llu of %llu in order (bad %d)", (unsigned long long)want,
           (unsigned long long)ud, bad);
    EXPECT(!aring_cq_overflowed(&r), "overflow flag cleared");
    aring_queue_exit(&r);
    return finish("cq=8 submitted=17 backlog_peak=8 order=kept");
}

/* ---- threads -------------------------------------------------------------------- */

#define T_ITERS 150
static struct aring g_shared;
static pthread_mutex_t g_shared_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile int g_reaper_stop;
static uint8_t g_seen[16][T_ITERS];
static int g_dups, g_errs[16], g_shared_done;

struct targ {
    int id;
};

static void *t_worker(void *arg)
{
    int id = ((struct targ *)arg)->id;
    struct aring r;
    if (aring_queue_init(16, &r, 0)) {
        g_errs[id]++;
        return NULL;
    }
    int p[2];
    pipe2(p, 0);
    char path[40];
    snprintf(path, sizeof path, "/home/aio_t%d.dat", id);
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    for (int k = 0; k < T_ITERS; k++) {
        char msg[32], in[32] = { 0 }, back[32] = { 0 };
        snprintf(msg, sizeof msg, "t%02d-k%04d-0123456789abcdefgh", id, k);
        int32_t res[256];
        memset(res, 0, sizeof res);
        /* READ first: it parks, then the WRITE in the same batch wakes it. */
        aring_prep_read(sqe(&r, 2), p[0], in, 32, AURORA_AIO_OFF_CURRENT);
        aring_prep_write(sqe(&r, 1), p[1], msg, 32, AURORA_AIO_OFF_CURRENT);
        aring_prep_write(sqe(&r, 3), fd, msg, 32, (uint64_t)(k % 64) * 32);
        aring_prep_read(sqe(&r, 4), fd, back, 32, (uint64_t)(k % 64) * 32);
        aring_submit_and_wait(&r, 4);
        if (collect(&r, 4, res, 5000000000ll) != 4 || res[1] != 32 || res[2] != 32 || res[3] != 32 || res[4] != 32 ||
            memcmp(in, msg, 32) || memcmp(back, msg, 32))
            g_errs[id]++;
        /* The shared ring: one SQE under the lock; a reaper thread waits. */
        pthread_mutex_lock(&g_shared_lock);
        struct aurora_aio_sqe *s;
        while ((s = aring_get_sqe(&g_shared)) == NULL) {
            aring_submit(&g_shared);
            pthread_mutex_unlock(&g_shared_lock);
            sched_yield();
            pthread_mutex_lock(&g_shared_lock);
        }
        if (k & 1) {
            static const struct aurora_timespec ms1 = { 0, 1000000 };
            aring_prep_timeout(s, &ms1, 0);
        } else {
            aring_prep_nop(s);
        }
        aring_sqe_set_data(s, ((uint64_t)id << 32) | (uint64_t)k);
        aring_submit(&g_shared); /* may be EBUSY: the SQE stays queued */
        pthread_mutex_unlock(&g_shared_lock);
    }
    close(fd);
    unlink(path);
    close(p[0]);
    close(p[1]);
    aring_queue_exit(&r);
    return NULL;
}

static void *t_reaper(void *arg)
{
    (void)arg;
    while (!g_reaper_stop) {
        struct aurora_aio_cqe *c;
        if (aring_wait_cqe_timeout(&g_shared, &c, 200 * 1000000ll) != 0)
            continue;
        uint32_t id = (uint32_t)(c->user_data >> 32), k = (uint32_t)c->user_data;
        int want = (k & 1) ? -AURORA_ETIME : 0;
        if (id < 16 && k < T_ITERS) {
            if (g_seen[id][k])
                g_dups++;
            g_seen[id][k] = 1;
        }
        if (c->res != want)
            g_errs[15]++;
        __atomic_add_fetch(&g_shared_done, 1, __ATOMIC_SEQ_CST);
        aring_cqe_seen(&g_shared, c);
    }
    return NULL;
}

static int t_threads(int n)
{
    begin("threads");
    if (n < 1)
        n = 1;
    if (n > 6)
        n = 6; /* + the shared ring: within AURORA_AIO_MAX_RINGS per process */
    int rc = aring_queue_init(64, &g_shared, 0);
    EXPECT(rc == 0, "shared ring %d", rc);
    pthread_t tid[8], reaper;
    struct targ ta[8];
    pthread_create(&reaper, NULL, t_reaper, NULL);
    uint64_t t0 = now_ms();
    for (int i = 0; i < n; i++) {
        ta[i].id = i;
        pthread_create(&tid[i], NULL, t_worker, &ta[i]);
    }
    for (int i = 0; i < n; i++)
        pthread_join(tid[i], NULL);
    /* Push out anything still queued in the shared SQ, then wait. */
    for (int guard = 0; guard < 2000 && __atomic_load_n(&g_shared_done, __ATOMIC_SEQ_CST) < n * T_ITERS; guard++) {
        pthread_mutex_lock(&g_shared_lock);
        aring_submit(&g_shared);
        pthread_mutex_unlock(&g_shared_lock);
        usleep(5000);
    }
    g_reaper_stop = 1;
    pthread_join(reaper, NULL);
    int missing = 0, errs = 0;
    for (int i = 0; i < n; i++) {
        errs += g_errs[i];
        for (int k = 0; k < T_ITERS; k++)
            missing += !g_seen[i][k];
    }
    EXPECT(errs == 0, "per-thread ring errors %d", errs);
    EXPECT(g_errs[15] == 0, "shared ring wrong results %d", g_errs[15]);
    EXPECT(missing == 0 && g_dups == 0, "shared completions missing %d duplicated %d", missing, g_dups);
    struct aurora_aio_stats st;
    aring_stats(&g_shared, &st);
    aring_queue_exit(&g_shared);
    char extra[200];
    snprintf(extra, sizeof extra, "threads=%d ops=%d shared=%d ms=%llu shared_waits=%llu", n, n * T_ITERS * 4,
             n * T_ITERS, (unsigned long long)(now_ms() - t0), (unsigned long long)st.waits);
    return finish(extra);
}

/* ---- cancel ---------------------------------------------------------------------- */

static int t_cancel(void)
{
    begin("cancel");
    uint32_t rings0, ops0;
    global_counts(&rings0, &ops0);
    struct aring r;
    int rc = aring_queue_init(128, &r, 0);
    EXPECT(rc == 0, "setup %d", rc);
    int sv[2];
    aurora_socketpair(sv, 0);
    static char bufs[96][8];
    for (int i = 0; i < 64; i++)
        aring_prep_recv(sqe(&r, (uint64_t)i), sv[1], bufs[i], 8);
    rc = aring_submit(&r);
    struct aurora_aio_stats st;
    aring_stats(&r, &st);
    EXPECT(rc == 64 && st.parked_now == 64, "64 parked (rc=%d parked=%u)", rc, st.parked_now);
    for (int i = 0; i < 32; i++)
        aring_prep_cancel(sqe(&r, 1000 + (uint64_t)i), (uint64_t)i, 0);
    aring_submit(&r);
    int cancelled = 0, cancel_ok = 0, other = 0;
    for (int i = 0; i < 64; i++) {
        struct aurora_aio_cqe *c;
        if (aring_wait_cqe_timeout(&r, &c, 2000000000ll))
            break;
        if (c->user_data < 32 && c->res == -AURORA_ECANCELED)
            cancelled++;
        else if (c->user_data >= 1000 && c->res == 0)
            cancel_ok++;
        else
            other++;
        aring_cqe_seen(&r, c);
    }
    EXPECT(cancelled == 32 && cancel_ok == 32 && other == 0, "individual cancel %d/%d/%d", cancelled, cancel_ok,
           other);
    for (int i = 0; i < 32; i++)
        aring_prep_recv(sqe(&r, 7777), sv[1], bufs[64 + i], 8);
    aring_prep_cancel(sqe(&r, 7778), 7777, AURORA_AIO_CANCEL_ALL);
    aring_submit(&r);
    int all = 0, res_all = -1;
    for (int i = 0; i < 33; i++) {
        struct aurora_aio_cqe *c;
        if (aring_wait_cqe_timeout(&r, &c, 2000000000ll))
            break;
        if (c->user_data == 7777 && c->res == -AURORA_ECANCELED)
            all++;
        if (c->user_data == 7778)
            res_all = c->res;
        aring_cqe_seen(&r, c);
    }
    EXPECT(all == 32 && res_all == 32, "cancel-all %d res=%d", all, res_all);
    aring_stats(&r, &st);
    EXPECT(st.parked_now == 32 && st.cancelled == 64, "left parked %u cancelled %llu", st.parked_now,
           (unsigned long long)st.cancelled);
    /* Close the ring with 32 receives still parked: they are dropped, and
     * do not consume data sent afterwards. */
    aring_queue_exit(&r);
    uint32_t rings1, ops1;
    global_counts(&rings1, &ops1);
    EXPECT(rings1 == rings0 && ops1 == ops0, "global rings %u->%u ops %u->%u", rings0, rings1, ops0, ops1);
    aurora_send(sv[0], "after", 5);
    char got[8] = { 0 };
    long n = read(sv[1], got, sizeof got);
    EXPECT(n == 5 && !memcmp(got, "after", 5), "data after close went to read() (n=%ld)", n);
    close(sv[0]);
    close(sv[1]);
    return finish("parked=64 cancelled_one_by_one=32 cancel_all=32 closed_with_parked=32");
}

/* ---- exit / kill / exec with operations in flight --------------------------------- */

static void *blocked_waiter(void *arg)
{
    struct aring *r = arg;
    struct aurora_aio_cqe *c;
    aring_wait_cqe(r, &c); /* never completes */
    return NULL;
}

static void inflight_child(int mode, int ready_fd)
{
    static struct aring rr[2];
    int sv[2], p[2];
    aurora_socketpair(sv, 0);
    pipe2(p, 0);
    static char buf[64];
    static const struct aurora_timespec hour = { 3600, 0 };
    for (int k = 0; k < 2; k++) {
        if (aring_queue_init(64, &rr[k], 0))
            _exit(20);
        for (int i = 0; i < 50; i++) {
            struct aurora_aio_sqe *s = aring_get_sqe(&rr[k]);
            if (i % 3 == 0)
                aring_prep_recv(s, sv[1], buf, sizeof buf);
            else if (i % 3 == 1)
                aring_prep_poll(s, p[0], POLLIN);
            else
                aring_prep_timeout(s, &hour, 0);
            aring_sqe_set_data(s, (uint64_t)i);
        }
        if (aring_submit(&rr[k]) != 50)
            _exit(21);
    }
    pthread_t t;
    pthread_create(&t, NULL, blocked_waiter, &rr[0]);
    usleep(20000);
    if (mode == 2) {
        char fdarg[16];
        snprintf(fdarg, sizeof fdarg, "%d", rr[0].fd);
        char *argv[] = { "aiotest", "probefd", fdarg, NULL };
        execve("/system/bin/aiotest", argv, environ);
        _exit(22);
    }
    write(ready_fd, "r", 1);
    if (mode == 0)
        _exit(0);
    for (;;)
        pause(); /* killed by the parent */
}

static void measure(uint64_t *free_pages, uint64_t *heap, uint32_t *rings, uint32_t *ops)
{
    usleep(100000);
    struct aurora_sysinfo si;
    aurora_sysinfo(&si);
    struct aurora_klog k;
    aurora_klog(&k);
    *free_pages = si.free_pages;
    *heap = k.heap_used;
    global_counts(rings, ops);
}

static int t_exitleak(int rounds)
{
    begin("exitleak");
    uint64_t fp0, h0, fp1, h1;
    uint32_t r0, o0, r1, o1;
    int bad_status = 0;
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1)
            measure(&fp0, &h0, &r0, &o0);
        int n = pass == 0 ? 3 : rounds;
        for (int i = 0; i < n; i++) {
            int mode = i % 3; /* 0 exit, 1 SIGKILL, 2 exec */
            int rp[2];
            pipe2(rp, 0);
            pid_t pid = fork();
            if (pid == 0) {
                close(rp[0]);
                inflight_child(mode, rp[1]);
            }
            close(rp[1]);
            char c;
            if (mode != 2)
                read(rp[0], &c, 1);
            if (mode == 1) {
                usleep(10000);
                kill(pid, SIGKILL);
            }
            close(rp[0]);
            int st = 0;
            waitpid(pid, &st, 0);
            int ok = mode == 0 ? (WIFEXITED(st) && WEXITSTATUS(st) == 0)
                     : mode == 1 ? (WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL)
                                 : (WIFEXITED(st) && WEXITSTATUS(st) == 0); /* probefd: ring closed by exec */
            if (!ok) {
                bad_status++;
                aurora_test_event("AIO_FAIL test=exitleak what=child mode=%d status=0x%x", mode, st);
            }
        }
    }
    measure(&fp1, &h1, &r1, &o1);
    long long dp = (long long)fp0 - (long long)fp1, dh = (long long)h1 - (long long)h0;
    EXPECT(bad_status == 0, "child statuses %d bad", bad_status);
    EXPECT(r1 == r0 && o1 == o0, "rings %u->%u parked ops %u->%u", r0, r1, o0, o1);
    /* One round holds 2 rings (6 pages) + 100 parked operations; a leak of
     * any of it over `rounds` rounds is far above these bounds. */
    EXPECT(dp <= 16, "free pages %llu -> %llu (lost %lld)", (unsigned long long)fp0, (unsigned long long)fp1, dp);
    EXPECT(dh <= 32768, "kernel heap %llu -> %llu (+%lld)", (unsigned long long)h0, (unsigned long long)h1, dh);
    char extra[200];
    snprintf(extra, sizeof extra,
             "rounds=%d free_before=%llu free_after=%llu pages_lost=%lld heap_before=%llu heap_after=%llu rings=%u ops=%u",
             rounds, (unsigned long long)fp0, (unsigned long long)fp1, dp, (unsigned long long)h0,
             (unsigned long long)h1, r1, o1);
    return finish(extra);
}

/* ---- not inherited: fork, spawn, exec, descriptor passing -------------------------- */

static jmp_buf g_jb; /* newlib has no sigsetjmp: SA_NODEFER keeps SIGSEGV unblocked */
static void on_segv(int sig)
{
    (void)sig;
    longjmp(g_jb, 1);
}

static int t_inherit(void)
{
    begin("inherit");
    struct aring r;
    int rc = aring_queue_init(8, &r, 0);
    EXPECT(rc == 0, "setup %d", rc);
    aring_prep_nop(sqe(&r, 1));
    aring_submit(&r);
    pid_t pid = fork();
    if (pid == 0) {
        if (fcntl(r.fd, F_GETFD) != -1 || errno != EBADF)
            _exit(10);
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = on_segv;
        sa.sa_flags = SA_NODEFER;
        sigaction(SIGSEGV, &sa, NULL);
        if (setjmp(g_jb) == 0) {
            volatile uint32_t x = r.hdr->cq_tail; /* the mapping must be gone */
            (void)x;
            _exit(11);
        }
        _exit(0);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    EXPECT(WIFEXITED(st) && WEXITSTATUS(st) == 0, "fork child status 0x%x (10: fd open, 11: mapped)", st);
    /* posix_spawn without file actions inherits every non-CLOEXEC fd, but not rings. */
    char fdarg[16];
    snprintf(fdarg, sizeof fdarg, "%d", r.fd);
    char *argv[] = { "aiotest", "probefd", fdarg, NULL };
    pid_t sp;
    rc = posix_spawn(&sp, "/system/bin/aiotest", NULL, NULL, argv, environ);
    st = -1;
    if (rc == 0)
        waitpid(sp, &st, 0);
    EXPECT(rc == 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0, "spawned child sees the ring (rc=%d st=0x%x)", rc, st);
    /* exec in a fork: the ring is closed even without FD_CLOEXEC. */
    pid = fork();
    if (pid == 0) {
        struct aring c;
        if (aring_queue_init(4, &c, 0))
            _exit(30);
        char a2[16];
        snprintf(a2, sizeof a2, "%d", c.fd);
        char *av[] = { "aiotest", "probefd", a2, NULL };
        execve("/system/bin/aiotest", av, environ);
        _exit(31);
    }
    waitpid(pid, &st, 0);
    EXPECT(WIFEXITED(st) && WEXITSTATUS(st) == 0, "exec closes rings (st=0x%x)", st);
    /* Descriptor passing over a local socket is refused. */
    int sv[2];
    aurora_socketpair(sv, 0);
    int fds[1] = { r.fd };
    long n = aurora_sendmsg(sv[0], "x", 1, fds, 1, 0);
    EXPECT(n == -1 && errno == EINVAL, "sendmsg with a ring fd n=%ld errno=%d", n, errno);
    close(sv[0]);
    close(sv[1]);
    /* dup works within the process (same ring). */
    int d = dup(r.fd);
    aring_prep_nop(sqe(&r, 2));
    __atomic_store_n(&r.hdr->sq_tail, r.sqe_tail, __ATOMIC_RELEASE);
    long e = aring_sys_enter(d, 1, 1, 0, -1);
    EXPECT(e == 1 && aring_cq_ready(&r) == 2, "enter through a dup e=%ld ready=%u", e, aring_cq_ready(&r));
    close(d);
    aring_queue_exit(&r);
    return finish("fork=not_inherited spawn=not_inherited exec=closed sendmsg=EINVAL");
}

/* ---- signals ---------------------------------------------------------------------- */

static volatile int g_alarm;
static void on_alarm(int sig)
{
    (void)sig;
    g_alarm++;
}

static int g_sig_sv;
static void *late_sender(void *arg)
{
    (void)arg;
    usleep(1600000);
    aurora_send(g_sig_sv, "zz", 2);
    return NULL;
}

static int t_signal(void)
{
    begin("signal");
    struct aring r;
    aring_queue_init(8, &r, 0);
    int sv[2];
    aurora_socketpair(sv, 0);
    char buf[8];
    aring_prep_recv(sqe(&r, 1), sv[1], buf, sizeof buf);
    aring_submit(&r);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_alarm;
    sigaction(SIGALRM, &sa, NULL); /* no SA_RESTART */
    g_alarm = 0;
    alarm(1);
    uint64_t t0 = now_ms();
    long e = aring_sys_enter(r.fd, 0, 1, 0, -1);
    uint64_t el = now_ms() - t0;
    struct aurora_aio_stats st;
    aring_stats(&r, &st);
    EXPECT(e == -AURORA_EINTR && g_alarm == 1, "interrupted wait e=%ld alarm=%d", e, g_alarm);
    EXPECT(el >= 900 && el < 5000, "woke after %llu ms", (unsigned long long)el);
    EXPECT(st.parked_now == 1, "the RECV is still parked (%u)", st.parked_now);
    /* With SA_RESTART the wait resumes after the handler and ends when the
     * data arrives (sent by a thread 1.6 s in). */
    sa.sa_flags = SA_RESTART;
    sigaction(SIGALRM, &sa, NULL);
    g_sig_sv = sv[0];
    pthread_t t;
    pthread_create(&t, NULL, late_sender, NULL);
    alarm(1);
    t0 = now_ms();
    e = aring_sys_enter(r.fd, 0, 1, 0, -1);
    el = now_ms() - t0;
    pthread_join(t, NULL);
    struct aurora_aio_cqe *c = NULL;
    int pk = aring_peek_cqe(&r, &c);
    EXPECT(e == 0 && g_alarm == 2, "restarted wait e=%ld alarm=%d", e, g_alarm);
    EXPECT(pk == 0 && c->user_data == 1 && c->res == 2, "recv completed after the restart (%d)", pk ? -1 : c->res);
    EXPECT(el >= 1400, "restarted wait ended at %llu ms", (unsigned long long)el);
    if (pk == 0)
        aring_cqe_seen(&r, c);
    close(sv[0]);
    close(sv[1]);
    aring_queue_exit(&r);
    return finish("eintr=yes sa_restart=resumed");
}

/* ---- garbage: random SQEs and index corruption from user space ------------------- */

static uint64_t xs(uint64_t *x)
{
    *x ^= *x << 13;
    *x ^= *x >> 7;
    *x ^= *x << 17;
    return *x;
}

static int t_garbage(int iters)
{
    begin("garbage");
    uint64_t seed = 0x2d0d2d0d2d0dull ^ now_ms();
    struct aring r;
    int rc = aring_queue_init(32, &r, 0);
    EXPECT(rc == 0, "setup %d", rc);
    static char scratch[8192];
    int sv[2], p[2];
    aurora_socketpair(sv, AURORA_O_NONBLOCK);
    pipe2(p, O_NONBLOCK);
    int f = open("/home/aio_garbage.dat", O_RDWR | O_CREAT | O_TRUNC, 0644);
    int fds[] = { sv[0], sv[1], p[0], p[1], f, r.fd, 999, -1 };
    uint64_t enters = 0, einval = 0, cqes = 0;
    for (int it = 0; it < iters; it++) {
        unsigned k = (unsigned)(xs(&seed) % 8);
        for (unsigned i = 0; i < k; i++) {
            struct aurora_aio_sqe *s = aring_get_sqe(&r);
            if (!s)
                break;
            uint64_t *w = (uint64_t *)s;
            for (int j = 0; j < 8; j++)
                w[j] = xs(&seed);
            if (xs(&seed) & 1) { /* half: plausible, to get past validation */
                s->opcode = (uint8_t)(xs(&seed) % (AURORA_AIO_OP_COUNT + 1));
                s->flags = (uint8_t)(xs(&seed) & 1);
                s->reserved0 = 0;
                s->reserved[0] = s->reserved[1] = s->reserved[2] = 0;
                s->fd = fds[xs(&seed) % 8];
                s->addr = (xs(&seed) & 1) ? (uint64_t)(uintptr_t)(scratch + xs(&seed) % 4096) : s->addr;
                s->len = (uint32_t)(xs(&seed) % 4096);
                s->off = (xs(&seed) & 1) ? AURORA_AIO_OFF_CURRENT : xs(&seed) % 70000;
                if (s->opcode == AURORA_AIO_OP_TIMEOUT) {
                    static struct aurora_timespec t = { 0, 1000000 };
                    s->addr = (uint64_t)(uintptr_t)&t;
                    s->fd = 0;
                }
                if (s->opcode == AURORA_AIO_OP_CONNECT)
                    s->off = 1; /* 1 ms timeout */
                s->op_flags &= (xs(&seed) & 1) ? 0xffff : 0;
            }
        }
        if ((xs(&seed) % 16) == 0)
            __atomic_store_n(&r.hdr->sq_tail, (uint32_t)xs(&seed), __ATOMIC_RELEASE);
        else
            __atomic_store_n(&r.hdr->sq_tail, r.sqe_tail, __ATOMIC_RELEASE);
        if ((xs(&seed) % 16) == 0)
            __atomic_store_n(&r.hdr->cq_head, (uint32_t)xs(&seed), __ATOMIC_RELEASE);
        if ((xs(&seed) % 32) == 0) { /* scribble on kernel-owned fields too */
            r.hdr->sq_head = (uint32_t)xs(&seed);
            r.hdr->cq_tail = (uint32_t)xs(&seed);
            r.hdr->sq_mask = (uint32_t)xs(&seed);
            r.hdr->cq_mask = (uint32_t)xs(&seed);
        }
        long e = aring_sys_enter(r.fd, (unsigned)(xs(&seed) % 40), (unsigned)(xs(&seed) % 3), 0,
                                 (int64_t)(xs(&seed) % 2000000));
        enters++;
        einval += e == -AURORA_EINVAL;
        /* Resynchronize with the kernel's own indexes (it never trusts ours). */
        struct aurora_aio_stats st;
        aring_stats(&r, &st);
        uint32_t ktail = __atomic_load_n(&r.hdr->cq_tail, __ATOMIC_ACQUIRE);
        uint32_t khead = __atomic_load_n(&r.hdr->sq_head, __ATOMIC_ACQUIRE);
        if (e == -AURORA_EINVAL || (xs(&seed) % 8) == 0) {
            /* After scribbling on sq_head/cq_tail we cannot know them: start a
             * fresh ring now and then. */
            if (r.hdr->sq_mask != r.sq_mask || (xs(&seed) % 4) == 0) {
                aring_queue_exit(&r);
                if (aring_queue_init(32, &r, 0)) {
                    EXPECT(0, "re-setup failed");
                    break;
                }
                fds[5] = r.fd;
                continue;
            }
        }
        r.sqe_tail = khead;
        __atomic_store_n(&r.hdr->sq_tail, khead, __ATOMIC_RELEASE);
        cqes += (uint32_t)(ktail - r.hdr->cq_head) <= r.cq_entries ? (uint32_t)(ktail - r.hdr->cq_head) : 0;
        __atomic_store_n(&r.hdr->cq_head, ktail, __ATOMIC_RELEASE);
        aring_submit(&r); /* flush a backlog */
    }
    /* Still alive, and a fresh ring works normally. */
    aring_queue_exit(&r);
    rc = aring_queue_init(8, &r, 0);
    int32_t res[256] = { 0 };
    aring_prep_nop(sqe(&r, 9));
    aring_submit_and_wait(&r, 1);
    EXPECT(rc == 0 && collect(&r, 1, res, 1000000000ll) == 1 && res[9] == 0, "fresh ring after garbage");
    aring_queue_exit(&r);
    close(f);
    unlink("/home/aio_garbage.dat");
    close(sv[0]);
    close(sv[1]);
    close(p[0]);
    close(p[1]);
    char extra[160];
    snprintf(extra, sizeof extra, "iters=%d enters=%llu einval=%llu cqes=%llu", iters, (unsigned long long)enters,
             (unsigned long long)einval, (unsigned long long)cqes);
    return finish(extra);
}

/* ---- benchmarks ------------------------------------------------------------------- */

static uint64_t g_csw_prev, g_csw_cur; /* system-wide context switches at the last two samples */

static uint64_t my_syscalls(void)
{
    static struct aurora_procs ps;
    if (aurora_proclist(&ps))
        return 0;
    g_csw_prev = g_csw_cur;
    g_csw_cur = ps.context_switches;
    int me = getpid();
    for (uint32_t i = 0; i < ps.n; i++)
        if (ps.p[i].pid == me)
            return ps.p[i].syscalls;
    return 0;
}

static void report(const char *kind, const char *mode, int batch, int ops, uint64_t ms, uint64_t sc)
{
    /* proclist itself costs one call, and so do the timestamps: subtract 3. */
    double scpo = ops ? (double)(sc > 3 ? sc - 3 : 0) / ops : 0;
    unsigned long long nspo = ops ? (unsigned long long)(ms * 1000000ull / (uint64_t)ops) : 0;
    double cspo = ops ? (double)(g_csw_cur - g_csw_prev) / ops : 0;
    aurora_test_event("AIO_BENCH kind=%s mode=%s batch=%d ops=%d ms=%llu ns_per_op=%llu syscalls_per_op=%d.%03d "
                      "switches_per_op=%d.%03d",
                      kind, mode, batch, ops, (unsigned long long)ms, nspo, (int)scpo,
                      (int)((scpo - (int)scpo) * 1000), (int)cspo, (int)((cspo - (int)cspo) * 1000));
}

#define BENCH_SZ 64

static void bench_file(int ops, int batch)
{
    static char buf[BENCH_SZ * 64];
    memset(buf, 'b', sizeof buf);
    int fd = open("/home/aio_bench.dat", O_RDWR | O_CREAT | O_TRUNC, 0644);
    /* plain: write() then read() of 64 bytes, rewinding every 512 ops (64 KiB files) */
    uint64_t s0 = my_syscalls(), t0 = now_ms();
    for (int i = 0; i < ops; i++) {
        if ((i & 511) == 0)
            lseek(fd, 0, SEEK_SET);
        if (i & 1)
            read(fd, buf, BENCH_SZ);
        else
            write(fd, buf, BENCH_SZ);
    }
    uint64_t t1 = now_ms(), s1 = my_syscalls();
    report("file", "plain", 1, ops, t1 - t0, s1 - s0 - ops / 512);
    /* ring: the same 64-byte writes and reads (at offsets), `batch` per enter */
    struct aring r;
    aring_queue_init((unsigned)batch, &r, 0);
    s0 = my_syscalls();
    t0 = now_ms();
    int done = 0;
    while (done < ops) {
        int n = ops - done < batch ? ops - done : batch;
        for (int k = 0; k < n; k++) {
            int i = done + k;
            uint64_t off = (uint64_t)(i % 512) * BENCH_SZ;
            struct aurora_aio_sqe *s = aring_get_sqe(&r);
            if (i & 1)
                aring_prep_read(s, fd, buf + (k % 64) * BENCH_SZ, BENCH_SZ, off);
            else
                aring_prep_write(s, fd, buf + (k % 64) * BENCH_SZ, BENCH_SZ, off);
        }
        aring_submit_and_wait(&r, (unsigned)n);
        struct aurora_aio_cqe *cs[1024];
        unsigned got = aring_peek_batch_cqe(&r, cs, (unsigned)n);
        aring_cq_advance(&r, got);
        done += n;
    }
    t1 = now_ms();
    s1 = my_syscalls();
    report("file", "ring", batch, ops, t1 - t0, s1 - s0);
    aring_queue_exit(&r);
    close(fd);
    unlink("/home/aio_bench.dat");
}

static void bench_socket(int ops, int batch)
{
    static char buf[BENCH_SZ * 64];
    memset(buf, 's', sizeof buf);
    int sv[2];
    aurora_socketpair(sv, 0);
    uint64_t s0 = my_syscalls(), t0 = now_ms();
    for (int i = 0; i < ops; i++) {
        if (i & 1)
            read(sv[1], buf, BENCH_SZ);
        else
            write(sv[0], buf, BENCH_SZ);
    }
    uint64_t t1 = now_ms(), s1 = my_syscalls();
    report("socket", "plain", 1, ops, t1 - t0, s1 - s0);
    struct aring r;
    aring_queue_init((unsigned)batch, &r, 0);
    s0 = my_syscalls();
    t0 = now_ms();
    int done = 0;
    while (done < ops) {
        int n = ops - done < batch ? ops - done : batch;
        n &= ~1;
        if (n == 0)
            n = 2;
        /* sends first, then the receives (which find the data queued) */
        for (int k = 0; k < n / 2; k++)
            aring_prep_send(aring_get_sqe(&r), sv[0], buf + (k % 64) * BENCH_SZ, BENCH_SZ);
        for (int k = 0; k < n / 2; k++)
            aring_prep_recv(aring_get_sqe(&r), sv[1], buf + (k % 64) * BENCH_SZ, BENCH_SZ);
        aring_submit_and_wait(&r, (unsigned)n);
        struct aurora_aio_cqe *cs[1024];
        unsigned got = aring_peek_batch_cqe(&r, cs, (unsigned)n);
        aring_cq_advance(&r, got);
        done += n;
    }
    t1 = now_ms();
    s1 = my_syscalls();
    report("socket", "ring", batch, ops, t1 - t0, s1 - s0);
    aring_queue_exit(&r);
    close(sv[0]);
    close(sv[1]);
}

static int t_bench(int ops)
{
    begin("bench");
    if (ops < 1000)
        ops = 1000;
    struct aurora_cpus cpus;
    aurora_cpuinfo(&cpus);
    bench_file(ops, 32);
    bench_file(ops, 1);
    bench_socket(ops, 32);
    bench_socket(ops, 2);
    char extra[64];
    snprintf(extra, sizeof extra, "ops=%d cpus=%u", ops, cpus.online);
    return finish(extra);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 2) {
        fprintf(stderr, "usage: aiotest basic|overflow|threads [N]|cancel|exitleak [R]|inherit|signal|garbage [N]|bench [OPS]\n");
        return 2;
    }
    const char *t = argv[1];
    int arg = argc > 2 ? atoi(argv[2]) : 0;
    if (!strcmp(t, "probefd"))
        return fcntl(arg, F_GETFD) == -1 && errno == EBADF ? 0 : 1;
    if (!strcmp(t, "basic"))
        return t_basic();
    if (!strcmp(t, "overflow"))
        return t_overflow();
    if (!strcmp(t, "threads"))
        return t_threads(arg ? arg : 4);
    if (!strcmp(t, "cancel"))
        return t_cancel();
    if (!strcmp(t, "exitleak"))
        return t_exitleak(arg ? arg : 30);
    if (!strcmp(t, "inherit"))
        return t_inherit();
    if (!strcmp(t, "signal"))
        return t_signal();
    if (!strcmp(t, "garbage"))
        return t_garbage(arg ? arg : 3000);
    if (!strcmp(t, "bench"))
        return t_bench(arg ? arg : 20000);
    fprintf(stderr, "aiotest: unknown test %s\n", t);
    return 2;
}
