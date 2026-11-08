/* 0.9 acceptance program (test builds). Subcommands:
 *   status             @@HARDEN ...  (hardening status)
 *   selftest <id>      @@HT id=<id> caught=<0/1> ...
 *   selftests          one @@HT line per self-test, then @@HT_DONE
 *   aslr               @@ASLR stack/heap/mmap/code addresses of this run
 *   getrandom          @@GETRANDOM: blocks before seeding, fills after
 *   wx                 @@WX: PROT_WRITE|EXEC and MAP_JIT are refused
 *   rlimit             @@RLIMIT: a tiny RLIMIT_NOFILE is enforced
 *   kcov               @@KCOV: coverage of a couple of syscalls
 *   oom                @@OOM: a hog child is killed, the parent survives
 * Markers go out through the test-event channel (SYS_TEST_EVENT) so they
 * reach the serial log unwrapped. The kernel keeps kernel addresses out of
 * the results. */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <pthread.h>
#include <aurora.h>
#include <aurora_abi.h>
#include <aurora09.h>

static int stack_marker;

static void p_status(void)
{
    struct aurora_harden_status s;
    if (aurora_harden(AURORA_HARDEN_STATUS, 0, &s) < 0) {
        aurora_test_event("HARDEN error=%s", strerror(errno));
        return;
    }
    aurora_test_event("HARDEN nx=%u wp=%u smep=%u smap=%u umip=%u canary=%u ist=%u heapdbg=%u ubsan=%u kcov=%u "
                      "aslr=%u pie=%u seeded=%u sources=0x%x meltdown=%s",
                      s.nx, s.wp, s.smep, s.smap, s.umip, s.stack_protector, s.ist_guards, s.heap_debug, s.ubsan,
                      s.kcov, s.aslr, s.pie_programs, s.random_seeded, s.random_sources, s.meltdown);
}

static void one_selftest(int id)
{
    struct aurora_harden_result r;
    memset(&r, 0, sizeof r);
    static uint8_t page[4096] __attribute__((aligned(4096))) = { 0xC3 };
    if (id == AURORA_HT_SMAP_READ || id == AURORA_HT_SMAP_WRITE || id == AURORA_HT_SMEP)
        r.arg2 = (uint64_t)(uintptr_t)page;
    long rc = aurora_harden(AURORA_HARDEN_SELFTEST, id, &r);
    if (rc < 0) {
        aurora_test_event("HT id=%d caught=0 error=%s", id, strerror(errno));
        return;
    }
    aurora_test_event("HT id=%d caught=%d kind=%d detail=%s", id, r.caught, r.kind, r.detail);
}

static void p_aslr(void)
{
    void *heap = malloc(64);
    void *map = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    aurora_test_event("ASLR stack=%p heap=%p mmap=%p code=%p", (void *)&stack_marker, heap, map,
                      (void *)(uintptr_t)&p_aslr);
    free(heap);
}

static void p_getrandom(void)
{
    uint8_t buf[32];
    long nb = aurora_getrandom(buf, sizeof buf, AURORA_GRND_NONBLOCK);
    long b = aurora_getrandom(buf, sizeof buf, 0);
    int nonzero = 0;
    for (size_t i = 0; i < sizeof buf; i++)
        nonzero |= buf[i] != 0;
    aurora_test_event("GETRANDOM nonblock=%ld blocking=%ld nonzero=%d", nb, b, nonzero);
}

/* getrandom before and after seeding: the kernel forgets its seed and stops
 * crediting CPU/virtio sources (test builds, root), so only interrupt timing
 * can reseed it. Before: a non-blocking call fails with EAGAIN and a blocking
 * call waits. After: 1000 non-blocking calls all succeed. */
static void p_getrandom_unseed(void)
{
    uint8_t buf[32];
    if (aurora_harden(AURORA_HARDEN_RANDOM_UNSEED, 0, NULL) < 0) {
        aurora_test_event("GETRANDOM_UNSEED error=%s", strerror(errno));
        return;
    }
    long nb = aurora_getrandom(buf, sizeof buf, AURORA_GRND_NONBLOCK);
    uint64_t t0 = aurora_uptime_ms();
    long b = aurora_getrandom(buf, sizeof buf, 0);
    uint64_t waited = aurora_uptime_ms() - t0;
    int fails = 0;
    uint64_t t1 = aurora_uptime_ms();
    for (int i = 0; i < 1000; i++)
        if (aurora_getrandom(buf, sizeof buf, AURORA_GRND_NONBLOCK) != (long)sizeof buf)
            fails++;
    uint64_t after = aurora_uptime_ms() - t1;
    aurora_test_event("GETRANDOM_UNSEED before_nonblock=%ld(%s) blocking=%ld waited_ms=%llu after_fails=%d "
                      "after_1000_ms=%llu",
                      nb, nb == -EAGAIN ? "EAGAIN" : "ok", b, (unsigned long long)waited, fails,
                      (unsigned long long)after);
}

/* Regression for F-0.9-1 (syscall fuzzer): a thread blocked in read() on a
 * local socket while another thread closes that descriptor. Before the fix
 * the kernel freed the socket end under the sleeping reader (use-after-free,
 * a GP fault with the heap poison). Now the read holds a reference: it stays
 * blocked until the peer closes, then returns 0 (EOF). Repeated 20 times. */
static int uaf_fds[2];
static volatile long uaf_read_result;

static void *uaf_reader(void *arg)
{
    (void)arg;
    char c;
    uaf_read_result = read(uaf_fds[0], &c, 1);
    return NULL;
}

static void p_close_while_blocked(void)
{
    int ok = 0;
    for (int round = 0; round < 20; round++) {
        if (aurora_socketpair(uaf_fds, 0) != 0)
            break;
        uaf_read_result = -100;
        pthread_t t;
        pthread_create(&t, NULL, uaf_reader, NULL);
        usleep(50000);          /* let the reader block */
        close(uaf_fds[0]);      /* close the descriptor it is blocked on */
        usleep(20000);
        close(uaf_fds[1]);      /* peer closes: the reader must see EOF */
        pthread_join(t, NULL);
        if (uaf_read_result == 0)
            ok++;
    }
    aurora_test_event("CLOSE_WHILE_BLOCKED rounds=20 eof=%d", ok);
}

static void p_wx(void)
{
    void *a = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    int wx_errno = a == MAP_FAILED ? errno : 0;
    void *j = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | AURORA_MAP_JIT, -1, 0);
    int jit_errno = j == MAP_FAILED ? errno : 0;
    void *ok = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    int mp = ok != MAP_FAILED ? mprotect(ok, 4096, PROT_READ | PROT_WRITE | PROT_EXEC) : -1;
    int mp_errno = mp < 0 ? errno : 0;
    aurora_test_event("WX wx=%d(%s) jit=%d(%s) mprotect_wx=%d(%s)", a == MAP_FAILED, strerror(wx_errno),
                      j == MAP_FAILED, strerror(jit_errno), mp < 0, strerror(mp_errno));
}

static void p_rlimit(void)
{
    struct aurora_rlimit l;
    aurora_getrlimit(AURORA_RLIMIT_NOFILE, &l);
    uint64_t was = l.cur;
    l.cur = 8;
    long sr = aurora_setrlimit(AURORA_RLIMIT_NOFILE, &l);
    int n = 0, fd;
    while ((fd = dup(1)) >= 0 && n < 100)
        n++;
    aurora_test_event("RLIMIT was=%llu set=%ld open_dups=%d errno=%s", (unsigned long long)was, sr, n,
                      strerror(errno));
}

static void p_kcov(void)
{
    long av = aurora_kcov(AURORA_KCOV_AVAILABLE, 0, NULL);
    if (av <= 0) {
        aurora_test_event("KCOV available=0");
        return;
    }
    static uint64_t pcs[4096];
    aurora_kcov(AURORA_KCOV_ENABLE, 4096, NULL);
    (void)getpid();
    (void)getuid();
    long n = aurora_kcov(AURORA_KCOV_READ, 4096, pcs);
    aurora_kcov(AURORA_KCOV_DISABLE, 0, NULL);
    int unique = 0;
    for (long i = 0; i < n; i++) {
        int seen = 0;
        for (long j = 0; j < i; j++)
            if (pcs[j] == pcs[i])
                seen = 1;
        unique += !seen;
    }
    aurora_test_event("KCOV available=1 pcs=%ld unique=%d", n, unique);
}

/* Forks a child that maps and touches anonymous memory until the kernel's
 * out-of-memory killer stops it; the parent must survive and reap it. */
static void p_oom(void)
{
    pid_t c = fork();
    if (c == 0) {
        size_t chunk = 16 * 1024 * 1024;
        for (;;) {
            volatile uint8_t *p = mmap(NULL, chunk, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (p == MAP_FAILED)
                _exit(42);
            for (size_t i = 0; i < chunk; i += 4096)
                p[i] = 1;
        }
    }
    int st = 0;
    waitpid(c, &st, 0);
    if (WIFSIGNALED(st))
        aurora_test_event("OOM child=%d killed=signal sig=%d", c, WTERMSIG(st));
    else
        aurora_test_event("OOM child=%d killed=exit code=%d", c, WEXITSTATUS(st));
}

int main(int argc, char **argv)
{
    const char *cmd = argc > 1 ? argv[1] : "status";
    if (!strcmp(cmd, "status"))
        p_status();
    else if (!strcmp(cmd, "selftest") && argc > 2)
        one_selftest(atoi(argv[2]));
    else if (!strcmp(cmd, "selftests")) {
        for (int id = 1; id < AURORA_HT_COUNT; id++)
            one_selftest(id);
        aurora_test_event("HT_DONE");
    } else if (!strcmp(cmd, "aslr"))
        p_aslr();
    else if (!strcmp(cmd, "getrandom"))
        p_getrandom();
    else if (!strcmp(cmd, "closeblock"))
        p_close_while_blocked();
    else if (!strcmp(cmd, "unseed"))
        p_getrandom_unseed();
    else if (!strcmp(cmd, "wx"))
        p_wx();
    else if (!strcmp(cmd, "rlimit"))
        p_rlimit();
    else if (!strcmp(cmd, "kcov"))
        p_kcov();
    else if (!strcmp(cmd, "oom"))
        p_oom();
    else {
        printf("hardentest: unknown command %s\n", cmd);
        return 2;
    }
    return 0;
}
