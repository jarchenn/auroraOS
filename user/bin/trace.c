/* trace: records and shows kernel trace events (1.8).
 *
 *   trace record [-c CATS] [-o OUT] [-t SECONDS] [-d MS] [-- COMMAND ARGS...]
 *       Starts the tracepoints in CATS (comma list of sched, syscall, irq,
 *       fault, block, net, user, or all; default sched,user), drains every
 *       CPU's ring every few milliseconds into OUT (a file or a raw disk
 *       such as /dev/disk/nvme0; default /home/trace.dat) while COMMAND
 *       runs (or for SECONDS), then stops and prints the counters. -d sets
 *       the drain interval (default 2 ms; a long one provokes ring overflow).
 *   trace view [-n N] [FILE]    summary per CPU and type, then N records
 *   trace bench [ITERATIONS]    cost of a tracepoint (TSC cycles), disabled and enabled
 *
 * Exit status 0 on success; `record` exits 3 if any record was lost. */
#include <aurora.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "obsfile.h"

static const char *type_name(unsigned t)
{
    static const char *n[] = { "?", "sched_switch", "sched_wake", "sys_enter", "sys_exit", "irq_enter",
                               "irq_exit", "page_fault", "block_io", "net_rx", "net_tx", "user_mark", "bench" };
    return t < sizeof n / sizeof n[0] ? n[t] : "?";
}

static uint32_t parse_cats(const char *s)
{
    static const struct { const char *name; uint32_t bit; } c[] = {
        { "sched", AURORA_TRC_SCHED }, { "syscall", AURORA_TRC_SYSCALL }, { "irq", AURORA_TRC_IRQ },
        { "fault", AURORA_TRC_FAULT }, { "block", AURORA_TRC_BLOCK }, { "net", AURORA_TRC_NET },
        { "user", AURORA_TRC_USER }, { "all", AURORA_TRC_ALL & ~AURORA_TRC_TEST },
    };
    uint32_t m = 0;
    char buf[128];
    snprintf(buf, sizeof buf, "%s", s);
    for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
        unsigned i;
        for (i = 0; i < sizeof c / sizeof c[0]; i++)
            if (!strcmp(tok, c[i].name)) {
                m |= c[i].bit;
                break;
            }
        if (i == sizeof c / sizeof c[0]) {
            fprintf(stderr, "trace: unknown category '%s'\n", tok);
            exit(2);
        }
    }
    return m;
}

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static struct aurora_trace_rec recs[512];
static struct obs_writer w;

static uint64_t drain_all(unsigned ncpus)
{
    uint64_t total = 0;
    for (unsigned c = 0; c < ncpus; c++) {
        for (;;) {
            long n = aurora_trace(AURORA_TRACE_READ, c, recs, sizeof recs);
            if (n <= 0)
                break;
            obs_put(&w, recs, (size_t)n);
            total += (uint64_t)n / sizeof recs[0];
            if ((size_t)n < sizeof recs)
                break;
        }
    }
    return total;
}

static int cmd_record(int argc, char **argv)
{
    const char *out = "/home/trace.dat";
    uint32_t mask = AURORA_TRC_SCHED | AURORA_TRC_USER;
    long secs = 0, drain_ms = 2;
    int i = 0;
    for (; i < argc; i++) {
        if (!strcmp(argv[i], "-d") && i + 1 < argc)
            drain_ms = atol(argv[++i]);
        else if (!strcmp(argv[i], "-c") && i + 1 < argc)
            mask = parse_cats(argv[++i]);
        else if (!strcmp(argv[i], "-o") && i + 1 < argc)
            out = argv[++i];
        else if (!strcmp(argv[i], "-t") && i + 1 < argc)
            secs = atol(argv[++i]);
        else if (!strcmp(argv[i], "--")) {
            i++;
            break;
        } else {
            fprintf(stderr, "trace record: bad argument '%s'\n", argv[i]);
            return 2;
        }
    }
    char **cmd = i < argc ? argv + i : NULL;
    if (!cmd && !secs)
        secs = 5;
    w.fd = open(out, O_RDWR | O_CREAT, 0644);
    if (w.fd < 0) {
        fprintf(stderr, "trace: cannot open %s: %s\n", out, strerror(errno));
        return 1;
    }
    w.off = 512;
    struct aurora_trace_stats st;
    if (aurora_trace(AURORA_TRACE_STATS, 0, &st, sizeof st) < 0) {
        fprintf(stderr, "trace: %s\n", strerror(errno));
        return 1;
    }
    unsigned ncpus = st.ncpus ? st.ncpus : 1;
    if (aurora_trace(AURORA_TRACE_START, mask, NULL, 0) < 0) {
        fprintf(stderr, "trace: start: %s\n", strerror(errno));
        return 1;
    }
    uint64_t t0 = now_ms();
    pid_t child = -1;
    int status = 0;
    if (cmd) {
        child = fork();
        if (child == 0) {
            execv(cmd[0], cmd);
            fprintf(stderr, "trace: cannot run %s: %s\n", cmd[0], strerror(errno));
            _exit(127);
        }
    }
    uint64_t got = 0;
    struct timespec nap = { drain_ms / 1000, (drain_ms % 1000) * 1000 * 1000 };
    for (;;) {
        got += drain_all(ncpus);
        if (child > 0 && waitpid(child, &status, WNOHANG) == child)
            break;
        if (!cmd && now_ms() - t0 >= (uint64_t)secs * 1000)
            break;
        nanosleep(&nap, NULL);
    }
    uint64_t dur = now_ms() - t0;
    aurora_trace(AURORA_TRACE_STOP, 0, NULL, 0);
    got += drain_all(ncpus);
    obs_flush(&w, 1);
    aurora_trace(AURORA_TRACE_STATS, 0, &st, sizeof st);
    struct obs_header h;
    memset(&h, 0, sizeof h);
    memcpy(h.magic, OBS_TRACE_MAGIC, 8);
    h.version = 1;
    h.rec_size = sizeof(struct aurora_trace_rec);
    h.nrec = got;
    h.tsc_hz = st.tsc_hz;
    h.ncpus = ncpus;
    h.param = mask;
    h.duration_ms = dur;
    uint64_t written = 0, lost = 0;
    for (int c = 0; c < 16; c++) {
        h.written[c] = st.written[c];
        h.lost[c] = st.lost[c];
        h.read[c] = st.read[c];
        written += st.written[c];
        lost += st.lost[c];
    }
    if (obs_write_header(w.fd, &h) || w.err) {
        fprintf(stderr, "trace: writing %s failed\n", out);
        return 1;
    }
    close(w.fd);
    printf("trace: %llu records in %llu ms on %u CPUs (written %llu, lost %llu) -> %s\n",
           (unsigned long long)got, (unsigned long long)dur, ncpus, (unsigned long long)written,
           (unsigned long long)lost, out);
    for (unsigned c = 0; c < ncpus; c++)
        printf("trace: cpu %u written %llu lost %llu read %llu\n", c, (unsigned long long)st.written[c],
               (unsigned long long)st.lost[c], (unsigned long long)st.read[c]);
    if (child > 0 && WIFEXITED(status) && WEXITSTATUS(status))
        printf("trace: command exited with status %d\n", WEXITSTATUS(status));
    return lost ? 3 : 0;
}

static int cmd_view(int argc, char **argv)
{
    const char *path = "/home/trace.dat";
    long show = 20;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "-n") && i + 1 < argc)
            show = atol(argv[++i]);
        else
            path = argv[i];
    }
    static struct obs_reader r;
    struct obs_header h;
    if (obs_open_read(&r, path, &h) || memcmp(h.magic, OBS_TRACE_MAGIC, 8) ||
        h.rec_size != sizeof(struct aurora_trace_rec)) {
        fprintf(stderr, "trace: %s is not a trace file\n", path);
        return 1;
    }
    uint64_t per_type[16] = { 0 }, per_cpu[16] = { 0 }, lost = 0;
    uint64_t first = 0, last = 0;
    for (int c = 0; c < 16; c++)
        lost += h.lost[c];
    printf("trace view: %s: %llu records, %u CPUs, %llu ms, categories %#x, %llu lost\n", path,
           (unsigned long long)h.nrec, h.ncpus, (unsigned long long)h.duration_ms, h.param,
           (unsigned long long)lost);
    for (uint64_t i = 0; i < h.nrec; i++) {
        struct aurora_trace_rec rec;
        if (obs_get(&r, &rec, sizeof rec)) {
            fprintf(stderr, "trace: file ends after %llu records\n", (unsigned long long)i);
            return 1;
        }
        per_type[rec.type < 16 ? rec.type : 0]++;
        per_cpu[rec.cpu < 16 ? rec.cpu : 15]++;
        if (!first || rec.tsc < first)
            first = rec.tsc;
        if (rec.tsc > last)
            last = rec.tsc;
        if ((long)i < show) {
            double us = h.tsc_hz ? (double)(rec.tsc - first) * 1e6 / (double)h.tsc_hz : 0;
            if (rec.type == AURORA_TR_SCHED_SWITCH) {
                char name[9] = { 0 };
                memcpy(name, &rec.b, 8);
                printf("  %12.1f us cpu%u %-12s %u -> %u (%s, pid %u)\n", us, rec.cpu, type_name(rec.type),
                       (unsigned)(rec.a & 0xFFFFFFFF), (unsigned)(rec.a >> 32), name, rec.pid);
            } else {
                printf("  %12.1f us cpu%u %-12s pid %u a=%#llx b=%#llx\n", us, rec.cpu, type_name(rec.type),
                       rec.pid, (unsigned long long)rec.a, (unsigned long long)rec.b);
            }
        }
    }
    for (unsigned t = 1; t < 16; t++)
        if (per_type[t])
            printf("trace view: type %-12s %llu\n", type_name(t), (unsigned long long)per_type[t]);
    for (unsigned c = 0; c < h.ncpus && c < 16; c++)
        printf("trace view: cpu %u: %llu records (written %llu, lost %llu)\n", c, (unsigned long long)per_cpu[c],
               (unsigned long long)h.written[c], (unsigned long long)h.lost[c]);
    if (h.tsc_hz)
        printf("trace view: span %.1f ms\n", (double)(last - first) * 1000.0 / (double)h.tsc_hz);
    return 0;
}

static int cmd_bench(int argc, char **argv)
{
    uint64_t iters = argc > 0 ? strtoull(argv[0], NULL, 0) : 1000000;
    struct aurora_trace_bench b;
    struct aurora_trace_stats st;
    if (aurora_trace(AURORA_TRACE_BENCH, iters, &b, sizeof b) < 0 ||
        aurora_trace(AURORA_TRACE_STATS, 0, &st, sizeof st) < 0) {
        fprintf(stderr, "trace bench: %s\n", strerror(errno));
        return 1;
    }
    double e = (double)b.cycles_empty / (double)b.iterations;
    double d = (double)b.cycles_disabled / (double)b.iterations;
    double en = (double)b.cycles_enabled / (double)b.iterations_enabled;
    printf("TRACEBENCH iterations=%llu empty=%.2f disabled=%.2f enabled=%.2f cycles/iter "
           "disabled_overhead=%.2f enabled_overhead=%.2f tsc_khz=%llu\n",
           (unsigned long long)b.iterations, e, d, en, d - e, en - e, (unsigned long long)(st.tsc_hz / 1000));
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 2) {
        fprintf(stderr, "usage: trace record|view|bench ...\n");
        return 2;
    }
    if (!strcmp(argv[1], "record"))
        return cmd_record(argc - 2, argv + 2);
    if (!strcmp(argv[1], "view"))
        return cmd_view(argc - 2, argv + 2);
    if (!strcmp(argv[1], "bench"))
        return cmd_bench(argc - 2, argv + 2);
    fprintf(stderr, "trace: unknown command %s\n", argv[1]);
    return 2;
}
