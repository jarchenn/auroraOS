/* 0.9d: per-thread kernel coverage (see core/kcov.h). This file is never
 * compiled with coverage instrumentation (tools/build.py), so the hook
 * cannot recurse into itself. */
#include "core/kcov.h"
#include "core/sched.h"
#include "core/process.h"
#include "arch/percpu.h"
#include "kalloc.h"
#include "lib.h"

#define KCOV_MAX 65536u

struct kcov {
    uint64_t *pcs;
    uint32_t cap, n;
    bool enabled;
};
/* Indexed by the task's slot in the scheduler table (struct task stays
 * unchanged); tasks are identified by id to catch slot reuse. */
static struct kcov cov[MAX_TASKS];
static int cov_owner[MAX_TASKS];
static volatile bool in_syscall[MAX_CPUS];

#ifdef AURORA_KCOV
bool kcov_available(void) { return true; }

static struct kcov *mine(void)
{
    struct task *t = this_cpu()->current;
    if (!t || t->slot < 0 || t->slot >= MAX_TASKS || cov_owner[t->slot] != t->id + 1)
        return NULL;
    return &cov[t->slot];
}

void __sanitizer_cov_trace_pc(void);
void __sanitizer_cov_trace_pc(void)
{
    if (!in_syscall[this_cpu()->index])
        return;
    struct kcov *k = mine();
    if (!k || !k->enabled || k->n >= k->cap)
        return;
    k->pcs[k->n++] = (uint64_t)(uintptr_t)__builtin_return_address(0);
}
#else
bool kcov_available(void) { return false; }
static struct kcov *mine(void) { return NULL; }
#endif

void kcov_syscall_enter(void) { in_syscall[this_cpu()->index] = true; }
void kcov_syscall_exit(void) { in_syscall[this_cpu()->index] = false; }

void kcov_task_exit(struct task *t)
{
    if (!t || t->slot < 0 || t->slot >= MAX_TASKS || cov_owner[t->slot] != t->id + 1)
        return;
    if (cov[t->slot].pcs)
        kfree(cov[t->slot].pcs);
    memset(&cov[t->slot], 0, sizeof cov[t->id]);
    cov_owner[t->slot] = 0;
}

long sys_kcov(struct process *p, uint64_t op, uint64_t arg, uint64_t out)
{
    if (op == AURORA_KCOV_AVAILABLE)
        return kcov_available();
    if (!kcov_available())
        return AE_NOSYS;
    struct task *t = sched_current();
    if (t->slot < 0 || t->slot >= MAX_TASKS)
        return AE_INVAL;
    struct kcov *k = &cov[t->slot];
    switch (op) {
    case AURORA_KCOV_ENABLE: {
        if (arg == 0 || arg > KCOV_MAX)
            return AE_INVAL;
        if (cov_owner[t->slot] != t->id + 1) {
            if (k->pcs)
                kfree(k->pcs); /* left by an earlier task in this slot */
            memset(k, 0, sizeof *k);
            cov_owner[t->slot] = t->id + 1;
        }
        if (!k->pcs || k->cap != arg) {
            if (k->pcs)
                kfree(k->pcs);
            k->pcs = kmalloc(arg * sizeof(uint64_t));
            if (!k->pcs) {
                k->cap = 0;
                return AE_NOMEM;
            }
            k->cap = (uint32_t)arg;
        }
        k->n = 0;
        k->enabled = true;
        return 0;
    }
    case AURORA_KCOV_DISABLE:
        if (mine())
            k->enabled = false;
        return 0;
    case AURORA_KCOV_READ: {
        if (!mine() || !k->pcs)
            return AE_INVAL;
        bool was = k->enabled;
        k->enabled = false; /* do not record the copy itself */
        uint64_t n = MIN((uint64_t)k->n, arg);
        long r = n ? copy_to_user(p, out, k->pcs, n * sizeof(uint64_t)) : 0;
        k->n = 0;
        k->enabled = was;
        return r ? r : (long)n;
    }
    default:
        return AE_INVAL;
    }
}
