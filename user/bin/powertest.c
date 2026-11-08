/* powertest: 1.4 power-management checks driven by tools/power_test.py.
 *
 *   powertest cycles N      suspend N times (SYS_POWER 3) and check that
 *                           every cycle delivers "suspend" then "resume
 *                           cycle=K" on /dev/power, that the kernel's cycle
 *                           counter advanced and that uptime never ran
 *                           backwards; prints "@@PT_CYCLE n=K ..." each time
 *   powertest events S [N [TEXT]]  prints /dev/power events for S seconds,
 *                           until N events (0 = no limit) or until an event
 *                           containing TEXT ("@@PT_EVENT <line>")
 *   powertest status        SYS_POWER_STATUS as "@@PT_STATUS k=v ..."
 *   powertest idle S        idle residency and wakeups per second of every
 *                           CPU over S seconds, from /dev/powerinfo
 */
#include <aurora.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int read_events(int fd, char *buf, size_t cap, int timeout_ms)
{
    struct pollfd p = { fd, POLLIN, 0 };
    int r = poll(&p, 1, timeout_ms);
    if (r <= 0)
        return r;
    long n = read(fd, buf, cap - 1);
    if (n < 0)
        return -1;
    buf[n] = 0;
    return (int)n;
}

static int status(void)
{
    struct aurora_power_status st;
    if (aurora_power_status(&st) < 0) {
        printf("powertest: SYS_POWER_STATUS: %s\n", strerror(errno));
        return 1;
    }
    aurora_test_event("PT_STATUS batteries=%u present=%u pct=%d state=%u rate=%u remaining=%u full=%u design=%u "
                      "unit=%u ac=%u/%u lid=%u/%u backlight=%u/%d s3=%u cycles=%u failures=%u idle=%u pstates=%u "
                      "model=%s",
                      st.have_battery, st.battery_present, st.battery_percent, st.battery_state, st.battery_rate,
                      st.battery_remaining, st.battery_full, st.battery_design, st.battery_unit, st.have_ac,
                      st.ac_online, st.have_lid, st.lid_open, st.have_backlight, st.brightness, st.s3_supported,
                      st.suspend_count, st.suspend_failures, st.idle_method, st.pstates,
                      st.battery_model[0] ? st.battery_model : "-");
    printf("battery: %s", st.have_battery ? "" : "none");
    if (st.have_battery)
        printf("%d%% (%s)", st.battery_percent,
               (st.battery_state & AURORA_BAT_CHARGING) ? "charging"
               : (st.battery_state & AURORA_BAT_DISCHARGING) ? "discharging" : "idle");
    printf("\nac: %s\nlid: %s\nsleep: %s, %u cycles\n", st.have_ac ? (st.ac_online ? "online" : "offline") : "none",
           st.have_lid ? (st.lid_open ? "open" : "closed") : "none", st.s3_supported ? "S3" : "unavailable",
           st.suspend_count);
    return 0;
}

static int cycles(int n)
{
    int fd = open("/dev/power", O_RDONLY | O_NONBLOCK);
    if (fd < 0) {
        printf("powertest: /dev/power: %s\n", strerror(errno));
        return 1;
    }
    struct aurora_power_status st;
    aurora_power_status(&st);
    if (!st.s3_supported) {
        aurora_test_event("PT_FAIL reason=s3-unsupported");
        return 1;
    }
    unsigned base = st.suspend_count;
    uint64_t last_up = aurora_uptime_ms();
    char buf[4096];
    for (int i = 1; i <= n; i++) {
        uint64_t t0 = aurora_uptime_ms();
        if (aurora_power(AURORA_POWER_SUSPEND) < 0) {
            aurora_test_event("PT_FAIL cycle=%d reason=syscall errno=%d", i, errno);
            return 1;
        }
        int saw_suspend = 0, saw_resume = 0;
        unsigned got_cycle = 0;
        /* Waits on the event stream itself: the power task posts "resume"
         * only after every driver came back. 10 minutes is a hang. */
        while (!saw_resume) {
            int r = read_events(fd, buf, sizeof buf, 600000);
            if (r <= 0) {
                aurora_test_event("PT_FAIL cycle=%d reason=no-resume-event suspend_seen=%d", i, saw_suspend);
                return 1;
            }
            for (char *line = strtok(buf, "\n"); line; line = strtok(NULL, "\n")) {
                if (!strcmp(line, "suspend"))
                    saw_suspend = 1;
                else if (!strncmp(line, "resume cycle=", 13)) {
                    saw_resume = 1;
                    got_cycle = (unsigned)strtoul(line + 13, NULL, 10);
                } else if (!strncmp(line, "suspend-failed", 14)) {
                    aurora_test_event("PT_FAIL cycle=%d reason=%s", i, line);
                    return 1;
                }
            }
        }
        uint64_t up = aurora_uptime_ms();
        aurora_power_status(&st);
        int ok = saw_suspend && got_cycle == base + (unsigned)i && st.suspend_count == base + (unsigned)i &&
                 up >= last_up;
        aurora_test_event("PT_CYCLE n=%d kernel_cycle=%u ok=%d suspend_event=%d ms=%llu failures=%u", i, got_cycle,
                          ok, saw_suspend, (unsigned long long)(up - t0), st.suspend_failures);
        if (!ok)
            return 1;
        last_up = up;
    }
    aurora_test_event("PT_CYCLES_DONE n=%d", n);
    return 0;
}

static int events(int seconds, int max, const char *until)
{
    int fd = open("/dev/power", O_RDONLY | O_NONBLOCK);
    if (fd < 0) {
        printf("powertest: /dev/power: %s\n", strerror(errno));
        return 1;
    }
    aurora_test_event("PT_LISTENING");
    uint64_t end = aurora_uptime_ms() + (uint64_t)seconds * 1000;
    int got = 0;
    char buf[4096];
    int stop = 0;
    while (!stop && aurora_uptime_ms() < end && (!max || got < max)) {
        int r = read_events(fd, buf, sizeof buf, 500);
        if (r < 0)
            return 1;
        if (r == 0)
            continue;
        for (char *line = strtok(buf, "\n"); line; line = strtok(NULL, "\n")) {
            aurora_test_event("PT_EVENT %s", line);
            got++;
            if (until && strstr(line, until))
                stop = 1;
        }
    }
    aurora_test_event("PT_EVENTS_DONE n=%d", got);
    return 0;
}

struct cpu_idle {
    unsigned long long entries, idle_us;
};

static int read_idle(struct cpu_idle *c, int max, unsigned long long *uptime, char *method, size_t mcap)
{
    int fd = open("/dev/powerinfo", O_RDONLY);
    if (fd < 0)
        return -1;
    static char t[8192];
    long n = read(fd, t, sizeof t - 1);
    close(fd);
    if (n <= 0)
        return -1;
    t[n] = 0;
    int cpus = 0;
    for (char *line = strtok(t, "\n"); line; line = strtok(NULL, "\n")) {
        unsigned idx;
        unsigned long long e, us, ticks, iticks;
        char m[16];
        if (sscanf(line, "cpuidle method=%15s", m) == 1) {
            snprintf(method, mcap, "%s", m);
            /* the HPET clock: PIT ticks fall behind on a loaded host */
            char *u = strstr(line, "clock_us=");
            if (u)
                *uptime = strtoull(u + 9, NULL, 10) / 1000;
        } else if (sscanf(line, "cpu index=%u idle_entries=%llu idle_us=%llu ticks=%llu idle_ticks=%llu", &idx, &e, &us,
                          &ticks, &iticks) == 5 && idx < (unsigned)max) {
            c[idx].entries = e;
            c[idx].idle_us = us;
            if ((int)idx + 1 > cpus)
                cpus = (int)idx + 1;
        }
    }
    return cpus;
}

static int idle(int seconds)
{
    struct cpu_idle a[16], b[16];
    memset(a, 0, sizeof a);
    memset(b, 0, sizeof b);
    unsigned long long u0 = 0, u1 = 0;
    char method[16] = "?";
    int n = read_idle(a, 16, &u0, method, sizeof method);
    sleep((unsigned)seconds);
    int n2 = read_idle(b, 16, &u1, method, sizeof method);
    if (n <= 0 || n2 != n || u1 <= u0) {
        printf("powertest: /dev/powerinfo unreadable\n");
        return 1;
    }
    unsigned long long wall_us = (u1 - u0) * 1000;
    for (int i = 0; i < n; i++) {
        unsigned long long idle_us = b[i].idle_us - a[i].idle_us, wake = b[i].entries - a[i].entries;
        unsigned long long res_permille = wall_us ? idle_us * 1000 / wall_us : 0;
        unsigned long long wps_x10 = (u1 - u0) ? wake * 10000 / (u1 - u0) : 0;
        aurora_test_event("PT_IDLE cpu=%d method=%s wall_ms=%llu idle_ms=%llu residency_permille=%llu wakeups=%llu "
                          "wakeups_per_s_x10=%llu",
                          i, method, u1 - u0, idle_us / 1000, res_permille, wake, wps_x10);
        printf("cpu%d: %s, idle %llu.%llu%%, %llu.%llu wakeups/s\n", i, method, res_permille / 10, res_permille % 10,
               wps_x10 / 10, wps_x10 % 10);
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 3 && !strcmp(argv[1], "cycles"))
        return cycles(atoi(argv[2]));
    if (argc >= 3 && !strcmp(argv[1], "events"))
        return events(atoi(argv[2]), argc >= 4 ? atoi(argv[3]) : 0, argc >= 5 ? argv[4] : NULL);
    if (argc >= 2 && !strcmp(argv[1], "status"))
        return status();
    if (argc >= 3 && !strcmp(argv[1], "idle"))
        return idle(atoi(argv[2]));
    printf("usage: powertest cycles N | events SECONDS [N [TEXT]] | status | idle SECONDS\n");
    return 2;
}
