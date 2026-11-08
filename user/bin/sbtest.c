/* sbtest: checks run inside a sandbox (1.3, tools/users_test.py).
 *   sandbox --rw DIR sbtest deny DIR OUTSIDE_FILE OUTSIDE_PROGRAM
 *       DIR is the only writable grant; OUTSIDE_FILE an existing file and
 *       OUTSIDE_PROGRAM an executable copy outside every grant. Prints one
 *       line per check and "sbtest: N/M passed".
 *   sandbox --net sbtest net        a TCP and a UDP socket can be made
 *   sandbox sbtest calls            the system calls other releases added
 *       (0.9 rlimits/clock/hardening, 1.4 power status, 1.5 IPv6 sockets,
 *       resolver, ping6, pf, 1.8 trace/prof): refused without the net grant
 *       or privilege, power status still answered (integration of 1.3)
 * Every check is a real system call; the expected errors are those the
 * kernel gives a sandboxed process (EACCES, or EPERM for widening and
 * elevation). */
#include <aurora.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int pass, total;

static void check(const char *name, bool ok, int err)
{
    total++;
    pass += ok;
    printf("sbtest: %s %s (errno %d %s)\n", name, ok ? "ok" : "FAIL", err, err ? strerror(err) : "-");
    aurora_test_event("SBTEST check=%s ok=%d errno=%d", name, ok ? 1 : 0, err);
}

/* r < 0 with errno == want */
#define DENIED(name, expr, want)          \
    do {                                  \
        errno = 0;                        \
        long _r = (long)(expr);           \
        int _e = errno;                   \
        check(name, _r < 0 && _e == (want), _r < 0 ? _e : 0); \
    } while (0)

static int child_status(pid_t pid)
{
    int st = 0;
    if (waitpid(pid, &st, 0) != pid)
        return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

static int deny(const char *dir, const char *outside, const char *prog)
{
    char path[256], parent[256], moved[256];
    snprintf(path, sizeof path, "%s/inside.txt", dir);
    snprintf(parent, sizeof parent, "%s", dir);
    char *slash = strrchr(parent, '/');
    if (slash && slash != parent)
        *slash = 0;
    snprintf(moved, sizeof moved, "%s/escaped.txt", parent);

    /* Inside the grant everything works. */
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    bool w = fd >= 0 && write(fd, "inside\n", 7) == 7;
    if (fd >= 0)
        close(fd);
    char buf[64] = "";
    fd = open(path, O_RDONLY);
    bool r = fd >= 0 && read(fd, buf, sizeof buf - 1) == 7;
    if (fd >= 0)
        close(fd);
    check("inside-write-read", w && r && !strncmp(buf, "inside", 6), w && r ? 0 : errno);
    DIR *d = opendir(dir);
    check("inside-opendir", d != NULL, d ? 0 : errno);
    if (d)
        closedir(d);
    fd = open("/dev/null", O_WRONLY);
    check("dev-null", fd >= 0, fd >= 0 ? 0 : errno);
    if (fd >= 0)
        close(fd);

    /* Outside it nothing does. */
    DENIED("open-outside", open(outside, O_RDONLY), EACCES);
    struct stat st;
    DENIED("stat-outside", stat(outside, &st), EACCES);
    DENIED("open-parent-dir", open(parent, O_RDONLY | O_DIRECTORY), EACCES);
    DENIED("create-outside", open(moved, O_WRONLY | O_CREAT, 0644), EACCES);
    DENIED("rename-out", rename(path, moved), EACCES);
    DENIED("unlink-outside", unlink(outside), EACCES);
    DENIED("mkdir-outside", mkdir(moved, 0755), EACCES);
    DENIED("chdir-outside", chdir(parent), EACCES);
    DENIED("audit-log", open("/home/.aurora/audit.log", O_RDONLY), EACCES);
    DENIED("device-console", open("/dev/console", O_WRONLY), EACCES);
    DENIED("socket-tcp", aurora_socket(AURORA_SOCK_TCP), EACCES);
    DENIED("socket-udp", aurora_socket(AURORA_SOCK_UDP), EACCES);
    uint32_t ip;
    DENIED("resolve", aurora_resolve("example.com", &ip, 100), EACCES);
    DENIED("display", aurora_local_connect("system.display", 0), EACCES);
    DENIED("elevate-sudo", aurora_auth(AURORA_AUTH_SUDO, NULL, "x", NULL), EPERM);
    DENIED("kill-init", kill(1, 0), EPERM);

    /* Children inherit the sandbox: open and exec from a forked child. */
    pid_t pid = fork();
    if (pid == 0) {
        int f = open(outside, O_RDONLY);
        _exit(f < 0 && errno == EACCES ? 0 : 1);
    }
    check("child-open-outside", pid > 0 && child_status(pid) == 0, 0);
    pid = fork();
    if (pid == 0) {
        char *av[] = { (char *)prog, NULL };
        execv(prog, av);
        _exit(errno == EACCES ? 0 : 1);
    }
    check("child-exec-outside", pid > 0 && child_status(pid) == 0, 0);
    pid = fork();
    if (pid == 0) {
        char *av[] = { "true", NULL };
        execv("/system/bin/true", av);
        _exit(99);
    }
    check("exec-granted", pid > 0 && child_status(pid) == 0, 0);

    /* No widening: /home rw is outside the grant. Narrowing works. */
    struct aurora_sandbox sb;
    memset(&sb, 0, sizeof sb);
    sb.ndirs = 1;
    strcpy(sb.dirs[0].path, "/home");
    sb.dirs[0].access = AURORA_SB_READ | AURORA_SB_WRITE;
    DENIED("widen-dir", aurora_sandbox_apply(&sb), EPERM);
    memset(&sb, 0, sizeof sb);
    sb.flags = AURORA_SB_NET;
    DENIED("widen-net", aurora_sandbox_apply(&sb), EPERM);
    pid = fork();
    if (pid == 0) {
        memset(&sb, 0, sizeof sb);
        sb.ndirs = 1;
        strcpy(sb.dirs[0].path, dir);
        sb.dirs[0].access = AURORA_SB_READ;
        if (aurora_sandbox_apply(&sb) != 0)
            _exit(2);
        int f = open(path, O_WRONLY | O_APPEND);
        _exit(f < 0 && errno == EACCES ? 0 : 1);
    }
    check("narrow-to-readonly", pid > 0 && child_status(pid) == 0, 0);

    aurora_sandbox_get(&sb);
    check("still-sandboxed", (sb.flags & AURORA_SB_ACTIVE) != 0, 0);
    printf("sbtest: %d/%d passed\n", pass, total);
    return pass == total ? 0 : 1;
}

static int net(void)
{
    /* DHCP may still be running when the boot script starts: wait for it,
     * but a sandbox refusal (EACCES) is final. */
    int t = -1, u = -1;
    for (int i = 0; i < 300; i++) {
        t = aurora_socket(AURORA_SOCK_TCP);
        if (t >= 0 || errno != ENETDOWN)
            break;
        usleep(100000);
    }
    u = aurora_socket(AURORA_SOCK_UDP);
    check("socket-tcp-granted", t >= 0, t >= 0 ? 0 : errno);
    check("socket-udp-granted", u >= 0, u >= 0 ? 0 : errno);
    if (t >= 0)
        close(t);
    if (u >= 0)
        close(u);
    printf("sbtest: %d/%d passed\n", pass, total);
    return pass == total ? 0 : 1;
}

/* Raw system call (the numbers of aurora_abi.h): the libc wrappers would
 * add their own checks. Returns the kernel's result (negative errno). */
static long raw(long n, long a, long b, long c, long d)
{
    long r;
    register long r10 __asm__("r10") = d;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10) : "memory");
    return r;
}

static void refused(const char *name, long r)
{
    check(name, r == -EACCES || r == -EPERM, r < 0 ? (int)-r : 0);
}

static int calls(void)
{
    struct aurora_sockaddr6 sa;
    memset(&sa, 0, sizeof sa);
    static uint8_t buf[4096];
    refused("socket2-inet6", raw(SYS_SOCKET2, AURORA_AF_INET6, AURORA_SOCK_TCP, 0, 0));
    refused("socket2-inet", raw(SYS_SOCKET2, AURORA_AF_INET, AURORA_SOCK_UDP, 0, 0));
    refused("resolve2", raw(SYS_RESOLVE2, (long)"example.org", 28, (long)&sa, 1));
    refused("ping6", raw(SYS_PING6, (long)&sa, 1, 100, 0));
    refused("pf", raw(SYS_PF, 0, (long)buf, 0, 0));
    refused("trace", raw(SYS_TRACE, AURORA_TRACE_STATS, 0, (long)buf, sizeof buf));
    refused("prof", raw(SYS_PROF, AURORA_PROF_STATS, 0, (long)buf, sizeof buf));
    struct aurora_rlimit rl = { 1u << 20, 1u << 20 };
    refused("setrlimit", raw(SYS_SETRLIMIT, AURORA_RLIMIT_NOFILE, (long)&rl, 0, 0));
    struct aurora_timespec ts = { 1800000000, 0 };
    refused("clock_settime", raw(SYS_CLOCK_SETTIME, AURORA_CLOCK_REALTIME, (long)&ts, 0, 0));
    refused("harden-selftest", raw(SYS_HARDEN, AURORA_HARDEN_SELFTEST, AURORA_HT_NX_DATA, (long)buf, 0));
    struct aurora_power_status ps;
    long r = raw(SYS_POWER_STATUS, (long)&ps, 0, 0, 0);
    check("power-status-readable", r == 0, r < 0 ? (int)-r : 0);
    struct aurora_harden_status hs;
    r = raw(SYS_HARDEN, AURORA_HARDEN_STATUS, 0, (long)&hs, 0);
    check("harden-status-readable", r == 0, r < 0 ? (int)-r : 0);
    printf("sbtest: %d/%d passed\n", pass, total);
    return pass == total ? 0 : 1;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc == 5 && !strcmp(argv[1], "deny"))
        return deny(argv[2], argv[3], argv[4]);
    if (argc == 2 && !strcmp(argv[1], "net"))
        return net();
    if (argc == 2 && !strcmp(argv[1], "calls"))
        return calls();
    fprintf(stderr, "usage: sbtest deny DIR OUTSIDE_FILE OUTSIDE_PROGRAM | sbtest net\n");
    return 2;
}
