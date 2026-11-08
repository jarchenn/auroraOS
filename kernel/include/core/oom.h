#ifndef AURORA_OOM_H
#define AURORA_OOM_H
#include "types.h"

/* 0.9h out-of-memory killer. When a user page cannot be allocated, the
 * process with the most resident pages (never init, pid 1) is logged and
 * sent SIGKILL instead of the kernel panicking. Callers hold the BKL. */
struct process;
/* Picks and kills a victim; returns its pid, or 0 if none could be found. */
int oom_kill(const char *why);
struct aurora_oom_stats;
void oom_stats(struct aurora_oom_stats *out);

#endif
