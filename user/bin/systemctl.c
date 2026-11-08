/* systemctl: systemd-style power verbs (1.4).
 *
 *   systemctl suspend | sleep    suspend to RAM (ACPI S3); returns after
 *                                the machine has woken up again
 *   systemctl poweroff | reboot
 *   systemctl status             battery, AC, lid, sleep support
 *
 * Root only for the actions (like poweroff). `sleep` is accepted as a
 * synonym because the roadmap names it; the plain `sleep N` program is
 * unrelated. */
#include <aurora.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int suspend_and_wait(void)
{
    struct aurora_power_status st;
    if (aurora_power_status(&st) < 0 || !st.s3_supported) {
        fprintf(stderr, "systemctl: suspend is not supported on this machine\n");
        return 1;
    }
    int fd = open("/dev/power", O_RDONLY | O_NONBLOCK);
    if (aurora_power(AURORA_POWER_SUSPEND) < 0) {
        fprintf(stderr, "systemctl: suspend: %s\n", strerror(errno));
        return 1;
    }
    if (fd < 0)
        return 0;
    char buf[2048];
    for (;;) {
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, -1) <= 0)
            break;
        long n = read(fd, buf, sizeof buf - 1);
        if (n <= 0)
            continue;
        buf[n] = 0;
        if (strstr(buf, "resume cycle=")) {
            printf("systemctl: resumed\n");
            return 0;
        }
        if (strstr(buf, "suspend-failed")) {
            fprintf(stderr, "systemctl: %s", strstr(buf, "suspend-failed"));
            return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    const char *v = argc > 1 ? argv[1] : "";
    if (!strcmp(v, "suspend") || !strcmp(v, "sleep"))
        return suspend_and_wait();
    if (!strcmp(v, "poweroff") || !strcmp(v, "reboot")) {
        if (aurora_power(!strcmp(v, "reboot") ? AURORA_POWER_RESTART : AURORA_POWER_OFF) < 0) {
            fprintf(stderr, "systemctl: %s: %s\n", v, strerror(errno));
            return 1;
        }
        return 0;
    }
    if (!strcmp(v, "status")) {
        struct aurora_power_status st;
        if (aurora_power_status(&st) < 0) {
            fprintf(stderr, "systemctl: status: %s\n", strerror(errno));
            return 1;
        }
        if (st.have_battery && st.battery_present)
            printf("battery: %d%% %s\n", st.battery_percent,
                   (st.battery_state & AURORA_BAT_CHARGING) ? "charging"
                   : (st.battery_state & AURORA_BAT_DISCHARGING) ? "discharging" : "idle");
        else
            printf("battery: none\n");
        printf("ac: %s\n", st.have_ac ? (st.ac_online ? "online" : "offline") : "unknown");
        printf("lid: %s\n", st.have_lid ? (st.lid_open ? "open" : "closed") : "none");
        printf("sleep: %s (%u completed)\n", st.s3_supported ? "suspend to RAM" : "not supported", st.suspend_count);
        return 0;
    }
    fprintf(stderr, "usage: systemctl suspend|sleep|poweroff|reboot|status\n");
    return 2;
}
