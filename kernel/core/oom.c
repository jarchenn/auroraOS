/* 0.9h: out-of-memory killer (core/oom.h). */
#include "core/oom.h"
#include "core/process.h"
#include "core/log.h"
#include "memory/physical.h"
#include "abi/aurora_abi.h"
#include "lib.h"

static struct aurora_oom_stats st;

int oom_kill(const char *why)
{
    struct process *victim = NULL;
    uint64_t best = 0;
    for (int i = 0; i < MAX_PROCS; i++) {
        struct process *p = process_at(i);
        if (!p || p->state != PROC_RUNNING || p->exiting || p->pid == 1)
            continue;
        uint64_t rss = mm_resident_pages(&p->mm);
        if (rss > best) {
            best = rss;
            victim = p;
        }
    }
    if (!victim)
        return 0;
    klog("oom: %s: killing pid %d (%s, uid %u) with %llu resident pages; %llu pages free", why, victim->pid,
         victim->name, victim->uid, (unsigned long long)best, (unsigned long long)pmm_state()->free_pages);
    TEST_EVENT("OOM_KILL pid=%d name=%s pages=%llu", victim->pid, victim->name, (unsigned long long)best);
    st.kills++;
    st.last_pid = (uint64_t)victim->pid;
    st.last_pages = best;
    str_copy(st.last_name, victim->name, sizeof st.last_name);
    str_copy(victim->reason, "killed by the out-of-memory killer", sizeof victim->reason);
    signal_send(victim, AURORA_SIGKILL);
    return victim->pid;
}

void oom_stats(struct aurora_oom_stats *out) { *out = st; }
