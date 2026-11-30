/* 2.0c: the driver supervisor's restart policy (user/drv/policy.c):
 * back-off doubling and its cap, giving up after max_crashes inside the
 * window (and staying given up), crashes spread out never giving up, and a
 * stable run resetting the back-off. */
#include "harness.h"
#include "../../user/drv/policy.h"

const char *t_suite = "drvpolicy";

TEST(backoff_doubles_and_caps)
{
    struct drv_policy p = drv_policy_default;
    p.max_crashes = 100;
    struct drv_track t;
    drv_track_init(&t);
    uint64_t now = 1000;
    int64_t want[] = { 50, 100, 200, 400, 800, 1600, 2000, 2000 };
    for (int i = 0; i < 8; i++) {
        drv_track_started(&t, now);
        now += 10;
        CHECK_EQ(drv_track_exited(&p, &t, now), want[i]);
        now += (uint64_t)want[i];
    }
    CHECK_EQ(t.starts, 8);
    CHECK_EQ(t.crashes, 8);
}

TEST(gives_up_inside_the_window)
{
    struct drv_track t;
    drv_track_init(&t);
    uint64_t now = 5000;
    for (int i = 0; i < 4; i++) {
        drv_track_started(&t, now);
        now += 100;
        CHECK(drv_track_exited(&drv_policy_default, &t, now) > 0);
    }
    drv_track_started(&t, now);
    CHECK_EQ(drv_track_exited(&drv_policy_default, &t, now + 100), -1);
    CHECK(t.gave_up);
    drv_track_started(&t, now + 200000); /* given up is final */
    CHECK_EQ(drv_track_exited(&drv_policy_default, &t, now + 300000), -1);
}

TEST(spread_out_crashes_never_give_up)
{
    struct drv_track t;
    drv_track_init(&t);
    uint64_t now = 0;
    for (int i = 0; i < 50; i++) {
        drv_track_started(&t, now);
        now += 20000; /* 3 crashes a minute */
        CHECK(drv_track_exited(&drv_policy_default, &t, now) > 0);
    }
    CHECK(!t.gave_up);
}

TEST(stable_run_resets_backoff)
{
    struct drv_policy p = drv_policy_default;
    p.max_crashes = 100;
    struct drv_track t;
    drv_track_init(&t);
    uint64_t now = 0;
    for (int i = 0; i < 5; i++) {
        drv_track_started(&t, now);
        now += 10;
        drv_track_exited(&p, &t, now);
    }
    CHECK_EQ(t.backoff_ms, 800);
    drv_track_started(&t, now);
    now += p.stable_ms; /* ran long enough */
    CHECK_EQ(drv_track_exited(&p, &t, now), p.backoff_min_ms);
}

void run_tests(void)
{
    RUN(backoff_doubles_and_caps);
    RUN(gives_up_inside_the_window);
    RUN(spread_out_crashes_never_give_up);
    RUN(stable_run_resets_backoff);
}
