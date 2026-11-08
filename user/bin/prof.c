/* prof: the 1.8 sampling profiler.
 *
 *   prof record [-r HZ] [-t SECONDS] [-o OUT] [-- COMMAND ARGS...]
 *       NMI sampling on every CPU (default 1000 Hz, 5 s or while COMMAND
 *       runs) into OUT (file or raw disk; default /home/prof.dat).
 *   prof view [-n N] [FILE]
 *       samples per process (kernel/user/idle) and the N most frequent
 *       addresses of each. Addresses are symbolized on the host by
 *       tools/aurora_prof.py from kernel.elf and the program ELF files. */
#include <aurora.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "obsfile.h"

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static struct aurora_prof_sample buf[256];
static struct obs_writer w;

static uint64_t drain(unsigned ncpus)
{
    uint64_t n = 0;
    for (unsigned c = 0; c < ncpus; c++)
        for (;;) {
            long r = aurora_prof(AURORA_PROF_READ, c, buf, sizeof buf);
            if (r <= 0)
                break;
            obs_put(&w, buf, (size_t)r);
            n += (uint64_t)r / sizeof buf[0];
            if ((size_t)r < sizeof buf)
                break;
        }
    return n;
}

static int cmd_record(int argc, char **argv)
{
    const char *out = "/home/prof.dat";
    long hz = 1000, secs = 0;
    int i = 0;
    for (; i < argc; i++) {
        if (!strcmp(argv[i], "-r") && i + 1 < argc)
            hz = atol(argv[++i]);
        else if (!strcmp(argv[i], "-t") && i + 1 < argc)
            secs = atol(argv[++i]);
        else if (!strcmp(argv[i], "-o") && i + 1 < argc)
            out = argv[++i];
        else if (!strcmp(argv[i], "--")) {
            i++;
            break;
        } else {
            fprintf(stderr, "prof record: bad argument '%s'\n", argv[i]);
            return 2;
        }
    }
    char **cmd = i < argc ? argv + i : NULL;
    if (!cmd && !secs)
        secs = 5;
    struct aurora_cpus cpus;
    unsigned ncpus = aurora_cpuinfo(&cpus) == 0 && cpus.n ? cpus.n : 16;
    w.fd = open(out, O_RDWR | O_CREAT, 0644);
    if (w.fd < 0) {
        fprintf(stderr, "prof: cannot open %s: %s\n", out, strerror(errno));
        return 1;
    }
    w.off = 512;
    if (aurora_prof(AURORA_PROF_START, (uint64_t)hz, NULL, 0) < 0) {
        fprintf(stderr, "prof: start: %s\n", strerror(errno));
        return 1;
    }
    uint64_t t0 = now_ms(), got = 0;
    pid_t child = -1;
    int status = 0;
    if (cmd) {
        child = fork();
        if (child == 0) {
            execv(cmd[0], cmd);
            _exit(127);
        }
    }
    struct timespec nap = { 0, 20 * 1000 * 1000 };
    for (;;) {
        got += drain(ncpus);
        if (child > 0 && waitpid(child, &status, WNOHANG) == child)
            break;
        if (!cmd && now_ms() - t0 >= (uint64_t)secs * 1000)
            break;
        nanosleep(&nap, NULL);
    }
    uint64_t dur = now_ms() - t0;
    aurora_prof(AURORA_PROF_STOP, 0, NULL, 0);
    got += drain(ncpus);
    obs_flush(&w, 1);
    struct aurora_prof_stats st;
    aurora_prof(AURORA_PROF_STATS, 0, &st, sizeof st);
    struct obs_header h;
    memset(&h, 0, sizeof h);
    memcpy(h.magic, OBS_PROF_MAGIC, 8);
    h.version = 1;
    h.rec_size = sizeof(struct aurora_prof_sample);
    h.nrec = got;
    h.ncpus = ncpus;
    h.param = (uint32_t)hz;
    h.duration_ms = dur;
    uint64_t nmis = 0, lost = 0;
    for (int c = 0; c < 16; c++) {
        h.written[c] = st.nmis[c];
        h.lost[c] = st.lost[c];
        h.read[c] = st.samples[c];
        nmis += st.nmis[c];
        lost += st.lost[c];
    }
    if (obs_write_header(w.fd, &h) || w.err) {
        fprintf(stderr, "prof: writing %s failed\n", out);
        return 1;
    }
    close(w.fd);
    for (unsigned c = 0; c < ncpus && c < 16; c++)
        printf("PROFCPU cpu=%u nmis=%llu samples=%llu lost=%llu\n", c, (unsigned long long)st.nmis[c],
               (unsigned long long)st.samples[c], (unsigned long long)st.lost[c]);
    printf("PROF samples=%llu nmis=%llu lost=%llu ms=%llu rate=%ld cpus=%u pmu=%u source=%u pin=%u out=%s\n",
           (unsigned long long)got, (unsigned long long)nmis, (unsigned long long)lost, (unsigned long long)dur, hz,
           ncpus, st.pmu_version, st.source, st.hpet_pin, out);
    return 0;
}

struct bucket { char comm[16]; uint64_t rip; uint64_t n; uint8_t user; };
static struct bucket b[4096];
static int nb;

static int cmp(const void *x, const void *y)
{
    const struct bucket *a = x, *c = y;
    return a->n < c->n ? 1 : a->n > c->n ? -1 : 0;
}

static int cmd_view(int argc, char **argv)
{
    const char *path = "/home/prof.dat";
    long show = 5;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "-n") && i + 1 < argc)
            show = atol(argv[++i]);
        else
            path = argv[i];
    }
    static struct obs_reader r;
    struct obs_header h;
    if (obs_open_read(&r, path, &h) || memcmp(h.magic, OBS_PROF_MAGIC, 8) ||
        h.rec_size != sizeof(struct aurora_prof_sample)) {
        fprintf(stderr, "prof: %s is not a profile\n", path);
        return 1;
    }
    uint64_t kernel = 0, user = 0, idle = 0;
    for (uint64_t i = 0; i < h.nrec; i++) {
        struct aurora_prof_sample s;
        if (obs_get(&r, &s, sizeof s))
            break;
        if (s.idle) {
            idle++;
            continue;
        }
        if (s.user)
            user++;
        else
            kernel++;
        int k;
        for (k = 0; k < nb; k++)
            if (b[k].rip == s.rip && !strncmp(b[k].comm, s.comm, 16))
                break;
        if (k == nb && nb < (int)(sizeof b / sizeof b[0])) {
            memcpy(b[nb].comm, s.comm, 16);
            b[nb].rip = s.rip;
            b[nb].user = s.user;
            b[nb].n = 0;
            nb++;
        }
        if (k < nb)
            b[k].n++;
    }
    qsort(b, (size_t)nb, sizeof b[0], cmp);
    printf("prof view: %s: %llu samples at %u Hz over %llu ms: kernel %llu, user %llu, idle %llu\n", path,
           (unsigned long long)h.nrec, h.param, (unsigned long long)h.duration_ms, (unsigned long long)kernel,
           (unsigned long long)user, (unsigned long long)idle);
    for (int k = 0; k < nb && k < show; k++)
        printf("prof view: %6llu  %-15.15s %s %#llx\n", (unsigned long long)b[k].n, b[k].comm,
               b[k].user ? "user  " : "kernel", (unsigned long long)b[k].rip);
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc >= 2 && !strcmp(argv[1], "record"))
        return cmd_record(argc - 2, argv + 2);
    if (argc >= 2 && !strcmp(argv[1], "view"))
        return cmd_view(argc - 2, argv + 2);
    fprintf(stderr, "usage: prof record|view ...\n");
    return 2;
}
