#ifndef AURORA_SERVER_PERF_H
#define AURORA_SERVER_PERF_H
#include <stdbool.h>
#include <stdint.h>

/* 1.0g frame-time statistics (all builds; two TSC reads per frame).
 *   SIGUSR1: print the frames since the last report, then start over.
 *   SIGUSR2: damage the whole screen for PERF_FULL_FRAMES frames in a row,
 *            then print those frames.
 * Reports go to stdout (the serial console) as one line:
 *   AURORA_FRAMESTATS kind=K frames=N median_cyc=.. p10_cyc=.. p90_cyc=..
 *   min_cyc=.. max_cyc=.. mean_px=.. tsc=.. ms=..
 * Cycles are TSC ticks spent in compositor_frame() (compose the damaged
 * rectangles, copy them to the presented buffer, cursor, present ioctl).
 * `bench frames` (user/bin/bench.c) sends the signals and prints the TSC
 * rate, so tools/perf_test.py can convert to microseconds. */
#define PERF_FULL_FRAMES 120

void perf_init(void);
uint64_t perf_tsc(void);
void perf_frame(uint64_t cycles, uint64_t px);
/* True while a full-screen run wants frames (keeps the loop's poll short
 * and makes the loop damage the screen before each frame). */
bool perf_busy(void);
/* Handles pending signals; call once per loop iteration. */
void perf_poll(uint64_t now_ms);

#endif
