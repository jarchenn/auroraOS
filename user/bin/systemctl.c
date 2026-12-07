/* systemctl: systemd-style power verbs (1.4).
 *
 *   systemctl suspend | sleep    suspend to RAM (ACPI S3); returns after
 *                                the machine has woken up again
 *   systemctl poweroff | reboot
 *   systemctl status             battery, AC, lid, sleep support
 *   systemctl enable|disable ssh  SSH server: sets `enabled yes|no` in
 *                                /home/.system/ssh/config and tells init,
 *                                which starts or stops the server now
 *   systemctl restart ssh        restarts it (after a config change)
 *   systemctl status ssh         the setting and the server's process
 *
 * Root only for the actions (like poweroff). `sleep` is accepted as a
 * synonym because the roadmap names it; the plain `sleep N` program is
 * unrelated. */
#include <aurora.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SSH_CONF "/home/.system/ssh/config"

/* SSH (D-SSH-4): rewrites the `enabled` line of the config file, keeping
 * the other lines, then signals init (SIGUSR1: read the setting again,
 * SIGUSR2: restart the server). */
static int ssh_service(const char *verb)
{
    static struct aurora_procs procs;
    char lines[2048] = "", line[128];
    bool on = false;
    FILE *f = fopen(SSH_CONF, "r");
    while (f && fgets(line, sizeof line, f)) {
        if (!strncmp(line, "enabled", 7))
            on = !strncmp(line, "enabled yes", 11);
        else if (strlen(lines) + strlen(line) < sizeof lines - 16)
            strcat(lines, line);
    }
    if (f)
        fclose(f);
    if (!strcmp(verb, "status")) {
        printf("ssh: %s\n", on ? "enabled" : "disabled");
        if (aurora_proclist(&procs) == 0)
            for (unsigned i = 0; i < procs.n; i++)
                if (procs.p[i].ppid == 1 && procs.p[i].state == 1 && !strcmp(procs.p[i].name, "dropbear"))
                    printf("ssh: running, pid %d\n", procs.p[i].pid);
        return 0;
    }
    if (getuid() != 0) {
        fprintf(stderr, "systemctl: %s ssh: must be root\n", verb);
        return 1;
    }
    bool restart = !strcmp(verb, "restart");
    if (!restart) {
        mkdir("/home/.system", 0700);
        mkdir("/home/.system/ssh", 0700);
        f = fopen(SSH_CONF, "w");
        if (!f) {
            fprintf(stderr, "systemctl: %s: %s\n", SSH_CONF, strerror(errno));
            return 1;
        }
        fprintf(f, "%senabled %s\n", lines, strcmp(verb, "enable") ? "no" : "yes");
        fclose(f);
        chmod(SSH_CONF, 0600);
    }
    if (kill(1, restart ? SIGUSR2 : SIGUSR1) != 0) {
        fprintf(stderr, "systemctl: cannot signal init: %s\n", strerror(errno));
        return 1;
    }
    return 0;
}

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
    if (argc == 3 && !strcmp(argv[2], "ssh") &&
        (!strcmp(v, "enable") || !strcmp(v, "disable") || !strcmp(v, "restart") || !strcmp(v, "status")))
        return ssh_service(v);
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
    fprintf(stderr, "usage: systemctl suspend|sleep|poweroff|reboot|status\n"
                    "       systemctl enable|disable|restart|status ssh\n");
    return 2;
}
