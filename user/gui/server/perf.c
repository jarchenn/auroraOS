/* 1.0g: compositor frame-time statistics (see perf.h). */
#include "perf.h"
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SAMPLES 1024

static volatile sig_atomic_t want_dump, want_full;
static uint64_t cyc[MAX_SAMPLES], pxs[MAX_SAMPLES], sorted[MAX_SAMPLES];
static unsigned nsamples;
static uint64_t nframes;
static int full_left;
static uint64_t last_ms;

uint64_t perf_tsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static void on_usr1(int sig) { (void)sig; want_dump = 1; }
static void on_usr2(int sig) { (void)sig; want_full = 1; }

void perf_init(void)
{
    /* Touch the sample arrays now (D-INT-1): left to demand paging they
     * took one more page every 512 frames for the first 1024 frames
     * (a frame a second at idle, for the menu-bar clock), so the display
     * server's footprint crept up for 17 minutes after every boot. */
    memset(cyc, 0, sizeof cyc);
    memset(pxs, 0, sizeof pxs);
    memset(sorted, 0, sizeof sorted);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_flags = SA_RESTART; /* never turn a client read into EINTR */
    sa.sa_handler = on_usr1;
    sigaction(SIGUSR1, &sa, NULL);
    sa.sa_handler = on_usr2;
    sigaction(SIGUSR2, &sa, NULL);
}

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static void report(const char *kind)
{
    unsigned n = nsamples < MAX_SAMPLES ? nsamples : MAX_SAMPLES;
    uint64_t px = 0;
    memcpy(sorted, cyc, n * sizeof sorted[0]);
    for (unsigned i = 0; i < n; i++)
        px += pxs[i];
    qsort(sorted, n, sizeof sorted[0], cmp_u64);
#define AT(q) (n ? sorted[(n - 1) * (q) / 100] : 0)
    printf("AURORA_FRAMESTATS kind=%s frames=%llu median_cyc=%llu p10_cyc=%llu p90_cyc=%llu min_cyc=%llu "
           "max_cyc=%llu mean_px=%llu tsc=%llu ms=%llu\n",
           kind, (unsigned long long)nframes, (unsigned long long)AT(50), (unsigned long long)AT(10),
           (unsigned long long)AT(90), (unsigned long long)AT(0), (unsigned long long)AT(100),
           (unsigned long long)(n ? px / n : 0), (unsigned long long)perf_tsc(), (unsigned long long)last_ms);
#undef AT
    fflush(stdout);
    nsamples = 0;
    nframes = 0;
}

void perf_frame(uint64_t cycles, uint64_t px)
{
    if (nsamples < MAX_SAMPLES) {
        cyc[nsamples] = cycles;
        pxs[nsamples] = px;
        nsamples++;
    }
    nframes++;
    if (full_left > 0 && --full_left == 0)
        report("full");
}

bool perf_busy(void) { return full_left > 0; }

void perf_poll(uint64_t now_ms)
{
    last_ms = now_ms;
    if (want_dump) {
        want_dump = 0;
        if (!full_left)
            report("sample");
    }
    if (want_full) {
        want_full = 0;
        nsamples = 0;
        nframes = 0;
        full_left = PERF_FULL_FRAMES;
    }
}
