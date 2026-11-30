/* bench: in-guest micro-benchmarks for the 1.0g performance baseline
 * (tools/perf_test.py). Each prints one line
 *     AURORA_BENCH name=<test> key=value ...
 * on stdout. Times are TSC ticks (`cyc=`): the guest's PIT-based clock
 * loses ticks when the host is busy, the TSC (under TCG: the host's) does
 * not. tools/perf_test.py converts ticks to time with a rate it measures
 * against the host clock between two `bench tscmark` lines.
 *
 *   bench settle [NET]                wait for the desktop (Welcome running), and the network if NET
 *   bench calib                       TSC ticks per second of guest clock (contention check)
 *   bench tscmark TAG                 print the TSC and the guest clock
 *   bench syscall                     getppid() round trip
 *   bench ctxsw                       pipe ping-pong between two processes
 *   bench yield                       sched_yield() between two processes
 *   bench file DIR [COUNT] [SIZE]     write+fsync, then read, COUNT files of SIZE bytes
 *   bench tcp IP PORT BYTES           send BYTES to a sink, wait for its "OK"
 *   bench tcprecv IP PORT BYTES       ask a source for BYTES and receive them
 *   bench frames                      SIGUSR2 to the display server (full-screen frame run)
 *   bench framedump                   SIGUSR1 to the display server (report frames so far)
 */
#include <errno.h>
#include <stdbool.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>
#include <aurora.h>

/* Each timed loop runs for at least run_cyc TSC ticks (about 1 s; set in
 * main from a 200 ms estimate against the guest clock). */
static uint64_t run_cyc;

static uint8_t buf[64 * 1024], rbuf[64 * 1024];

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static uint64_t tsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static uint64_t switches(void)
{
    static struct aurora_procs p;
    return aurora_proclist(&p) == 0 ? p.context_switches : 0;
}

static int calib(void)
{
    /* The guest clock (PIT ticks) against the TSC over 1 s of guest time.
     * Under TCG the TSC follows the host's TSC; the PIT loses ticks when
     * the host does not run the vCPU in time, so tools/perf_test.py uses
     * this only as a contention indicator and calibrates the TSC against
     * the host clock with `bench tscmark`. */
    uint64_t m0 = now_ms(), m;
    while ((m = now_ms()) == m0)
        ;
    uint64_t t0 = tsc();
    while (now_ms() < m + 1000)
        ;
    uint64_t t1 = tsc();
    uint64_t m1 = now_ms();
    printf("AURORA_BENCH name=calib tsc_per_guest_s=%llu ms=%llu\n",
           (unsigned long long)((t1 - t0) * 1000 / (m1 - m)), (unsigned long long)(m1 - m));
    return 0;
}

static int tscmark(const char *tag)
{
    printf("AURORA_BENCH name=tscmark_%s tsc=%llu guest_ms=%llu\n", tag, (unsigned long long)tsc(),
           (unsigned long long)now_ms());
    return 0;
}

static int bench_syscall(void)
{
    uint64_t n = 1000, ms = 0; /* ms: TSC ticks (name kept short) */
    for (;;) {
        uint64_t t0 = tsc();
        for (uint64_t i = 0; i < n; i++)
            (void)getppid();
        ms = tsc() - t0;
        if (ms >= run_cyc)
            break;
        n *= 2;
    }
    printf("AURORA_BENCH name=syscall iters=%llu cyc=%llu\n", (unsigned long long)n, (unsigned long long)ms);
    return 0;
}

static int bench_ctxsw(void)
{
    int a[2], b[2];
    if (pipe(a) || pipe(b)) {
        perror("bench: pipe");
        return 1;
    }
    pid_t pid = fork();
    if (pid == 0) {
        char c;
        for (;;) {
            if (read(a[0], &c, 1) != 1 || c == 'q')
                _exit(0);
            if (write(b[1], &c, 1) != 1)
                _exit(1);
        }
    }
    char c = 'x';
    uint64_t rounds = 0, s0 = switches(), t0 = tsc(), ms;
    do {
        for (int i = 0; i < 256; i++) {
            if (write(a[1], &c, 1) != 1 || read(b[0], &c, 1) != 1) {
                perror("bench: ping-pong");
                return 1;
            }
        }
        rounds += 256;
    } while ((ms = tsc() - t0) < run_cyc);
    uint64_t sw = switches() - s0;
    c = 'q';
    write(a[1], &c, 1);
    waitpid(pid, NULL, 0);
    /* Two switches per round trip on one CPU (more if other tasks run). */
    printf("AURORA_BENCH name=ctxsw rounds=%llu cyc=%llu kernel_switches=%llu\n", (unsigned long long)rounds,
           (unsigned long long)ms, (unsigned long long)sw);
    return 0;
}

static int bench_yield(void)
{
    int r[2];
    if (pipe(r)) {
        perror("bench: pipe");
        return 1;
    }
    uint64_t s0 = switches(), t0 = tsc();
    pid_t pid = fork();
    uint64_t n = 0;
    while (tsc() - t0 < run_cyc) {
        for (int i = 0; i < 64; i++)
            sched_yield();
        n += 64;
    }
    if (pid == 0) {
        write(r[1], &n, sizeof n);
        _exit(0);
    }
    uint64_t ms = tsc() - t0, nc = 0;
    read(r[0], &nc, sizeof nc);
    waitpid(pid, NULL, 0);
    uint64_t sw = switches() - s0;
    printf("AURORA_BENCH name=yield yields=%llu cyc=%llu kernel_switches=%llu\n", (unsigned long long)(n + nc),
           (unsigned long long)ms, (unsigned long long)sw);
    return 0;
}

static int bench_file(const char *dir, int count, size_t size)
{
    char path[128];
    if (size > sizeof buf)
        size = sizeof buf;
    for (size_t i = 0; i < size; i++)
        buf[i] = (uint8_t)(i * 13 + (i >> 9));
    uint32_t want = crc32_update(0, buf, size);
    uint64_t t0 = tsc();
    for (int i = 0; i < count; i++) {
        snprintf(path, sizeof path, "%s/bench%03d.dat", dir, i);
        int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
        if (fd < 0 || write(fd, buf, size) != (ssize_t)size || fsync(fd) || close(fd)) {
            printf("bench: write %s: %s\n", path, strerror(errno));
            return 1;
        }
    }
    uint64_t wms = tsc() - t0;
    /* Pass 0 checks the contents (untimed); then whole passes over all
     * files are timed until run_cyc has passed. */
    int bad = 0;
    uint64_t rms = 0, rbytes = 0;
    for (int pass = 0; pass == 0 || rms < run_cyc; pass++) {
        t0 = tsc();
        for (int i = 0; i < count; i++) {
            snprintf(path, sizeof path, "%s/bench%03d.dat", dir, i);
            int fd = open(path, O_RDONLY);
            size_t got = 0;
            ssize_t r;
            while (fd >= 0 && got < size && (r = read(fd, rbuf + got, size - got)) > 0)
                got += (size_t)r;
            if (fd < 0 || got != size) {
                printf("bench: read %s: %s\n", path, strerror(errno));
                return 1;
            }
            close(fd);
            if (pass == 0)
                bad += crc32_update(0, rbuf, size) != want;
        }
        if (pass > 0) {
            rms += tsc() - t0;
            rbytes += (uint64_t)count * size;
        }
    }
    for (int i = 0; i < count; i++) {
        snprintf(path, sizeof path, "%s/bench%03d.dat", dir, i);
        unlink(path);
    }
    sync();
    uint64_t total = (uint64_t)count * size;
    printf("AURORA_BENCH name=file files=%d size=%zu bytes=%llu write_cyc=%llu read_cyc=%llu read_bytes=%llu "
           "bad=%d\n", count, size, (unsigned long long)total, (unsigned long long)wms, (unsigned long long)rms,
           (unsigned long long)rbytes, bad);
    return bad != 0;
}

static int tcp_connect(const char *ip_s, const char *port_s)
{
    uint32_t ip;
    if (!aurora_parse_ipv4(ip_s, &ip)) {
        printf("bench: bad address\n");
        return -1;
    }
    int s = aurora_socket(AURORA_SOCK_TCP);
    if (s < 0 || aurora_connect(s, ip, (uint16_t)atol(port_s), 10000)) {
        printf("bench: connect: %s\n", strerror(errno));
        return -1;
    }
    return s;
}

static int bench_tcp(const char *ip, const char *port, uint64_t bytes)
{
    for (size_t i = 0; i < sizeof buf; i++)
        buf[i] = (uint8_t)(i * 7 + (i >> 8));
    int s = tcp_connect(ip, port);
    if (s < 0)
        return 1;
    uint64_t t0 = tsc(), sent = 0;
    while (sent < bytes) {
        size_t chunk = bytes - sent < 16384 ? (size_t)(bytes - sent) : 16384;
        long w = aurora_send(s, buf + (sent % 32768), chunk);
        if (w <= 0) {
            printf("bench: send after %llu bytes: %s\n", (unsigned long long)sent, strerror(errno));
            return 1;
        }
        sent += (uint64_t)w;
    }
    char ok[2];
    long r = aurora_recv(s, ok, 2, 60000);
    uint64_t ms = tsc() - t0;
    close(s);
    if (r != 2 || ok[0] != 'O' || ok[1] != 'K') {
        printf("bench: no OK from the sink\n");
        return 1;
    }
    printf("AURORA_BENCH name=tcp_send bytes=%llu cyc=%llu\n", (unsigned long long)bytes, (unsigned long long)ms);
    return 0;
}

static int bench_tcprecv(const char *ip, const char *port, uint64_t bytes)
{
    int s = tcp_connect(ip, port);
    if (s < 0)
        return 1;
    uint64_t t0 = tsc(), got = 0;
    uint32_t crc = 0;
    if (aurora_send(s, "G", 1) != 1)
        return 1;
    while (got < bytes) {
        long r = aurora_recv(s, rbuf, sizeof rbuf, 30000);
        if (r <= 0) {
            printf("bench: receive after %llu bytes: %s\n", (unsigned long long)got, r ? strerror(errno) : "closed");
            return 1;
        }
        crc = crc32_update(crc, rbuf, (size_t)r);
        got += (uint64_t)r;
    }
    uint64_t ms = tsc() - t0;
    close(s);
    printf("AURORA_BENCH name=tcp_recv bytes=%llu cyc=%llu crc=%08x\n", (unsigned long long)got,
           (unsigned long long)ms, (unsigned)crc);
    return 0;
}

static bool running(const char *name)
{
    static struct aurora_procs p;
    if (aurora_proclist(&p))
        return false;
    for (uint32_t i = 0; i < p.n; i++)
        if (p.p[i].state == 1 && strcmp(p.p[i].name, name) == 0)
            return true;
    return false;
}

static int settle(bool net)
{
    uint64_t t0 = now_ms();
    /* Since 1.3 an image without accounts (release) opens the first-account
     * screen (the login app) instead of Welcome: either means the desktop is
     * up. Waiting out the 120 s for a Welcome that never comes left the
     * measurement at the mercy of the guest clock, which runs slow under
     * host load (network2 tcp-throughput timed out at 300 s). */
    while (!running("welcome") && !running("login") && now_ms() - t0 < 120000)
        usleep(100000);
    struct aurora_netinfo ni;
    while (net && now_ms() - t0 < 120000 && !(aurora_netinfo(&ni) == 0 && ni.configured))
        usleep(100000);
    sleep(3); /* let the first frames and the Welcome window finish */
    printf("AURORA_BENCH name=settle ms=%llu welcome=%d login=%d net=%d\n", (unsigned long long)(now_ms() - t0),
           running("welcome"), running("login"), net ? (aurora_netinfo(&ni) == 0 && ni.configured) : -1);
    return 0;
}

static int signal_display(int sig)
{
    static struct aurora_procs p;
    if (aurora_proclist(&p))
        return 1;
    for (uint32_t i = 0; i < p.n; i++)
        if (p.p[i].state == 1 && strcmp(p.p[i].name, "display") == 0) {
            if (kill(p.p[i].pid, sig))
                break;
            printf("AURORA_BENCH name=%s pid=%d\n", sig == SIGUSR2 ? "frames" : "framedump", (int)p.p[i].pid);
            return 0;
        }
    printf("bench: display server not found\n");
    return 1;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *c = argc > 1 ? argv[1] : "";
    if (!strcmp(c, "settle"))
        return settle(argc > 2);
    uint64_t m0 = now_ms(), t0 = tsc();
    while (now_ms() < m0 + 200)
        ;
    run_cyc = (tsc() - t0) * 5;
    if (!strcmp(c, "tscmark"))
        return tscmark(argc > 2 ? argv[2] : "x");
    if (!strcmp(c, "calib"))
        return calib();
    if (!strcmp(c, "syscall"))
        return bench_syscall();
    if (!strcmp(c, "ctxsw"))
        return bench_ctxsw();
    if (!strcmp(c, "yield"))
        return bench_yield();
    if (!strcmp(c, "file") && argc > 2)
        return bench_file(argv[2], argc > 3 ? atoi(argv[3]) : 32, argc > 4 ? (size_t)atol(argv[4]) : 65536);
    if (!strcmp(c, "tcp") && argc > 4)
        return bench_tcp(argv[2], argv[3], (uint64_t)atoll(argv[4]));
    if (!strcmp(c, "tcprecv") && argc > 4)
        return bench_tcprecv(argv[2], argv[3], (uint64_t)atoll(argv[4]));
    if (!strcmp(c, "frames"))
        return signal_display(SIGUSR2);
    if (!strcmp(c, "framedump"))
        return signal_display(SIGUSR1);
    fprintf(stderr, "usage: bench settle [net]|calib|tscmark TAG|syscall|ctxsw|yield|file DIR [N] [SIZE]|tcp IP PORT BYTES|"
                    "tcprecv IP PORT BYTES|frames|framedump\n");
    return 2;
}
