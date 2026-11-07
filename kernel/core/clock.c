/* 0.9f: wall clock kept separate from the monotonic clock. CLOCK_MONOTONIC
 * is time_ms() (PIT ticks, never adjusted). CLOCK_REALTIME is an offset
 * from it, initialised from the RTC at boot and stepped by root through
 * clock_settime (the SNTP service, user/bin/sntp.c). A step never changes
 * the monotonic clock. */
#include "core/clock.h"
#include "core/time.h"
#include "core/log.h"

static int64_t wall_offset_ms; /* wall = monotonic + offset */
static uint64_t steps;

void clock_init_wall(int64_t epoch_seconds) { wall_offset_ms = epoch_seconds * 1000 - (int64_t)time_ms(); }

int64_t clock_wall_ms(void) { return (int64_t)time_ms() + __atomic_load_n(&wall_offset_ms, __ATOMIC_RELAXED); }

void clock_set_wall_ms(int64_t ms)
{
    int64_t old = clock_wall_ms();
    __atomic_store_n(&wall_offset_ms, ms - (int64_t)time_ms(), __ATOMIC_RELAXED);
    steps++;
    klog("clock: wall clock stepped by %lld ms", (long long)(ms - old));
}

uint64_t clock_wall_steps(void) { return steps; }
