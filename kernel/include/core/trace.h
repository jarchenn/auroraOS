#ifndef AURORA_TRACE_H
#define AURORA_TRACE_H
#include "types.h"
#include "abi/aurora_abi.h"

/* 1.8 static tracepoints (core/trace.c, docs/observability.md).
 *
 * TRACE(category, type, a, b) costs one load and one predicted-not-taken
 * branch while the category is disabled. Enabled, it reserves a slot in
 * this CPU's ring with a compare-and-swap on the ring head, fills it and
 * publishes it with a release store of the slot's sequence number. Any
 * context except NMI may emit (interrupts nest correctly: an inner record
 * is published before the outer one, and the reader stops at the first
 * unpublished slot). A full ring drops the new record and counts it. */

extern volatile uint32_t g_trace_mask;

void trace_emit(uint32_t type, uint64_t a, uint64_t b);

#define TRACE(cat, type, a, b)                                                           \
    do {                                                                                 \
        if (__builtin_expect(__atomic_load_n(&g_trace_mask, __ATOMIC_RELAXED) & (cat), 0)) \
            trace_emit((type), (uint64_t)(a), (uint64_t)(b));                            \
    } while (0)

struct task;
/* Thread id used in records: the tid, or AURORA_TRACE_KTID + task id. */
uint32_t trace_task_id(const struct task *t);
void trace_sched_switch(const struct task *prev, const struct task *next);

struct process;
long sys_trace(struct process *p, uint64_t op, uint64_t arg, uint64_t buf, uint64_t len);

#endif
