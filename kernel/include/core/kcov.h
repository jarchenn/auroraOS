#ifndef AURORA_KCOV_H
#define AURORA_KCOV_H
#include "types.h"

/* 0.9d: per-thread kernel coverage for the syscall fuzzer. Fuzz builds
 * (AURORA_KCOV) compile the kernel with -fsanitize-coverage=trace-pc; the
 * hook records the program counters a thread reaches while it is inside a
 * system call with coverage enabled. Other builds report "unavailable". */
struct process;
bool kcov_available(void);
long sys_kcov(struct process *p, uint64_t op, uint64_t arg, uint64_t out);
/* Syscall entry/exit: recording happens only between these. */
void kcov_syscall_enter(void);
void kcov_syscall_exit(void);
/* A task is going away: drop its buffer. */
struct task;
void kcov_task_exit(struct task *t);

#endif
