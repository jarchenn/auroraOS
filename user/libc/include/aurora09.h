#ifndef AURORA09_H
#define AURORA09_H
/* 0.9 system calls (hardening) for user programs: raw wrappers returning
 * the kernel result (a value, or -errno). */
#include <stdint.h>
#include <stddef.h>
#include <aurora_abi.h>

static inline long aurora_sys3(long n, long a, long b, long c)
{
    long r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c) : "memory");
    return r;
}

static inline long aurora_getrandom(void *buf, size_t len, unsigned flags)
{
    return aurora_sys3(SYS_GETRANDOM_EX, (long)buf, (long)len, (long)flags);
}
static inline long aurora_kcov(long op, long arg, void *out) { return aurora_sys3(SYS_KCOV, op, arg, (long)out); }
static inline long aurora_getrlimit(int res, struct aurora_rlimit *l) { return aurora_sys3(SYS_GETRLIMIT, res, (long)l, 0); }
static inline long aurora_setrlimit(int res, const struct aurora_rlimit *l)
{
    return aurora_sys3(SYS_SETRLIMIT, res, (long)l, 0);
}
static inline long aurora_clock_settime(int clock, const struct aurora_timespec *ts)
{
    return aurora_sys3(SYS_CLOCK_SETTIME, clock, (long)ts, 0);
}
static inline long aurora_harden(long op, long arg, void *out) { return aurora_sys3(SYS_HARDEN, op, arg, (long)out); }

#endif
