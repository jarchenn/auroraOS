#ifndef AURORA_CLOCK_H
#define AURORA_CLOCK_H
#include "types.h"

/* 0.9f: wall clock (core/clock.c); the monotonic clock is time_ms(). */
void clock_init_wall(int64_t epoch_seconds);
int64_t clock_wall_ms(void);
void clock_set_wall_ms(int64_t ms);
uint64_t clock_wall_steps(void);

#endif
