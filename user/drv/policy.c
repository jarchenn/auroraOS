/* 2.0c: supervisor restart policy (policy.h). */
#include "policy.h"
#include <string.h>

const struct drv_policy drv_policy_default = {
    .max_crashes = 5,
    .window_ms = 60000,
    .backoff_min_ms = 50,
    .backoff_max_ms = 2000,
    .stable_ms = 10000,
};

void drv_track_init(struct drv_track *t) { memset(t, 0, sizeof *t); }

void drv_track_started(struct drv_track *t, uint64_t now_ms)
{
    t->started_ms = now_ms;
    t->starts++;
}

int64_t drv_track_exited(const struct drv_policy *p, struct drv_track *t, uint64_t now_ms)
{
    if (t->gave_up)
        return -1;
    t->crashes++;
    if (now_ms - t->started_ms >= p->stable_ms)
        t->backoff_ms = 0; /* it had been running fine: start again quickly */
    /* Crashes inside the window, this one included. */
    if (t->nexits == DRV_POLICY_HISTORY) {
        memmove(t->exits, t->exits + 1, sizeof t->exits[0] * (DRV_POLICY_HISTORY - 1));
        t->nexits--;
    }
    t->exits[t->nexits++] = now_ms;
    int recent = 0;
    for (int i = 0; i < t->nexits; i++)
        recent += now_ms - t->exits[i] < p->window_ms;
    if (recent >= p->max_crashes) {
        t->gave_up = true;
        return -1;
    }
    uint32_t d = t->backoff_ms ? t->backoff_ms * 2 : p->backoff_min_ms;
    if (d > p->backoff_max_ms)
        d = p->backoff_max_ms;
    t->backoff_ms = d;
    return d;
}
