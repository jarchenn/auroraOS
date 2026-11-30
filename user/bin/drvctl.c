/* drvctl: user-space driver status and control (2.0c, root).
 *
 *   drvctl                        prints /dev/drivers
 *   drvctl wait NAME STATE [MS]   waits until NAME is in STATE (user, kernel,
 *                                 waiting, idle; default 60 s)
 *   drvctl kill NAME              SIGKILLs NAME's bound driver
 *   drvctl crash NAME N [always]  test builds: its driver (always: every later
 *                                 one too) crashes on request N; 0 stops it
 *   drvctl fallback NAME          gives NAME back to the in-kernel driver
 *                                 (only while no driver is bound)
 * Every command also prints one "DRVCTL ..." line. */
#include <aurora.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static const char *names[] = { "", "kernel", "user", "waiting", "idle" };

static int info(const char *name, struct aurora_device_info *in)
{
    int h = aurora_device_open(name, O_CLOEXEC);
    if (h < 0)
        return -1;
    int r = aurora_device_info(h, in);
    aurora_handle_close(h);
    return r;
}

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

int main(int argc, char **argv)
{
    struct aurora_device_info in;
    if (argc < 2) {
        int fd = open("/dev/drivers", O_RDONLY);
        char buf[2048];
        ssize_t n = fd < 0 ? -1 : read(fd, buf, sizeof buf);
        if (n < 0) {
            perror("/dev/drivers");
            return 1;
        }
        fwrite(buf, 1, (size_t)n, stdout);
        return 0;
    }
    if (argc < 3) {
        fprintf(stderr, "usage: drvctl [wait NAME STATE [MS] | kill NAME | crash NAME N | fallback NAME]\n");
        return 2;
    }
    const char *cmd = argv[1], *name = argv[2];
    if (!strcmp(cmd, "wait") && argc >= 4) {
        uint64_t limit = argc > 4 ? strtoull(argv[4], NULL, 10) : 60000, t0 = now_ms();
        for (;;) {
            if (info(name, &in) == 0 && in.state < 5 && !strcmp(names[in.state], argv[3])) {
                printf("DRVCTL wait name=%s state=%s pid=%d binds=%llu ms=%llu\n", name, argv[3], in.owner_pid,
                       (unsigned long long)in.binds, (unsigned long long)(now_ms() - t0));
                return 0;
            }
            if (now_ms() - t0 > limit) {
                printf("DRVCTL wait name=%s state=%s timeout\n", name, argv[3]);
                return 1;
            }
            usleep(20000);
        }
    }
    if (!strcmp(cmd, "kill")) {
        if (info(name, &in) || !in.owner_pid) {
            printf("DRVCTL kill name=%s none\n", name);
            return 1;
        }
        int r = kill(in.owner_pid, SIGKILL);
        printf("DRVCTL kill name=%s pid=%d r=%d\n", name, in.owner_pid, r);
        return r ? 1 : 0;
    }
    if (!strcmp(cmd, "crash") && argc >= 4) {
        int fd = open("/dev/drivers", O_WRONLY);
        char line[64];
        int n = snprintf(line, sizeof line, "crash %s %s%s", name, argv[3], argc > 4 ? " always" : "");
        int r = fd < 0 ? -1 : (int)write(fd, line, (size_t)n);
        printf("DRVCTL crash name=%s at=%s r=%d\n", name, argv[3], r < 0 ? -errno : 0);
        return r < 0;
    }
    if (!strcmp(cmd, "fallback")) {
        int h = aurora_device_open(name, O_CLOEXEC);
        int r = h < 0 ? -1 : aurora_device_ctl(h, AURORA_DCTL_FALLBACK, 0);
        printf("DRVCTL fallback name=%s r=%d\n", name, r < 0 ? -errno : 0);
        return r < 0;
    }
    fprintf(stderr, "drvctl: unknown command %s\n", cmd);
    return 2;
}
