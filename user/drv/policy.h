#ifndef AURORA_DRV_POLICY_H
#define AURORA_DRV_POLICY_H
/* 2.0c: the supervisor's restart policy, portable (host-tested in
 * tests/host/test_drvpolicy.c). A driver that exits is restarted after a
 * back-off that doubles with each crash in a row and resets once a driver
 * has run for `stable_ms`; after `max_crashes` crashes within `window_ms`
 * the supervisor gives up and hands the device back to the in-kernel
 * driver (D-2.0c-5). */
#include <stdbool.h>
#include <stdint.h>

#define DRV_POLICY_HISTORY 16

struct drv_policy {
    int max_crashes;       /* in window_ms, then give up */
    uint32_t window_ms;
    uint32_t backoff_min_ms;
    uint32_t backoff_max_ms;
    uint32_t stable_ms;    /* a run this long resets the back-off */
};

struct drv_track {
    uint64_t exits[DRV_POLICY_HISTORY]; /* recent crash times */
    int nexits;
    uint32_t backoff_ms;
    uint64_t started_ms;
    uint64_t starts, crashes;
    bool gave_up;
};

extern const struct drv_policy drv_policy_default;

void drv_track_init(struct drv_track *t);
void drv_track_started(struct drv_track *t, uint64_t now_ms);
/* The driver exited at now_ms. Returns the delay before the next start in
 * ms, or -1: give up (fall back to the in-kernel driver). */
int64_t drv_track_exited(const struct drv_policy *p, struct drv_track *t, uint64_t now_ms);

#endif
