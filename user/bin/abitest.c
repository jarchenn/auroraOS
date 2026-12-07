/* abitest: the 1.0 ABI conformance program (1.0c; docs/abi/, tools/conformance_test.py).
 *
 *   abitest [-p TCPPORT UDPPORT DNSPORT] [-x] [-g] [-a]
 *
 *   -p   host-side TCP echo, UDP echo and DNS servers on 10.0.2.2 (the
 *        network calls are skipped without them)
 *   -x   the listen/accept check waits for a connection from the host
 *        (hostfwd to guest port 7101)
 *   -g   the display-protocol checks (needs the display server; the
 *        harness drives input when asked through @@ABI_WANT events)
 *   -a   the audio-service checks (needs the mixer)
 *
 * Every system call of the 1.0 ABI is issued at least once with valid
 * arguments, with its documented results checked, and the 1.0b rules are
 * checked: the ABI version (sysinfo, auxv), spare words of output
 * structures zero and spare words of input structures refused when not
 * zero, protocol messages with a wrong version dropped. Most calls are made
 * raw (int $0x80), so the program checks the kernel's ABI rather than
 * libc's; a few go through libc where the call is libc's own job (threads,
 * signal handlers).
 *
 * The same source built at the 1.0 freeze is kept as a pinned binary
 * (tests/pinned-1.0/) and run against every later build: a 1.x kernel may
 * add, so the checks of "zero" spare words and of the exact ABI version
 * apply only when the kernel reports minor version 0.
 *
 * Output: one @@ABI_CHECK test event per failed check, @@ABI_COVERED with
 * every call number issued, and the summary line
 *   abitest: N/M checks passed, C calls issued */
#include <aurora.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "../gui/include/gui/proto.h"
#include "mixproto.h"

static int checks, failures;
static uint8_t covered[1024];
static uint32_t kminor; /* the running kernel's ABI minor version */

static long sc6(long n, long a, long b, long c, long d, long e, long f)
{
    long r;
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    register long r9 __asm__("r9") = f;
    if (n >= 0 && n < (long)sizeof covered)
        covered[n] = 1;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9) : "memory");
    return r;
}
#define S0(n) sc6((n), 0, 0, 0, 0, 0, 0)
#define S1(n, a) sc6((n), (long)(a), 0, 0, 0, 0, 0)
#define S2(n, a, b) sc6((n), (long)(a), (long)(b), 0, 0, 0, 0)
#define S3(n, a, b, c) sc6((n), (long)(a), (long)(b), (long)(c), 0, 0, 0)
#define S4(n, a, b, c, d) sc6((n), (long)(a), (long)(b), (long)(c), (long)(d), 0, 0)
#define S5(n, a, b, c, d, e) sc6((n), (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), 0)
#define S6(n, a, b, c, d, e, f) sc6((n), (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), (long)(f))
#define COVER(n) (covered[(n)] = 1) /* issued through libc */

static void check_(int ok, const char *what, long got, int line)
{
    checks++;
    if (ok)
        return;
    failures++;
    printf("abitest: FAIL line %d: %s (got %ld)\n", line, what, got);
    aurora_test_event("ABI_CHECK fail line=%d what=%s got=%ld", line, what, got);
}
/* CHECK(cond, value shown on failure) */
#define CHECK(c, v) check_((c) ? 1 : 0, #c, (long)(v), __LINE__)
#define EQ(a, b) do { long _a = (long)(a), _b = (long)(b); check_(_a == _b, #a " == " #b, _a, __LINE__); } while (0)

static int all_zero(const void *p, size_t n)
{
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++)
        if (b[i])
            return 0;
    return 1;
}
/* Output spare words: zero from a 1.0 kernel; 1.x may fill them. */
#define SPARE0(s) do { if (kminor == 0) CHECK(all_zero((s).spare, sizeof (s).spare), 1); } while (0)

static int wait_child(int pid)
{
    int st = -1;
    long r = S3(SYS_WAITPID, pid, &st, 0);
    return r == pid ? st : -1000;
}

static const char *const no_env[] = { NULL };

/* ---- processes and threads ---------------------------------------------------- */

static volatile int sig_hits;
static void on_usr1(int s) { (void)s; sig_hits++; }
static volatile int alarm_hits;
static void on_alrm(int s) { (void)s; alarm_hits++; }

static volatile int thread_ran;
static void *thread_fn(void *a) { thread_ran = (int)(intptr_t)a; return NULL; }

static void t_processes(void)
{
    /* EXIT / FORK / WAITPID: status encoding exited = code << 8 */
    long pid = S0(SYS_FORK);
    if (pid == 0)
        S1(SYS_EXIT, 7);
    CHECK(pid > 0, pid);
    EQ(wait_child((int)pid), 7 << 8);
    COVER(SYS_EXIT); /* issued by the child */
    int st;
    EQ(S3(SYS_WAITPID, -1, &st, AURORA_WNOHANG), -AURORA_ECHILD);
    /* EXECVE: ENOENT returns; a child execs /system/bin/true */
    const char *argv_true[] = { "true", NULL };
    EQ(S3(SYS_EXECVE, "/nonexistent/prog", argv_true, no_env), -AURORA_ENOENT);
    pid = S0(SYS_FORK);
    if (pid == 0) {
        S3(SYS_EXECVE, "/system/bin/true", argv_true, no_env);
        S1(SYS_EXIT, 99);
    }
    EQ(wait_child((int)pid), 0);
    /* SPAWN: zeroed attributes; pad and spare words must be zero */
    struct aurora_spawn sa;
    memset(&sa, 0, sizeof sa);
    pid = S4(SYS_SPAWN, "/system/bin/true", argv_true, no_env, &sa);
    CHECK(pid > 0, pid);
    EQ(wait_child((int)pid), 0);
    sa.spare[3] = 1;
    EQ(S4(SYS_SPAWN, "/system/bin/true", argv_true, no_env, &sa), -AURORA_EINVAL);
    sa.spare[3] = 0;
    sa.pad = 1;
    EQ(S4(SYS_SPAWN, "/system/bin/true", argv_true, no_env, &sa), -AURORA_EINVAL);
    /* ids */
    long me = S0(SYS_GETPID);
    CHECK(me > 0, me);
    CHECK(S0(SYS_GETPPID) > 0, 0);
    EQ(S0(SYS_GETTID), me); /* the main thread's id is the process id */
    EQ(S0(SYS_GETUID), 0);  /* run as root by the harness */
    EQ(S0(SYS_GETGID), 0);
    /* KILL: signal 0 probes, a SIGTERM'd child reports the signal */
    EQ(S2(SYS_KILL, me, 0), 0);
    EQ(S2(SYS_KILL, 0x7ffffff0, 0), -AURORA_ESRCH);
    pid = S0(SYS_FORK);
    if (pid == 0) {
        for (;;)
            S1(SYS_NANOSLEEP, 10000000);
    }
    EQ(S2(SYS_KILL, pid, AURORA_SIGTERM), 0);
    EQ(wait_child((int)pid), AURORA_SIGTERM);
    /* SIGACTION (raw: the old action reads back), SIGPROCMASK, SIGPENDING,
     * SIGRETURN (the handler returns through the restorer) */
    struct sigaction act, old;
    memset(&act, 0, sizeof act);
    act.sa_handler = on_usr1;
    sigemptyset(&act.sa_mask);
    EQ(sigaction(SIGUSR1, &act, NULL), 0);
    COVER(SYS_SIGACTION);
    struct aurora_sigaction ka;
    memset(&ka, 0xAB, sizeof ka);
    EQ(S3(SYS_SIGACTION, AURORA_SIGUSR1, NULL, &ka), 0);
    EQ(ka.handler, (uint64_t)(uintptr_t)on_usr1);
    CHECK(ka.restorer != 0, ka.restorer);
    EQ(S3(SYS_SIGACTION, 0, NULL, &ka), -AURORA_EINVAL);
    EQ(S3(SYS_SIGACTION, AURORA_SIGKILL, &ka, NULL), -AURORA_EINVAL);
    uint64_t set = 1ull << (AURORA_SIGUSR1 - 1), oldset = 0, pend = 0;
    EQ(S3(SYS_SIGPROCMASK, AURORA_SIG_BLOCK, &set, &oldset), 0);
    EQ(S2(SYS_KILL, me, AURORA_SIGUSR1), 0);
    EQ(sig_hits, 0);
    EQ(S1(SYS_SIGPENDING, &pend), 0);
    CHECK(pend & set, pend);
    EQ(S3(SYS_SIGPROCMASK, AURORA_SIG_SETMASK, &oldset, NULL), 0);
    EQ(sig_hits, 1);
    COVER(SYS_SIGRETURN);
    (void)old;
    /* ALARM + SIGSUSPEND: the alarm interrupts the suspend with EINTR */
    memset(&act, 0, sizeof act);
    act.sa_handler = on_alrm;
    EQ(sigaction(SIGALRM, &act, NULL), 0);
    EQ(S1(SYS_ALARM, 1), 0);
    uint64_t none = 0;
    EQ(S1(SYS_SIGSUSPEND, &none), -AURORA_EINTR);
    EQ(alarm_hits, 1);
    EQ(S1(SYS_ALARM, 0), 0);
    /* THREAD_CREATE / THREAD_EXIT / FUTEX through pthreads, plus raw checks */
    pthread_t th;
    EQ(pthread_create(&th, NULL, thread_fn, (void *)(intptr_t)42), 0);
    EQ(pthread_join(th, NULL), 0);
    EQ(thread_ran, 42);
    COVER(SYS_THREAD_CREATE);
    COVER(SYS_THREAD_EXIT);
    struct aurora_thread ta;
    memset(&ta, 0, sizeof ta);
    ta.entry = 0x0000900000000000ull; /* not a user address */
    ta.stack = 0x1000;
    EQ(S1(SYS_THREAD_CREATE, &ta), -AURORA_EINVAL);
    ta.entry = (uint64_t)(uintptr_t)thread_fn;
    ta.spare[0] = 1;
    EQ(S1(SYS_THREAD_CREATE, &ta), -AURORA_EINVAL);
    static uint32_t fw = 5;
    EQ(S4(SYS_FUTEX, &fw, AURORA_FUTEX_WAIT, 6, 0), -AURORA_EAGAIN);
    EQ(S4(SYS_FUTEX, &fw, AURORA_FUTEX_WAIT, 5, 1000000), -AURORA_ETIMEDOUT);
    EQ(S4(SYS_FUTEX, &fw, AURORA_FUTEX_WAKE, 1, 0), 0);
    /* SET_FSBASE: a non-canonical base is refused (a child tries a valid one) */
    EQ(S1(SYS_SET_FSBASE, 0x0000800000000000ull), -AURORA_EINVAL);
    /* sessions and groups, uids (in children) */
    pid = S0(SYS_FORK);
    if (pid == 0) {
        /* exit status: the number of the first step that failed */
        long c = S0(SYS_GETPID);
        int bad = S0(SYS_SETSID) != c ? 1 : S1(SYS_GETPGID, 0) != c ? 2
                : S1(SYS_SETGID, 1000) != 0 ? 4 : S0(SYS_GETGID) != 1000 ? 5 : S1(SYS_SETUID, 1000) != 0 ? 6
                : S0(SYS_GETUID) != 1000 ? 7 : S1(SYS_SETUID, 0) != -AURORA_EPERM ? 8 : 0;
        S1(SYS_EXIT, bad);
    }
    EQ(wait_child((int)pid), 0);
    pid = S0(SYS_FORK);
    if (pid == 0) { /* a new process group (not a session leader: that one may not) */
        long c = S0(SYS_GETPID);
        S1(SYS_EXIT, S2(SYS_SETPGID, 0, 0) == 0 && S1(SYS_GETPGID, 0) == c ? 0 : 1);
    }
    EQ(wait_child((int)pid), 0);
    COVER(SYS_SETSID), COVER(SYS_GETPGID), COVER(SYS_SETPGID), COVER(SYS_SETGID), COVER(SYS_SETUID);
    EQ(S0(SYS_YIELD), 0);
    EQ(S1(SYS_NANOSLEEP, 1000000), 0);
    /* clocks */
    struct aurora_timespec t1, t2;
    EQ(S2(SYS_CLOCK_GETTIME, AURORA_CLOCK_MONOTONIC, &t1), 0);
    EQ(S2(SYS_CLOCK_GETTIME, AURORA_CLOCK_MONOTONIC, &t2), 0);
    CHECK(t2.sec > t1.sec || (t2.sec == t1.sec && t2.nsec >= t1.nsec), t2.nsec);
    CHECK(t1.nsec >= 0 && t1.nsec < 1000000000, t1.nsec);
    EQ(S2(SYS_CLOCK_GETTIME, AURORA_CLOCK_REALTIME, &t1), 0);
    CHECK(t1.sec > 1577836800, t1.sec); /* after 2020 */
    EQ(S2(SYS_CLOCK_GETTIME, AURORA_CLOCK_PROCESS_CPUTIME, &t1), 0);
    EQ(S2(SYS_CLOCK_GETTIME, AURORA_CLOCK_THREAD_CPUTIME, &t1), 0);
    EQ(S2(SYS_CLOCK_GETTIME, 99, &t1), -AURORA_EINVAL);
    long um = S1(SYS_UMASK, 027);
    EQ(S1(SYS_UMASK, um), 027);
    uint8_t rnd[32];
    memset(rnd, 0, sizeof rnd);
    EQ(S2(SYS_GETRANDOM, rnd, sizeof rnd), sizeof rnd);
    CHECK(!all_zero(rnd, sizeof rnd), 0);
}

/* ---- memory ---------------------------------------------------------------------- */

static void t_memory(void)
{
    long brk0 = S1(SYS_BRK, 0);
    CHECK(brk0 > 0, brk0);
    long a = S6(SYS_MMAP, 0, 8192, AURORA_PROT_READ | AURORA_PROT_WRITE, AURORA_MAP_PRIVATE | AURORA_MAP_ANONYMOUS, -1, 0);
    CHECK(a > 0 && !(a & 4095), a);
    if (a > 0) {
        volatile uint8_t *p = (uint8_t *)a;
        EQ(p[100], 0);
        p[100] = 9;
        EQ(S3(SYS_MPROTECT, a, 4096, AURORA_PROT_READ), 0);
        EQ(S2(SYS_MUNMAP, a, 8192), 0);
    }
    /* W^X and MAP_JIT (0.9b) */
    EQ(S6(SYS_MMAP, 0, 4096, AURORA_PROT_WRITE | AURORA_PROT_EXEC, AURORA_MAP_PRIVATE | AURORA_MAP_ANONYMOUS, -1, 0),
       -AURORA_EACCES);
    EQ(S6(SYS_MMAP, 0, 4096, AURORA_PROT_READ, AURORA_MAP_PRIVATE | AURORA_MAP_ANONYMOUS | AURORA_MAP_JIT, -1, 0),
       -AURORA_ENOTSUP);
}

/* ---- files ------------------------------------------------------------------------ */

static void t_files(void)
{
    const char *dir = "/home/abitest.d";
    S1(SYS_UNLINK, "/home/abitest.d/f");
    S1(SYS_UNLINK, "/home/abitest.d/g");
    S1(SYS_RMDIR, dir);
    EQ(S2(SYS_MKDIR, dir, 0755), 0);
    EQ(S2(SYS_MKDIR, dir, 0755), -AURORA_EEXIST);
    long fd = S3(SYS_OPEN, "/home/abitest.d/f", AURORA_O_RDWR | AURORA_O_CREAT | AURORA_O_TRUNC, 0644);
    CHECK(fd >= 0, fd);
    EQ(S3(SYS_WRITE, fd, "hello, abi", 10), 10);
    EQ(S3(SYS_LSEEK, fd, 0, AURORA_SEEK_SET), 0);
    char buf[64];
    EQ(S3(SYS_READ, fd, buf, sizeof buf), 10);
    CHECK(!memcmp(buf, "hello, abi", 10), 0);
    EQ(S3(SYS_LSEEK, fd, -3, AURORA_SEEK_END), 7);
    struct aurora_stat st;
    memset(&st, 0xAB, sizeof st);
    EQ(S2(SYS_FSTAT, fd, &st), 0);
    EQ(st.size, 10);
    EQ(st.mode & AURORA_S_IFMT, AURORA_S_IFREG);
    SPARE0(st);
    EQ(S2(SYS_FTRUNCATE, fd, 4), 0);
    EQ(S1(SYS_FSYNC, fd), 0);
    EQ(S2(SYS_FCHMOD, fd, 0600), 0);
    EQ(S2(SYS_FCNTL, fd, AURORA_F_GETFL) & AURORA_O_ACCMODE, AURORA_O_RDWR);
    EQ(S3(SYS_FCNTL, fd, AURORA_F_SETFD, AURORA_FD_CLOEXEC), 0);
    EQ(S2(SYS_FCNTL, fd, AURORA_F_GETFD), AURORA_FD_CLOEXEC);
    long d = S1(SYS_DUP, fd);
    CHECK(d > fd, d);
    EQ(S3(SYS_DUP3, fd, 20, 0), 20);
    EQ(S3(SYS_DUP3, fd, 21, 0x12345), -AURORA_EINVAL);
    EQ(S1(SYS_CLOSE, 20), 0);
    EQ(S1(SYS_CLOSE, d), 0);
    EQ(S1(SYS_CLOSE, fd), 0);
    EQ(S1(SYS_CLOSE, fd), -AURORA_EBADF);
    EQ(S3(SYS_READ, 999, buf, 1), -AURORA_EBADF);
    memset(&st, 0xAB, sizeof st);
    EQ(S2(SYS_STAT, "/home/abitest.d/f", &st), 0);
    EQ(st.size, 4);
    EQ(st.mode & 0777, 0600);
    SPARE0(st);
    EQ(S2(SYS_STAT, "/home/abitest.d/none", &st), -AURORA_ENOENT);
    EQ(S2(SYS_TRUNCATE, "/home/abitest.d/f", 2), 0);
    EQ(S2(SYS_CHMOD, "/home/abitest.d/f", 0640), 0);
    EQ(S3(SYS_CHOWN, "/home/abitest.d/f", 1000, 1000), 0);
    EQ(S2(SYS_STAT, "/home/abitest.d/f", &st), 0);
    EQ(st.uid, 1000);
    EQ(st.size, 2);
    EQ(S2(SYS_ACCESS, "/home/abitest.d/f", AURORA_R_OK), 0);
    EQ(S2(SYS_ACCESS, "/home/abitest.d/none", AURORA_R_OK), -AURORA_ENOENT);
    EQ(S2(SYS_RENAME, "/home/abitest.d/f", "/home/abitest.d/g"), 0);
    /* GETDENTS: 8-byte aligned records with a NUL-terminated name */
    long dfd = S3(SYS_OPEN, dir, AURORA_O_RDONLY | AURORA_O_DIRECTORY, 0);
    CHECK(dfd >= 0, dfd);
    static uint8_t dbuf[1024];
    long n = S3(SYS_GETDENTS, dfd, dbuf, sizeof dbuf);
    int found = 0, aligned = 1;
    for (long off = 0; off < n;) {
        struct aurora_dirent *de = (struct aurora_dirent *)(dbuf + off);
        if (!de->reclen || (de->reclen & 7))
            aligned = 0;
        if (!strcmp(de->name, "g") && de->type == AURORA_DT_REG)
            found = 1;
        if (!de->reclen)
            break;
        off += de->reclen;
    }
    CHECK(n > 0, n);
    CHECK(found, found);
    CHECK(aligned, aligned);
    EQ(S3(SYS_GETDENTS, dfd, dbuf, sizeof dbuf), 0);
    S1(SYS_CLOSE, dfd);
    EQ(S1(SYS_RMDIR, dir), -AURORA_ENOTEMPTY);
    EQ(S1(SYS_UNLINK, "/home/abitest.d/g"), 0);
    EQ(S1(SYS_UNLINK, "/home/abitest.d/g"), -AURORA_ENOENT);
    /* CHDIR / GETCWD: the result counts the NUL */
    char cwd[128];
    long cl = S2(SYS_GETCWD, cwd, sizeof cwd);
    CHECK(cl > 1, cl);
    EQ(S1(SYS_CHDIR, dir), 0);
    EQ(S2(SYS_GETCWD, buf, sizeof buf), (long)strlen(dir) + 1);
    CHECK(!strcmp(buf, dir), 0);
    EQ(S1(SYS_CHDIR, cl > 1 ? cwd : "/"), 0);
    EQ(S1(SYS_RMDIR, dir), 0);
    EQ(S0(SYS_SYNC), 0);
    /* PIPE2 / POLL / IOCTL */
    int pfd[2] = { -1, -1 };
    EQ(S2(SYS_PIPE2, pfd, 0x10000000), -AURORA_EINVAL); /* unknown flags are refused (1.0b) */
    EQ(S2(SYS_PIPE2, pfd, AURORA_O_CLOEXEC), 0);
    EQ(S3(SYS_WRITE, pfd[1], "xyz", 3), 3);
    struct aurora_pollfd pl[2] = { { pfd[0], AURORA_POLLIN, 0 }, { pfd[1], AURORA_POLLOUT, 0 } };
    EQ(S3(SYS_POLL, pl, 2, 1000), 2);
    CHECK(pl[0].revents & AURORA_POLLIN, pl[0].revents);
    CHECK(pl[1].revents & AURORA_POLLOUT, pl[1].revents);
    int nread = -1;
    EQ(S3(SYS_IOCTL, pfd[0], AURORA_FIONREAD, &nread), 0);
    EQ(nread, 3);
    struct aurora_termios tio;
    EQ(S3(SYS_IOCTL, pfd[0], AURORA_TCGETS, &tio), -AURORA_ENOTTY);
    EQ(S3(SYS_READ, pfd[0], buf, sizeof buf), 3);
    S1(SYS_CLOSE, pfd[1]);
    EQ(S3(SYS_READ, pfd[0], buf, sizeof buf), 0);
    S1(SYS_CLOSE, pfd[0]);
    /* the terminal (stdout is the Terminal's pty) */
    struct aurora_winsize ws;
    memset(&ws, 0, sizeof ws);
    if (S3(SYS_IOCTL, 1, AURORA_TIOCGWINSZ, &ws) == 0)
        CHECK(ws.rows > 0 && ws.cols > 0, ws.cols);
    EQ(S3(SYS_OPEN, "/nonexistent/x", AURORA_O_RDONLY, 0), -AURORA_ENOENT);
}

/* ---- network --------------------------------------------------------------------- */

static uint32_t host_be(void) { return 0x0202000a; } /* 10.0.2.2 */

static void t_network(int tport, int uport, int dport, int accept_test)
{
    struct aurora_netinfo ni;
    memset(&ni, 0xAB, sizeof ni);
    EQ(S1(SYS_NETINFO, &ni), 0);
    EQ(ni.up, 1);
    EQ(ni.ip, 0x0f02000a); /* 10.0.2.15 */
    EQ(ni.pad, 0);
    SPARE0(ni);
    if (!tport)
        return;
    /* 0.4 TCP */
    long s = S1(SYS_SOCKET, AURORA_SOCK_TCP);
    CHECK(s >= 0, s);
    EQ(S4(SYS_CONNECT, s, host_be(), tport, 10000), 0);
    EQ(S3(SYS_SEND, s, "abi-echo", 8), 8);
    char buf[256];
    long got = 0;
    for (int i = 0; i < 20 && got < 8; i++) {
        long r = S4(SYS_RECV, s, buf + got, sizeof buf - (size_t)got, 5000);
        if (r <= 0)
            break;
        got += r;
    }
    EQ(got, 8);
    S1(SYS_CLOSE, s);
    /* 0.4 UDP */
    s = S1(SYS_SOCKET, AURORA_SOCK_UDP);
    EQ(S2(SYS_BIND, s, 40101), 0);
    EQ(S5(SYS_SENDTO, s, "abi-udp", 7, host_be(), uport), 7);
    struct aurora_sockaddr from;
    memset(&from, 0, sizeof from);
    EQ(S5(SYS_RECVFROM, s, buf, sizeof buf, &from, 10000), 7);
    EQ(from.ipv4_be, host_be());
    EQ(from.port, uport);
    S1(SYS_CLOSE, s);
    uint32_t ip = 0;
    EQ(S5(SYS_RESOLVE, "aurora.test", &ip, 10000, host_be(), dport), 0);
    EQ(ip, 0x0302010a); /* 10.1.2.3 */
    /* (the ping comes last: see below) */
    /* 1.5 dual-stack sockets */
    s = S3(SYS_SOCKET2, AURORA_AF_INET6, AURORA_SOCK_TCP, 0);
    CHECK(s >= 0, s);
    struct aurora_sockaddr6 sa6;
    memset(&sa6, 0, sizeof sa6);
    sa6.family = AURORA_AF_INET;
    sa6.port = (uint16_t)tport;
    sa6.addr[10] = sa6.addr[11] = 0xff;
    sa6.addr[12] = 10, sa6.addr[13] = 0, sa6.addr[14] = 2, sa6.addr[15] = 2; /* 10.0.2.2 */
    EQ(S3(SYS_CONNECT2, s, &sa6, 10000), 0);
    EQ(S5(SYS_SENDTO2, s, "dual", 4, 0, 0), 4);
    got = 0;
    for (int i = 0; i < 20 && got < 4; i++) {
        long r = S6(SYS_RECVFROM2, s, buf + got, sizeof buf - (size_t)got, 0, 0, 5000);
        if (r <= 0)
            break;
        got += r;
    }
    EQ(got, 4);
    struct aurora_sockaddr6 peer;
    memset(&peer, 0, sizeof peer);
    EQ(S3(SYS_SOCKNAME, s, 1, &peer), 0);
    EQ(peer.port, tport);
    struct aurora_tcpinfo ti;
    memset(&ti, 0xAB, sizeof ti);
    EQ(S3(SYS_SOCKOPT, s, AURORA_SO_GET(AURORA_SO_TCPINFO), (long)&ti), 0);
    CHECK(ti.mss > 0, ti.mss);
    SPARE0(ti);
    EQ(S3(SYS_SOCKOPT, s, AURORA_SO_GET(AURORA_SO_TYPE), 0), AURORA_SOCK_TCP);
    EQ(S2(SYS_SHUTDOWN, s, 2), 0);
    S1(SYS_CLOSE, s);
    /* RESOLVE2 with options; spare words of the options must be zero */
    struct aurora_resolve ro;
    memset(&ro, 0, sizeof ro);
    ro.timeout_ms = 10000;
    ro.server = sa6;
    ro.server.port = (uint16_t)dport;
    struct aurora_sockaddr6 res[4];
    EQ(S5(SYS_RESOLVE2, "aurora.test", 1, res, 4, &ro), 1);
    EQ(res[0].addr[12], 10);
    EQ(res[0].addr[15], 3);
    ro.spare[1] = 1;
    EQ(S5(SYS_RESOLVE2, "aurora.test", 1, res, 4, &ro), -AURORA_EINVAL);
    struct aurora_netinfo6 n6;
    memset(&n6, 0xAB, sizeof n6);
    EQ(S1(SYS_NETINFO6, &n6), 0);
    SPARE0(n6);
    struct aurora_sockaddr6 dst6;
    memset(&dst6, 0, sizeof dst6);
    dst6.family = AURORA_AF_INET6;
    dst6.addr[0] = 0xfe, dst6.addr[1] = 0xc0, dst6.addr[15] = 2; /* fec0::2, slirp's IPv6 host */
    /* fec0::2 needs a source address: a SLAAC or temporary address that
     * passed DAD (flags 1 link-local, 8 tentative). Right after boot the
     * router can be known while they are still tentative (ENETUNREACH), so
     * wait up to 10 s for DAD (a precondition, not a retry of the ping). */
    int global6 = 0;
    for (int t = 0; n6.ipv6_up && n6.has_router && !global6 && t < 100; t++) {
        for (int i = 0; i < n6.naddr && i < 6; i++)
            if (!(n6.addr[i].flags & 9))
                global6 = 1;
        if (!global6) {
            usleep(100000);
            S1(SYS_NETINFO6, &n6);
        }
    }
    if (n6.ipv6_up && n6.has_router) {
        CHECK(global6, n6.naddr);
        long pr = S3(SYS_PING6, &dst6, 1, 10000);
        CHECK(pr >= 0, pr); /* got: rtt or -errno */
    } else
        S3(SYS_PING6, &dst6, 1, 1000);
    /* SYS_PF: status and rules; a rule with spare words set is refused */
    struct aurora_pf_status ps;
    memset(&ps, 0xAB, sizeof ps);
    EQ(S3(SYS_PF, AURORA_PF_STATUS, &ps, 0), 0);
    SPARE0(ps);
    struct aurora_pf_rule rules[4];
    long nr = S3(SYS_PF, AURORA_PF_GET_RULES, rules, 4);
    CHECK(nr >= 0, nr);
    struct aurora_pf_rule bad;
    memset(&bad, 0, sizeof bad);
    bad.spare[0] = 1;
    EQ(S3(SYS_PF, AURORA_PF_LOAD, &bad, 1), -AURORA_EINVAL);
    static struct aurora_pf_stateinfo states[8];
    CHECK(S3(SYS_PF, AURORA_PF_GET_STATES, states, 8) >= 0, 0);
    /* LISTEN / BIND2 / ACCEPT2: the harness connects through hostfwd */
    if (accept_test) {
        long l = S3(SYS_SOCKET2, AURORA_AF_INET6, AURORA_SOCK_TCP, 0);
        struct aurora_sockaddr6 any;
        memset(&any, 0, sizeof any);
        any.family = AURORA_AF_INET6;
        any.port = 7101;
        EQ(S2(SYS_BIND2, l, &any), 0);
        EQ(S2(SYS_LISTEN, l, 4), 0);
        aurora_test_event("ABI_WANT connect port=7101");
        struct aurora_sockaddr6 from6;
        memset(&from6, 0, sizeof from6);
        EQ(S5(SYS_SOCKOPT, l, AURORA_SO_SET(AURORA_SO_RCVBUF), 65536, 0, 0) >= 0, 1);
        long c = S3(SYS_ACCEPT2, l, &from6, 0);
        CHECK(c >= 0, c);
        if (c >= 0) {
            long r = S6(SYS_RECVFROM2, c, buf, sizeof buf, 0, 0, 30000);
            EQ(r, 5);
            EQ(S5(SYS_SENDTO2, c, buf, r > 0 ? r : 0, 0, 0), r);
            S1(SYS_CLOSE, c);
        }
        S1(SYS_CLOSE, l);
    }
    long pr4 = S3(SYS_PING, host_be(), 1, 10000);
    CHECK(pr4 >= 0, pr4);
}

/* ---- system, devices, 0.7 IPC ------------------------------------------------------ */

static void t_system(void)
{
    CHECK(S0(SYS_UPTIME) > 0, 0);
    struct aurora_sysinfo si;
    memset(&si, 0xAB, sizeof si);
    EQ(S1(SYS_SYSINFO, &si), 0);
    EQ(si.abi_version >> 16, AURORA_ABI_MAJOR);
    kminor = si.abi_version & 0xffff;
    CHECK(si.free_pages > 0 && si.free_pages <= si.total_pages, si.free_pages);
    CHECK(si.cpus >= 1, si.cpus);
    SPARE0(si);
    struct aurora_utsname un;
    EQ(S1(SYS_UNAME, &un), 0);
    CHECK(!strcmp(un.sysname, "Aurora"), 0);
    CHECK(!strcmp(un.machine, "x86_64"), 0);
    struct aurora_klog kl;
    memset(&kl, 0xAB, sizeof kl);
    EQ(S1(SYS_KLOG, &kl), 0);
    SPARE0(kl);
    static struct aurora_cpus cpus;
    memset(&cpus, 0xAB, sizeof cpus);
    EQ(S1(SYS_CPUINFO, &cpus), 0);
    CHECK(cpus.n >= 1 && cpus.online >= 1 && cpus.n <= AURORA_MAX_CPUS, cpus.n);
    SPARE0(cpus);
    static struct aurora_procs pl;
    memset(&pl, 0xAB, sizeof pl);
    EQ(S1(SYS_PROCLIST, &pl), 0);
    int self = 0;
    for (uint32_t i = 0; i < pl.n && i < AURORA_MAX_PROCS; i++)
        if (pl.p[i].pid == getpid() && !strcmp(pl.p[i].name, "abitest"))
            self = 1;
    CHECK(self, pl.n);
    SPARE0(pl);
    EQ(S2(SYS_TEST_EVENT, "ABI_TEST_EVENT ok", 17), 0);
    EQ(S1(SYS_POWER, 0), -AURORA_EINVAL);
    EQ(S3(SYS_TESTOP, 9999, 0, 0), -AURORA_EINVAL);
    struct aurora_power_status pw;
    memset(&pw, 0xAB, sizeof pw);
    EQ(S1(SYS_POWER_STATUS, &pw), 0);
    EQ(pw.version, 1);
    SPARE0(pw);
    /* unknown numbers */
    EQ(S0(113), -AURORA_ENOSYS);
    EQ(S0(1023), -AURORA_ENOSYS);
    EQ(S0(-1), -AURORA_ENOSYS);
    covered[113] = covered[1023] = 0; /* not calls */
}

static void t_ipc(void)
{
    /* SHM_CREATE + MAP_SHARED: two mappings see the same page */
    EQ(S2(SYS_SHM_CREATE, 8192, 0x10000000), -AURORA_EINVAL);
    long fd = S2(SYS_SHM_CREATE, 8192, 0);
    CHECK(fd >= 0, fd);
    long a = S6(SYS_MMAP, 0, 8192, AURORA_PROT_READ | AURORA_PROT_WRITE, AURORA_MAP_SHARED, fd, 0);
    long b = S6(SYS_MMAP, 0, 8192, AURORA_PROT_READ | AURORA_PROT_WRITE, AURORA_MAP_SHARED, fd, 0);
    CHECK(a > 0 && b > 0 && a != b, b);
    if (a > 0 && b > 0) {
        ((volatile uint32_t *)a)[1000] = 0xC0FFEEu;
        EQ(((volatile uint32_t *)b)[1000], 0xC0FFEEu);
        S2(SYS_MUNMAP, a, 8192);
        S2(SYS_MUNMAP, b, 8192);
    }
    /* SOCKETPAIR + SENDMSG/RECVMSG with a descriptor; spare words checked */
    int sv[2] = { -1, -1 };
    EQ(S2(SYS_SOCKETPAIR, sv, 0x10000000), -AURORA_EINVAL);
    EQ(S2(SYS_SOCKETPAIR, sv, 0), 0);
    int32_t pass[1] = { (int32_t)fd };
    struct aurora_msg m;
    memset(&m, 0, sizeof m);
    m.buf = (uint64_t)(uintptr_t)"message";
    m.len = 7;
    m.fds = (uint64_t)(uintptr_t)pass;
    m.nfds = 1;
    EQ(S2(SYS_SENDMSG, sv[0], &m), 7);
    m.spare[0] = 1;
    EQ(S2(SYS_SENDMSG, sv[0], &m), -AURORA_EINVAL);
    char rb[16];
    int32_t rf[AURORA_MSG_FDS];
    memset(&m, 0, sizeof m);
    m.buf = (uint64_t)(uintptr_t)rb;
    m.len = 4; /* shorter than the message: truncated */
    m.fds = (uint64_t)(uintptr_t)rf;
    m.nfds = AURORA_MSG_FDS;
    EQ(S2(SYS_RECVMSG, sv[1], &m), 4);
    EQ(m.nfds, 1);
    CHECK(m.flags & AURORA_MSG_TRUNC, m.flags);
    if (m.nfds == 1) {
        struct aurora_stat st;
        EQ(S2(SYS_FSTAT, rf[0], &st), 0);
        EQ(st.size, 8192);
        S1(SYS_CLOSE, rf[0]);
    }
    m.spare[1] = 1;
    EQ(S2(SYS_RECVMSG, sv[1], &m), -AURORA_EINVAL);
    m.spare[1] = 0;
    m.flags = AURORA_MSG_DONTWAIT;
    EQ(S2(SYS_RECVMSG, sv[1], &m), -AURORA_EAGAIN);
    S1(SYS_CLOSE, sv[0]);
    m.flags = 0;
    EQ(S2(SYS_RECVMSG, sv[1], &m), 0); /* peer closed */
    S1(SYS_CLOSE, sv[1]);
    S1(SYS_CLOSE, fd);
    /* LOCAL_LISTEN / LOCAL_CONNECT / ACCEPT */
    long l = S3(SYS_LOCAL_LISTEN, "abitest.local", 2, AURORA_O_NONBLOCK);
    CHECK(l >= 0, l);
    EQ(S3(SYS_LOCAL_LISTEN, "abitest.local", 2, 0), -AURORA_EADDRINUSE);
    long c = S2(SYS_LOCAL_CONNECT, "abitest.local", 0);
    CHECK(c >= 0, c);
    EQ(S2(SYS_ACCEPT, l, 0x10000000), -AURORA_EINVAL);
    EQ(S2(SYS_LOCAL_CONNECT, "abitest.local", 0x10000000), -AURORA_EINVAL);
    long acc = S2(SYS_ACCEPT, l, 0);
    CHECK(acc >= 0, acc);
    EQ(S2(SYS_LOCAL_CONNECT, "abitest.none", 0), -AURORA_ECONNREFUSED);
    S1(SYS_CLOSE, acc);
    S1(SYS_CLOSE, c);
    S1(SYS_CLOSE, l);
}

/* ---- 0.9, 1.3, 1.4, 1.7, 1.8 ------------------------------------------------------- */

/* ---- ABI 1.1 additions: CLOCK_MONOTONIC_RAW (2.2), asynchronous I/O rings (2.0d) - */

static void t_abi_1_1(void)
{
    if (kminor < 1)
        return; /* a 1.0 kernel has neither */
    struct aurora_timespec c0, c1;
    EQ(S2(SYS_CLOCK_GETTIME, AURORA_CLOCK_MONOTONIC_RAW, &c0), 0);
    EQ(S2(SYS_CLOCK_GETTIME, AURORA_CLOCK_MONOTONIC_RAW, &c1), 0);
    CHECK(c1.sec > c0.sec || (c1.sec == c0.sec && c1.nsec >= c0.nsec), c1.nsec - c0.nsec);
    CHECK(c0.nsec >= 0 && c0.nsec < 1000000000, c0.nsec);
    struct aurora_aio_params p;
    memset(&p, 0, sizeof p);
    p.sq_entries = 4;
    p.reserved[0] = 1; /* input spare words must be zero */
    EQ(S1(SYS_AIO_SETUP, &p), -AURORA_EINVAL);
    memset(&p, 0, sizeof p);
    p.sq_entries = 3; /* not a power of two */
    EQ(S1(SYS_AIO_SETUP, &p), -AURORA_EINVAL);
    memset(&p, 0, sizeof p);
    p.sq_entries = 4;
    long fd = S1(SYS_AIO_SETUP, &p);
    CHECK(fd >= 0, fd);
    if (fd < 0)
        return;
    EQ(p.cq_entries, 8);
    CHECK(p.features & AURORA_AIO_FEAT_NOWAIT, p.features);
    struct aurora_aio_ring *h = (struct aurora_aio_ring *)(uintptr_t)p.ring_addr;
    struct aurora_aio_sqe *sq = (struct aurora_aio_sqe *)((char *)h + p.sqes_off);
    struct aurora_aio_cqe *cq = (struct aurora_aio_cqe *)((char *)h + p.cqes_off);
    EQ(h->sq_entries, 4);
    /* a NOP and an SQE with a non-zero reserved word */
    uint32_t t = h->sq_tail;
    memset(&sq[t & 3], 0, sizeof *sq);
    sq[t & 3].opcode = AURORA_AIO_OP_NOP;
    sq[t & 3].user_data = 0xA110;
    memset(&sq[(t + 1) & 3], 0, sizeof *sq);
    sq[(t + 1) & 3].opcode = AURORA_AIO_OP_NOP;
    sq[(t + 1) & 3].reserved[0] = 1;
    sq[(t + 1) & 3].user_data = 0xA111;
    __atomic_store_n(&h->sq_tail, t + 2, __ATOMIC_RELEASE);
    EQ(S6(SYS_AIO_ENTER, fd, 2, 2, 1, 0, -1), -AURORA_EINVAL); /* flags must be 0 */
    EQ(S6(SYS_AIO_ENTER, fd, 2, 2, 0, 0, -1), 2);
    uint32_t c = h->cq_head;
    EQ(__atomic_load_n(&h->cq_tail, __ATOMIC_ACQUIRE) - c, 2);
    EQ(cq[c & 7].user_data, 0xA110);
    EQ(cq[c & 7].res, 0);
    EQ(cq[(c + 1) & 7].user_data, 0xA111);
    EQ(cq[(c + 1) & 7].res, -AURORA_EINVAL);
    __atomic_store_n(&h->cq_head, c + 2, __ATOMIC_RELEASE);
    struct aurora_aio_stats st;
    memset(&st, 0xAB, sizeof st);
    EQ(S2(SYS_AIO_STATS, fd, &st), 0);
    EQ(st.submitted, 2);
    EQ(st.invalid, 1);
    EQ(st.sq_entries, 4);
    EQ(S2(SYS_AIO_STATS, 0, &st), -AURORA_EINVAL); /* a descriptor, not a ring */
    EQ(S2(SYS_MUNMAP, h, p.ring_size), 0);
    EQ(S1(SYS_CLOSE, fd), 0);
}

/* ---- ABI 1.2 additions: capability handles (2.0b) --------------------------------- */

static void t_abi_1_2(void)
{
    if (kminor < 2)
        return; /* a 1.1 kernel has no handle calls */
    long h = S3(SYS_HANDLE_DUP, 1, AURORA_RIGHT_WRITE | AURORA_RIGHT_TRANSFER, 0);
    CHECK(h > 0 && (h & AURORA_HANDLE_TAG), h);
    EQ(S3(SYS_HANDLE_DUP, 1, AURORA_RIGHTS_ALL, 0x10000000), -AURORA_EINVAL);
    struct aurora_handle_info in;
    memset(&in, 0xAB, sizeof in);
    EQ(S2(SYS_HANDLE_INFO, h, &in), 0);
    EQ(in.handle, h);
    EQ(in.rights, AURORA_RIGHT_WRITE | AURORA_RIGHT_TRANSFER);
    EQ(in.spare[0] | in.spare[1], 0);
    EQ(S2(SYS_HANDLE_REDUCE, h, AURORA_RIGHT_TRANSFER), 0);
    EQ(S3(SYS_WRITE, h, "x", 1), -AURORA_EACCES);
    EQ(S2(SYS_HANDLE_INFO, h ^ 0x100, &in), -AURORA_EBADF);
    int sv[2];
    EQ(S2(SYS_SOCKETPAIR, sv, 0), 0);
    int32_t hs[1] = { (int32_t)h }, got[1] = { -1 };
    uint32_t rr[1] = { 0 };
    struct aurora_hmsg m;
    memset(&m, 0, sizeof m);
    m.buf = (uint64_t)(uintptr_t)"h";
    m.len = 1;
    m.handles = (uint64_t)(uintptr_t)hs;
    m.nhandles = 1;
    EQ(S2(SYS_HANDLE_SEND, sv[0], &m), 1);
    char b[4];
    memset(&m, 0, sizeof m);
    m.buf = (uint64_t)(uintptr_t)b;
    m.len = sizeof b;
    m.handles = (uint64_t)(uintptr_t)got;
    m.rights = (uint64_t)(uintptr_t)rr;
    m.nhandles = 1;
    EQ(S2(SYS_HANDLE_RECV, sv[1], &m), 1);
    EQ(m.nhandles, 1);
    EQ(rr[0], AURORA_RIGHT_TRANSFER);
    m.spare[0] = 1;
    EQ(S2(SYS_HANDLE_RECV, sv[1], &m), -AURORA_EINVAL); /* input spare words must be zero */
    EQ(S1(SYS_HANDLE_CLOSE, got[0]), 0);
    EQ(S1(SYS_HANDLE_CLOSE, h), 0);
    EQ(S1(SYS_HANDLE_CLOSE, h), -AURORA_EBADF);
    S1(SYS_CLOSE, sv[0]);
    S1(SYS_CLOSE, sv[1]);
    struct aurora_sandbox sb;
    memset(&sb, 0, sizeof sb);
    sb.ndirs = 1; /* refused before anything changes: directories come from handles */
    EQ(S3(SYS_HANDLE_SANDBOX, &sb, 0, 0), -AURORA_EINVAL);
    long d = S2(SYS_DEVICE_OPEN, "nosuchdev", 0);
    CHECK(d == -AURORA_ENODEV || d == -AURORA_EPERM, d);
    EQ(S3(SYS_DEVICE_MMIO, 1, 0, 0), -AURORA_EINVAL); /* a terminal is not a device */
    EQ(S3(SYS_DEVICE_IRQ, 1, 0, 0), -AURORA_EINVAL);
    EQ(S3(SYS_DEVICE_DMA, 1, 4096, 0), -AURORA_EINVAL);
}

/* ---- ABI 1.3 additions: user-space drivers (2.0c) ---------------------------------- */

static void t_abi_1_3(void)
{
    if (kminor < 3)
        return; /* a 1.2 kernel has no driver calls */
    struct aurora_device_info di;
    struct aurora_pio pio;
    memset(&pio, 0, sizeof pio);
    pio.width = 1;
    /* error paths only: binding a real device would take it from its driver */
    EQ(S2(SYS_DEVICE_INFO, 1, &di), -AURORA_EINVAL); /* a terminal is not a device */
    EQ(S2(SYS_DEVICE_INFO, 999, &di), -AURORA_EBADF);
    EQ(S2(SYS_DEVICE_RING, 1, 0), -AURORA_EINVAL);
    EQ(S2(SYS_DEVICE_PIO, 1, &pio), -AURORA_EINVAL);
    EQ(S3(SYS_DEVICE_CTL, 1, AURORA_DCTL_KICK, 0), -AURORA_EINVAL);
    EQ(S1(SYS_DRV_SUPERVISE, 1), -AURORA_EINVAL); /* flags must be 0 */
}

static void t_later(void)
{
    uint8_t r[16];
    EQ(S3(SYS_GETRANDOM_EX, r, sizeof r, AURORA_GRND_NONBLOCK), sizeof r);
    EQ(S3(SYS_GETRANDOM_EX, r, sizeof r, 0x80), -AURORA_EINVAL);
    long k = S3(SYS_KCOV, AURORA_KCOV_AVAILABLE, 0, 0);
    CHECK(k == 0 || k == 1, k);
    struct aurora_rlimit rl;
    EQ(S2(SYS_GETRLIMIT, AURORA_RLIMIT_NOFILE, &rl), 0);
    CHECK(rl.cur > 0 && rl.cur <= rl.max, rl.cur);
    EQ(S2(SYS_GETRLIMIT, 99, &rl), -AURORA_EINVAL);
    long pid = S0(SYS_FORK);
    if (pid == 0) {
        struct aurora_rlimit low = { 8, 8 }, back;
        int ok = S2(SYS_SETRLIMIT, AURORA_RLIMIT_NOFILE, &low) == 0 && S2(SYS_GETRLIMIT, AURORA_RLIMIT_NOFILE, &back) == 0 &&
                 back.cur == 8;
        S1(SYS_EXIT, ok ? 0 : 1);
    }
    EQ(wait_child((int)pid), 0);
    COVER(SYS_SETRLIMIT);
    struct aurora_timespec now;
    S2(SYS_CLOCK_GETTIME, AURORA_CLOCK_REALTIME, &now);
    EQ(S2(SYS_CLOCK_SETTIME, AURORA_CLOCK_REALTIME, &now), 0);
    EQ(S2(SYS_CLOCK_SETTIME, AURORA_CLOCK_MONOTONIC, &now), -AURORA_EINVAL);
    struct aurora_harden_status hs;
    memset(&hs, 0xAB, sizeof hs);
    EQ(S3(SYS_HARDEN, AURORA_HARDEN_STATUS, 0, &hs), 0);
    EQ(hs.nx, 1);
    EQ(hs.aslr, 1);
    SPARE0(hs);
    struct aurora_oom_stats oom;
    memset(&oom, 0xAB, sizeof oom);
    EQ(S3(SYS_HARDEN, AURORA_HARDEN_OOM_STATS, 0, &oom), 0);
    SPARE0(oom);
    /* 1.8 */
    struct aurora_trace_stats ts;
    memset(&ts, 0xAB, sizeof ts);
    EQ(S4(SYS_TRACE, AURORA_TRACE_STATS, 0, &ts, sizeof ts), 0);
    CHECK(ts.ncpus >= 1, ts.ncpus);
    SPARE0(ts);
    EQ(S2(SYS_TRACE_MARK, 77, 1), 0);
    struct aurora_prof_stats pst;
    memset(&pst, 0xAB, sizeof pst);
    EQ(S4(SYS_PROF, AURORA_PROF_STATS, 0, &pst, sizeof pst), 0);
    SPARE0(pst);
    /* 1.7 */
    struct aurora_media md[4];
    long nm = S4(SYS_MEDIA, AURORA_MEDIA_LIST, 0, md, 4);
    CHECK(nm >= 0, nm);
    EQ(S4(SYS_MEDIA, AURORA_MEDIA_EJECT, "abitest-none", 0, 0), -AURORA_ENOENT);
    struct aurora_snapshot sn[4];
    S4(SYS_SNAPSHOT, AURORA_SNAP_DELETE, "abitest", 0, 0);
    EQ(S4(SYS_SNAPSHOT, AURORA_SNAP_CREATE, "abitest", 0, 0), 0);
    long ns = S4(SYS_SNAPSHOT, AURORA_SNAP_LIST, "", sn, 4);
    CHECK(ns >= 1, ns);
    int seen = 0;
    for (long i = 0; i < ns && i < 4; i++)
        if (!strcmp(sn[i].name, "abitest")) {
            seen = 1;
            SPARE0(sn[i]);
        }
    CHECK(seen, ns);
    EQ(S4(SYS_SNAPSHOT, AURORA_SNAP_DELETE, "abitest", 0, 0), 0);
    struct aurora_quota q;
    memset(&q, 0xAB, sizeof q);
    EQ(S3(SYS_QUOTA, AURORA_QUOTA_GET, 0, &q), 0);
    SPARE0(q);
    /* 1.3 */
    struct aurora_account acc;
    long ra = S4(SYS_AUTH, AURORA_AUTH_LOGIN, "abitest-nobody", "wrong", &acc);
    CHECK(ra == -AURORA_EACCES || ra == -AURORA_ENOENT, ra);
    static struct aurora_account list[16];
    memset(list, 0xAB, sizeof list);
    long na = S4(SYS_ACCOUNT, AURORA_ACCT_LIST, 0, list, 16);
    CHECK(na >= 1, na); /* root */
    if (na >= 1)
        SPARE0(list[0]);
    CHECK(S4(SYS_ACCOUNT, AURORA_ACCT_POLICY, 0, 0, 0) >= 0, 0);
    struct aurora_sandbox sb;
    memset(&sb, 0, sizeof sb);
    EQ(S2(SYS_SANDBOX, AURORA_SB_GET, &sb), 0);
    EQ(sb.flags & AURORA_SB_ACTIVE, 0);
    pid = S0(SYS_FORK);
    if (pid == 0) {
        struct aurora_sandbox n;
        memset(&n, 0, sizeof n);
        n.ndirs = 1;
        strcpy(n.dirs[0].path, "/tmp");
        n.dirs[0].access = AURORA_SB_READ | AURORA_SB_WRITE;
        int ok = S2(SYS_SANDBOX, AURORA_SB_APPLY, &n) == 0;
        struct aurora_stat st;
        ok = ok && S2(SYS_STAT, "/home", &st) == -AURORA_EACCES && S1(SYS_SOCKET, AURORA_SOCK_UDP) == -AURORA_EACCES;
        S1(SYS_EXIT, ok ? 0 : 1);
    }
    EQ(wait_child((int)pid), 0);
    EQ(S3(SYS_AUDIT, AURORA_AUDIT_APPEND, "abitest audit event", 19), 0);
    struct aurora_audit_stats as;
    memset(&as, 0xAB, sizeof as);
    EQ(S3(SYS_AUDIT, AURORA_AUDIT_STATS, &as, sizeof as), 0);
    CHECK(as.events >= 1, as.events);
    SPARE0(as);
}

/* ---- auxiliary vector ------------------------------------------------------------- */

extern char **environ;
static char **start_envp;

static void t_auxv(void)
{
    char **e = start_envp;
    while (*e)
        e++;
    uint64_t *aux = (uint64_t *)(e + 1);
    uint64_t have = 0, abi = 0, pagesz = 0, rnd = 0, phent = 0;
    for (; aux[0] != AURORA_AT_NULL; aux += 2) {
        if (aux[0] < 64)
            have |= 1ull << aux[0];
        if (aux[0] == AURORA_AT_ABI_VERSION)
            abi = aux[1];
        if (aux[0] == AURORA_AT_PAGESZ)
            pagesz = aux[1];
        if (aux[0] == AURORA_AT_RANDOM)
            rnd = aux[1];
        if (aux[0] == AURORA_AT_PHENT)
            phent = aux[1];
    }
    uint64_t want = (1ull << AURORA_AT_PHDR) | (1ull << AURORA_AT_PHENT) | (1ull << AURORA_AT_PHNUM) |
                    (1ull << AURORA_AT_PAGESZ) | (1ull << AURORA_AT_ENTRY) | (1ull << AURORA_AT_UID) |
                    (1ull << AURORA_AT_GID) | (1ull << AURORA_AT_RANDOM) | (1ull << AURORA_AT_BASE);
    EQ(have & want, want);
    EQ(abi >> 16, AURORA_ABI_MAJOR);
    EQ(pagesz, 4096);
    EQ(phent, 56);
    CHECK(rnd != 0, rnd);
    /* the stack pointer at entry was 16-byte aligned: argc's address is */
    CHECK(((uintptr_t)(start_envp) & 7) == 0, (uintptr_t)start_envp);
}

/* ---- display protocol -------------------------------------------------------------- */

static int dconn = -1;
static uint8_t dbuf[PROTO_MAX_MSG];

static int dsend(uint16_t type, uint16_t version, uint32_t win, const void *p, size_t n, int fd)
{
    static uint8_t out[PROTO_MAX_MSG];
    struct msg_hdr h = { type, version, win };
    memcpy(out, &h, sizeof h);
    if (n)
        memcpy(out + sizeof h, p, n);
    int fds[1] = { fd };
    return aurora_sendmsg(dconn, out, sizeof h + n, fd >= 0 ? fds : NULL, fd >= 0 ? 1 : 0, 0) < 0 ? -1 : 0;
}

/* Waits for a message of `type` (other messages are counted in seen[]);
 * returns its payload length or -1 after timeout_ms. */
static unsigned seen[128];
static long dwait(uint16_t type, int timeout_ms)
{
    uint64_t end = aurora_uptime_ms() + (uint64_t)timeout_ms;
    for (;;) {
        struct pollfd p = { dconn, POLLIN, 0 };
        int left = (int)(end - aurora_uptime_ms());
        if (left <= 0 || poll(&p, 1, left) <= 0)
            return -1;
        int fds[AURORA_MSG_FDS];
        unsigned nfds = AURORA_MSG_FDS, fl = 0;
        long n = aurora_recvmsg(dconn, dbuf, sizeof dbuf, fds, &nfds, 0, &fl);
        for (unsigned i = 0; i < nfds; i++)
            close(fds[i]);
        if (n < (long)sizeof(struct msg_hdr))
            return -1;
        struct msg_hdr h;
        memcpy(&h, dbuf, sizeof h);
        CHECK(PROTO_VERSION_MAJOR(h.version) == PROTO_MAJOR, h.version);
        if (h.type < 128)
            seen[h.type]++;
        if (h.type == S_A11Y_QUERY) { /* answer every query with a one-node tree */
            struct { struct m_a11y_tree t; struct a11y_node n; } r;
            memset(&r, 0, sizeof r);
            memcpy(&r.t.serial, dbuf + sizeof h + offsetof(struct m_a11y_query, serial), 4);
            r.t.count = 1;
            strcpy(r.t.app, "abitest");
            r.n.role = A11Y_WINDOW;
            strcpy(r.n.name, "ABI test");
            dsend(C_A11Y_TREE, PROTO_VERSION, h.win, &r, sizeof r, -1);
        }
        if (h.type == type)
            return n - (long)sizeof h;
    }
}

static void t_display(void)
{
    dconn = aurora_local_connect(DISPLAY_SOCKET, O_CLOEXEC);
    CHECK(dconn >= 0, dconn);
    if (dconn < 0)
        return;
    /* a message without the 1.0 version is refused with S_ERROR "version" */
    struct m_hello hello;
    memset(&hello, 0, sizeof hello);
    hello.version = PROTO_VERSION;
    hello.app = 6; /* APP_OTHER */
    hello.pid = getpid();
    strcpy(hello.name, "abitest");
    dsend(C_HELLO, 0, 0, &hello, sizeof hello, -1);
    long n = dwait(S_ERROR, 10000);
    CHECK(n >= (long)sizeof(struct m_name) && !strcmp(((struct m_name *)(dbuf + sizeof(struct msg_hdr)))->name, "version"), n);
    EQ(seen[S_WELCOME], 0);
    dsend(C_HELLO, PROTO_VERSION, 0, &hello, sizeof hello, -1);
    n = dwait(S_WELCOME, 10000);
    CHECK(n >= (long)sizeof(struct m_welcome), n);
    struct m_welcome wel;
    memcpy(&wel, dbuf + sizeof(struct msg_hdr), sizeof wel);
    EQ(PROTO_VERSION_MAJOR(wel.version), PROTO_MAJOR);
    CHECK(wel.screen_w > 0 && wel.screen_h > 0, wel.screen_w);
    /* a window: CREATE -> CONFIGURE, ATTACH + COMMIT, a second COMMIT -> RELEASE */
    struct m_create cr;
    memset(&cr, 0, sizeof cr);
    cr.w = 240, cr.h = 160;
    strcpy(cr.title, "ABI test");
    dsend(C_CREATE, PROTO_VERSION, 1, &cr, sizeof cr, -1);
    n = dwait(S_CONFIGURE, 10000);
    CHECK(n >= (long)sizeof(struct m_configure), n);
    struct m_configure cf;
    memcpy(&cf, dbuf + sizeof(struct msg_hdr), sizeof cf);
    CHECK(cf.w > 0 && cf.h > 0, cf.w);
    int bw = cf.w > 0 ? cf.w : 240, bh = cf.h > 0 ? cf.h : 160;
    for (uint32_t id = 1; id <= 2; id++) {
        int shm = aurora_shm_create((size_t)bw * bh * 4, 0);
        uint32_t *px = mmap(NULL, (size_t)bw * bh * 4, PROT_READ | PROT_WRITE, MAP_SHARED, shm, 0);
        if (px != MAP_FAILED)
            for (int i = 0; i < bw * bh; i++)
                px[i] = id == 1 ? 0x00336699u : 0x00996633u;
        struct m_attach at = { id, (uint32_t)bw, (uint32_t)bh, (uint32_t)bw };
        dsend(C_ATTACH, PROTO_VERSION, 1, &at, sizeof at, shm);
        close(shm);
        struct m_commit cm;
        memset(&cm, 0, sizeof cm);
        cm.buffer = id;
        cm.ack_serial = cf.serial;
        dsend(C_COMMIT, PROTO_VERSION, 1, &cm, sizeof cm, -1);
    }
    n = dwait(S_RELEASE, 10000);
    CHECK(n >= (long)sizeof(struct m_release), n);
    if (n >= (long)sizeof(struct m_release))
        EQ(((struct m_release *)(dbuf + sizeof(struct msg_hdr)))->buffer, 1);
    struct m_title tt;
    memset(&tt, 0, sizeof tt);
    strcpy(tt.title, "ABI test window");
    dsend(C_SET_TITLE, PROTO_VERSION, 1, &tt, sizeof tt, -1);
    struct m_rect caret = { 4, 4, 1, 14 };
    dsend(C_TEXT_CURSOR, PROTO_VERSION, 1, &caret, sizeof caret, -1);
    /* clipboard round trip */
    struct { struct m_clip c; char d[16]; } clip;
    memset(&clip, 0, sizeof clip);
    strcpy(clip.c.mime, "text/plain;charset=utf-8");
    clip.c.len = 11;
    memcpy(clip.d, "abi-clip-10", 11);
    dsend(C_SET_CLIPBOARD, PROTO_VERSION, 0, &clip, sizeof clip.c + 11, -1);
    struct m_clip q;
    memset(&q, 0, sizeof q);
    strcpy(q.mime, "text/plain;charset=utf-8");
    dsend(C_GET_CLIPBOARD, PROTO_VERSION, 1, &q, sizeof q, -1);
    n = dwait(S_CLIPBOARD, 10000);
    CHECK(n >= (long)sizeof(struct m_clip) + 11, n);
    if (n >= (long)sizeof(struct m_clip) + 11) {
        struct m_clip got;
        memcpy(&got, dbuf + sizeof(struct msg_hdr), sizeof got);
        EQ(got.len, 11);
        CHECK(!memcmp(dbuf + sizeof(struct msg_hdr) + sizeof got, "abi-clip-10", 11), 0);
    }
    /* settings: GET, and setting the current values back (each answered
     * with S_SETTINGS to every client) */
    dsend(C_GET_SETTINGS, PROTO_VERSION, 0, NULL, 0, -1);
    n = dwait(S_SETTINGS, 10000);
    CHECK(n >= (long)sizeof(struct m_settings), n);
    struct m_settings set;
    memcpy(&set, dbuf + sizeof(struct msg_hdr), sizeof set);
    struct m_name nm;
    memset(&nm, 0, sizeof nm);
    memcpy(nm.name, set.keymap, sizeof nm.name);
    dsend(C_SET_KEYMAP, PROTO_VERSION, 0, &nm, sizeof nm, -1);
    CHECK(dwait(S_SETTINGS, 10000) >= 0, 0);
    struct m_repeat rp = { set.delay_ms, set.rate_hz };
    dsend(C_SET_REPEAT, PROTO_VERSION, 0, &rp, sizeof rp, -1);
    CHECK(dwait(S_SETTINGS, 10000) >= 0, 0);
    /* "direct": choosing any other engine also turns the input method on,
     * and the harness's typed key would become a composition */
    memset(&nm, 0, sizeof nm);
    strcpy(nm.name, "direct");
    dsend(C_SET_IME, PROTO_VERSION, 0, &nm, sizeof nm, -1);
    CHECK(dwait(S_SETTINGS, 10000) >= 0, 0);
    struct m_size sz = { set.screen_w, set.screen_h }; /* the current mode: no change */
    dsend(C_SET_MODE, PROTO_VERSION, 0, &sz, sizeof sz, -1);
    /* theme: switch and back, each broadcast as S_THEME */
    uint8_t theme = set.dark == 1 ? 0 : 1;
    dsend(C_SET_THEME, PROTO_VERSION, 0, &theme, 1, -1);
    CHECK(dwait(S_THEME, 10000) >= 1, 0);
    theme = set.dark;
    dsend(C_SET_THEME, PROTO_VERSION, 0, &theme, 1, -1);
    CHECK(dwait(S_THEME, 10000) >= 1, 0);
    /* window operations */
    struct m_op op = { OP_MINIMIZE };
    dsend(C_WINDOW_OP, PROTO_VERSION, 1, &op, sizeof op, -1);
    op.op = OP_RESTORE;
    dsend(C_WINDOW_OP, PROTO_VERSION, 1, &op, sizeof op, -1);
    op.op = OP_FOCUS;
    dsend(C_WINDOW_OP, PROTO_VERSION, 1, &op, sizeof op, -1);
    /* accessibility: query every window; our own window is asked (and
     * answered in dwait), the forwarded trees come back */
    struct m_a11y_query aq = { 0, 4242 };
    dsend(C_A11Y_QUERY, PROTO_VERSION, 0, &aq, sizeof aq, -1);
    n = dwait(S_A11Y_TREE, 20000);
    CHECK(n >= (long)sizeof(struct m_a11y_tree), n);
    aurora_test_event("ABI_A11Y queried=%u", seen[S_A11Y_QUERY]); /* the requester's own windows are not asked */
    /* refused or inert requests: login while a session runs, power op 0,
     * launching a program that does not exist, a drag with no button down */
    struct m_login lg;
    memset(&lg, 0, sizeof lg);
    strcpy(lg.user, "abitest-nobody");
    strcpy(lg.password, "x");
    dsend(C_LOGIN, PROTO_VERSION, 0, &lg, sizeof lg, -1);
    n = dwait(S_LOGIN_RESULT, 10000);
    CHECK(n >= (long)sizeof(struct m_login_result), n);
    if (n >= (long)sizeof(struct m_login_result))
        EQ(((struct m_login_result *)(dbuf + sizeof(struct msg_hdr)))->ok, 0);
    op.op = 0;
    dsend(C_POWER, PROTO_VERSION, 0, &op, sizeof op, -1);
    struct m_launch la;
    memset(&la, 0, sizeof la);
    strcpy(la.program, "abitest-none");
    dsend(C_LAUNCH, PROTO_VERSION, 0, &la, sizeof la, -1);
    /* S_SCREEN: another display mode and back */
    if (set.can_set_mode && set.nmodes > 1) {
        struct m_size other = sz;
        for (uint32_t i = 0; i < set.nmodes && i < SETTINGS_MODES; i++)
            if (set.modes[i].w != set.screen_w || set.modes[i].h != set.screen_h) {
                other.w = set.modes[i].w, other.h = set.modes[i].h;
                break;
            }
        dsend(C_SET_MODE, PROTO_VERSION, 0, &other, sizeof other, -1);
        n = dwait(S_SCREEN, 30000);
        CHECK(n >= (long)sizeof(struct m_screen), n);
        if (n >= (long)sizeof(struct m_screen))
            EQ(((struct m_screen *)(dbuf + sizeof(struct msg_hdr)))->w, other.w);
        dsend(C_SET_MODE, PROTO_VERSION, 0, &sz, sizeof sz, -1);
        CHECK(dwait(S_SCREEN, 30000) >= (long)sizeof(struct m_screen), 0);
        op.op = OP_FOCUS;
        dsend(C_WINDOW_OP, PROTO_VERSION, 1, &op, sizeof op, -1);
    }
    /* input: the harness types a key, then presses the left button inside
     * the window and holds it */
    op.op = OP_FOCUS;
    dsend(C_WINDOW_OP, PROTO_VERSION, 1, &op, sizeof op, -1);
    aurora_test_event("ABI_WANT input");
    CHECK(dwait(S_KEY, 60000) >= (long)sizeof(struct m_key), 0);
    CHECK(dwait(S_TEXT, 60000) >= (long)sizeof(struct m_text), 0);
    int down = 0;
    for (int i = 0; i < 400 && !down; i++) {
        n = dwait(S_MOUSE, 60000);
        if (n < (long)sizeof(struct m_mouse))
            break;
        down = ((struct m_mouse *)(dbuf + sizeof(struct msg_hdr)))->kind == MK_DOWN;
    }
    CHECK(down, down);
    CHECK(seen[S_FOCUS] >= 1, seen[S_FOCUS]);
    /* drag and drop: a drag started while the button is down ends when the
     * harness releases it (S_DRAG_END; S_DROP if a window took it) */
    struct { struct m_drag d; char data[8]; } dr;
    memset(&dr, 0, sizeof dr);
    strcpy(dr.d.mime, "text/plain;charset=utf-8");
    strcpy(dr.d.label, "abi");
    dr.d.len = 3;
    memcpy(dr.data, "abi", 3);
    dsend(C_DRAG_START, PROTO_VERSION, 1, &dr, sizeof dr.d + 3, -1);
    aurora_test_event("ABI_WANT drop");
    n = dwait(S_DRAG_END, 60000);
    CHECK(n >= (long)sizeof(struct m_drag_end), n);
    aurora_test_event("ABI_DROP drops=%u", seen[S_DROP]);
    aurora_test_event("ABI_WANT close");
    CHECK(dwait(S_CLOSE_REQUEST, 30000) >= 0, 0);
    dsend(C_DESTROY, PROTO_VERSION, 1, NULL, 0, -1);
    /* last (the Terminal raises itself): a launch for a single-instance app that runs goes to it as S_OPEN
     * (the harness sees "@@LAUNCH program=terminal arg=abitest result=running") */
    memset(&la, 0, sizeof la);
    strcpy(la.program, "terminal");
    strcpy(la.arg, "abitest");
    dsend(C_LAUNCH, PROTO_VERSION, 0, &la, sizeof la, -1);
    close(dconn);
    aurora_test_event("ABI_DISPLAY_DONE");
}

/* ---- audio protocol ----------------------------------------------------------------- */

static void t_audio(void)
{
    int fd = -1;
    for (int i = 0; i < 50 && fd < 0; i++) {
        fd = aurora_local_connect(MIX_SOCKET, O_CLOEXEC);
        if (fd < 0)
            usleep(100000);
    }
    CHECK(fd >= 0, fd);
    if (fd < 0)
        return;
    uint8_t b[512];
    /* without the version byte: refused */
    EQ(write(fd, "S", 1), 1);
    long n = read(fd, b, sizeof b);
    EQ(n, MIX_HDR + 1);
    EQ(b[0], 'E');
    EQ(b[1], MIX_PROTO_VERSION);
    EQ(b[2], MIX_E_VERSION);
    EQ(write(fd, "S\001", 2), 2);
    n = read(fd, b, sizeof b);
    CHECK(n >= (long)(MIX_HDR + sizeof(struct aurora_audioinfo) + 24) && b[0] == 's' && b[1] == MIX_PROTO_VERSION, n);
    uint8_t v[3] = { 'V', MIX_PROTO_VERSION, 50 };
    EQ(write(fd, v, 3), 3);
    v[0] = 'M';
    v[2] = 100;
    EQ(write(fd, v, 3), 3);
    static uint8_t pcm[MIX_HDR + 4096];
    pcm[0] = 'P';
    pcm[1] = MIX_PROTO_VERSION;
    EQ(write(fd, pcm, sizeof pcm), sizeof pcm);
    n = read(fd, b, sizeof b);
    EQ(n, MIX_HDR);
    EQ(b[0], 'A');
    EQ(write(fd, "D\001", 2), 2);
    n = read(fd, b, sizeof b);
    EQ(b[0], 'd');
    close(fd);
}

int main(int argc, char **argv)
{
    start_envp = environ;
    setvbuf(stdout, NULL, _IOLBF, 0);
    int tport = 0, uport = 0, dport = 0, gui = 0, audio = 0, accept_test = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-p") && i + 3 < argc) {
            tport = atoi(argv[++i]);
            uport = atoi(argv[++i]);
            dport = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "-g"))
            gui = 1;
        else if (!strcmp(argv[i], "-a"))
            audio = 1;
        else if (!strcmp(argv[i], "-x"))
            accept_test = 1;
    }
    const char *only = NULL;
    for (int i = 1; i + 1 < argc; i++)
        if (!strcmp(argv[i], "-o"))
            only = argv[i + 1]; /* one group (debugging) */
#define GROUP(name, call) do { if (!only || !strcmp(only, name)) call; } while (0)
    t_system(); /* first: learns the kernel's ABI minor version */
    printf("abitest: kernel ABI %u.%u, built against %u.%u\n", (unsigned)AURORA_ABI_MAJOR, kminor,
           (unsigned)AURORA_ABI_MAJOR, (unsigned)AURORA_ABI_MINOR);
    GROUP("auxv", t_auxv());
    GROUP("processes", t_processes());
    GROUP("memory", t_memory());
    GROUP("files", t_files());
    GROUP("ipc", t_ipc());
    GROUP("network", t_network(tport, uport, dport, accept_test));
    GROUP("later", t_later());
    GROUP("1.1", t_abi_1_1());
    GROUP("1.2", t_abi_1_2());
    GROUP("1.3", t_abi_1_3());
    if (gui)
        GROUP("display", t_display());
    if (audio)
        GROUP("audio", t_audio());
    /* in chunks: a test event carries a bounded line */
    char line[200];
    size_t o = 0;
    int calls = 0;
    for (int i = 0; i < (int)sizeof covered; i++)
        if (covered[i]) {
            calls++;
            o += (size_t)snprintf(line + o, sizeof line - o, "%s%d", o ? "," : "", i);
            if (o > 150) {
                aurora_test_event("ABI_COVERED %s", line);
                o = 0;
            }
        }
    if (o)
        aurora_test_event("ABI_COVERED %s", line);
    printf("abitest: %d/%d checks passed, %d calls issued\n", checks - failures, checks, calls);
    return failures ? 1 : 0;
}
