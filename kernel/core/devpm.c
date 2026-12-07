/* 1.4: driver suspend/resume registry (see core/devpm.h). */
#include "core/devpm.h"
#include "core/log.h"
#include "core/time.h"
#include "lib.h"

#define DEVPM_MAX 16
static const struct devpm_ops *ops[DEVPM_MAX];
static int nops;
static int nsuspended; /* ops[0..nsuspended) are suspended */
static struct {
    uint32_t suspends, resumes, errors;
    uint32_t last_suspend_us, last_resume_us;
} stats[DEVPM_MAX];

bool devpm_register(const struct devpm_ops *o)
{
    if (nops >= DEVPM_MAX)
        return false;
    int i = nops++;
    while (i > 0 && ops[i - 1]->order > o->order) {
        ops[i] = ops[i - 1];
        stats[i] = stats[i - 1];
        i--;
    }
    ops[i] = o;
    memset(&stats[i], 0, sizeof stats[i]);
    klog("devpm: %s registered (order %d)", o->name, o->order);
    return true;
}

int devpm_suspend_all(const char **failed)
{
    nsuspended = 0;
    for (int i = 0; i < nops; i++) {
        uint64_t t0 = time_ms();
        int r = ops[i]->suspend ? ops[i]->suspend() : 0;
        stats[i].last_suspend_us = (uint32_t)((time_ms() - t0) * 1000);
        if (r) {
            stats[i].errors++;
            klog("devpm: %s suspend failed (%d); resuming the %d driver(s) already suspended", ops[i]->name, r,
                 nsuspended);
            if (failed)
                *failed = ops[i]->name;
            devpm_resume_all();
            return r;
        }
        stats[i].suspends++;
        nsuspended = i + 1;
        TEST_EVENT("DEVPM suspend %s", ops[i]->name);
    }
    return 0;
}

int devpm_resume_all(void)
{
    int errors = 0;
    for (int i = nsuspended - 1; i >= 0; i--) {
        uint64_t t0 = time_ms();
        int r = ops[i]->resume ? ops[i]->resume() : 0;
        stats[i].last_resume_us = (uint32_t)((time_ms() - t0) * 1000);
        if (r) {
            errors++;
            stats[i].errors++;
            klog("devpm: %s resume failed (%d); the device is unusable", ops[i]->name, r);
        } else {
            stats[i].resumes++;
        }
        TEST_EVENT("DEVPM resume %s ok=%d", ops[i]->name, r ? 0 : 1);
    }
    nsuspended = 0;
    return errors;
}

size_t devpm_info(char *t, size_t cap)
{
    size_t n = 0;
    for (int i = 0; i < nops && n + 128 < cap; i++)
        n += (size_t)k_snprintf(t + n, cap - n, "devpm name=%s order=%d suspends=%u resumes=%u errors=%u\n",
                                ops[i]->name, ops[i]->order, stats[i].suspends, stats[i].resumes, stats[i].errors);
    return n;
}
