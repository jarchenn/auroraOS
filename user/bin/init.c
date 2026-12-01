/* init: process 1. It gives itself the console (/dev/console, the kernel
 * log) as standard input/output, starts the display server and restarts it
 * when it exits (0.7: the desktop is a user process), and waits for
 * orphaned processes the kernel re-parents to it so they do not stay
 * zombies. It sleeps in sigsuspend until SIGCHLD arrives. 2.1: it also
 * starts and restarts the Bluetooth service, btd (D-2.1-4). SSH: and the
 * SSH server (sshd, then Dropbear) while /home/.system/ssh/config says
 * `enabled yes`; SIGUSR1 (`systemctl enable|disable ssh`) makes it read
 * the setting again and start or stop the server, SIGUSR2 (`systemctl
 * restart ssh`) restarts it (D-SSH-4). */
#include <aurora.h>
#include <stdbool.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

#define DISPLAY "/system/bin/display"
#define RESTARTS_PER_MINUTE 5

static void on_child(int s) { (void)s; }
static volatile sig_atomic_t reload, restart;
static void on_usr1(int s) { (void)s; reload = 1; }
static void on_usr2(int s) { (void)s; restart = 1; }

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

struct service {
    const char *path, *argv0, *label;
    bool wanted;
    pid_t pid;
    uint64_t starts[RESTARTS_PER_MINUTE];
    int nstarts;
};

#define BTD "/system/bin/btd"
#define DRVSUP "/system/bin/drvsup"
static struct service services[] = {
    { DISPLAY, "display", "display server", true, -1, { 0 }, 0 },
    { BTD, "btd", "Bluetooth service (btd)", false, -1, { 0 }, 0 },
    { DRVSUP, "drvsup", "driver supervisor (drvsup)", false, -1, { 0 }, 0 }, /* 2.0c */
    { "/system/bin/sshd", "sshd", "SSH server (sshd)", false, -1, { 0 }, 0 },
};
#define SSHD 3

/* The SSH server's setting: a line `enabled yes` in its config file. */
static bool ssh_enabled(void)
{
    char line[128];
    bool on = false;
    FILE *f = fopen("/home/.system/ssh/config", "r");
    while (f && fgets(line, sizeof line, f))
        if (!strncmp(line, "enabled", 7))
            on = !strncmp(line, "enabled yes", 11);
    if (f)
        fclose(f);
    return on;
}
#define NSERVICES ((int)(sizeof services / sizeof services[0]))

static void start_service(struct service *sv)
{
    char *argv[] = { (char *)sv->argv0, NULL };
    pid_t pid;
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    sigset_t none;
    sigemptyset(&none);
    posix_spawnattr_setsigmask(&at, &none);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGMASK);
    int r = posix_spawn(&pid, sv->path, NULL, &at, argv, environ);
    posix_spawnattr_destroy(&at);
    if (r != 0) {
        fprintf(stderr, "init: cannot start %s: %s\n", sv->path, strerror(r));
        sv->pid = -1;
        return;
    }
    sv->pid = pid;
    sv->starts[sv->nstarts++ % RESTARTS_PER_MINUTE] = now_ms();
}

static void start_program(const char *path, const char *arg)
{
    char *argv[] = { (char *)path, (char *)arg, NULL };
    pid_t pid;
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    sigset_t none;
    sigemptyset(&none);
    posix_spawnattr_setsigmask(&at, &none);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGMASK);
    int r = posix_spawn(&pid, path, NULL, &at, argv, environ);
    posix_spawnattr_destroy(&at);
    if (r != 0)
        fprintf(stderr, "init: cannot start %s: %s\n", path, strerror(r));
}

int main(void)
{
    /* The kernel starts init on /dev/null; the console is the serial log. */
    int fd = open("/dev/console", O_RDWR);
    if (fd >= 0) {
        dup2(fd, 0);
        dup2(fd, 1);
        dup2(fd, 2);
        if (fd > 2)
            close(fd);
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
#ifdef AURORA_FUZZ
    /* 0.9d: the syscall-fuzzer build runs the coverage-guided fuzzer instead
     * of the desktop, with its output on the serial console. The harness
     * (tools/syscall_fuzz.py) stops QEMU after the requested duration. */
    {
        char *av[] = { "sysfuzz", "--threads", "4", "--seconds", "100000", NULL };
        execv("/system/bin/sysfuzz", av);
        printf("init: cannot exec sysfuzz: %s\n", strerror(errno));
    }
#endif
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_child;
    sigaction(SIGCHLD, &sa, NULL);
    sa.sa_handler = on_usr1;
    sigaction(SIGUSR1, &sa, NULL);
    sa.sa_handler = on_usr2;
    sigaction(SIGUSR2, &sa, NULL);
    signal(SIGINT, SIG_IGN);
    signal(SIGTERM, SIG_IGN);
    signal(SIGHUP, SIG_IGN);
    sigset_t block, none;
    sigemptyset(&block);
    sigaddset(&block, SIGCHLD);
    sigaddset(&block, SIGUSR1);
    sigaddset(&block, SIGUSR2);
    sigprocmask(SIG_BLOCK, &block, &none);
    sigdelset(&none, SIGCHLD);
    sigdelset(&none, SIGUSR1);
    sigdelset(&none, SIGUSR2);

    /* 0.8: optional services. The audio mixer (2.2: always, since a
     * Bluetooth headset can be the output of a machine without an audio
     * device; adapters are hot-plugged); a boot script given to the
     * bootloader as the module "autorun" (/dev/boot/autorun, test images)
     * runs under sh. */
    start_program("/system/bin/mixer", NULL);
    /* 1.5: a packet-filter rule set in /home is loaded and enabled. */
    if (access("/home/pf.conf", F_OK) == 0) {
        char *argv[] = { "pfctl", "-f", "/home/pf.conf", "-e", NULL };
        pid_t pid;
        if (posix_spawn(&pid, "/system/bin/pfctl", NULL, NULL, argv, environ) != 0)
            fprintf(stderr, "init: cannot start pfctl\n");
    }
    if (access("/dev/boot/autorun", F_OK) == 0)
        start_program("/system/bin/sh", "/dev/boot/autorun");

    /* 2.1: init supervises the long-running services (until 2.0c's driver
     * supervisor): the display server and the Bluetooth host stack (btd).
     * Each is restarted when it exits, at most RESTARTS_PER_MINUTE times a
     * minute. */
    if (access(BTD, X_OK) == 0)
        services[1].wanted = true;
    /* 2.0c: the driver supervisor starts the user-space drivers (NVMe,
     * virtio-net) and restarts them (docs/drivers.md). */
    if (access(DRVSUP, X_OK) == 0)
        services[2].wanted = true;
    services[SSHD].wanted = ssh_enabled();
    for (int i = 0; i < NSERVICES; i++)
        if (services[i].wanted)
            start_service(&services[i]);
    for (;;) {
        int st;
        pid_t pid;
        while ((pid = waitpid(-1, &st, WNOHANG)) > 0) {
            for (int i = 0; i < NSERVICES; i++) {
                struct service *sv = &services[i];
                if (pid != sv->pid)
                    continue;
                sv->pid = -1;
                if (!sv->wanted) {
                    printf("init: %s stopped\n", sv->label);
                    continue;
                }
                if (WIFSIGNALED(st))
                    printf("init: %s killed by signal %d; restarting\n", sv->label, WTERMSIG(st));
                else
                    printf("init: %s exited with status %d; restarting\n", sv->label, WEXITSTATUS(st));
                if (i == 0)
                    aurora_test_event("DISPLAY_EXIT status=%d", st);
                aurora_test_event("SERVICE_EXIT name=%s status=%d", sv->argv0, st);
                uint64_t oldest = sv->starts[sv->nstarts % RESTARTS_PER_MINUTE];
                if (sv->nstarts >= RESTARTS_PER_MINUTE && now_ms() - oldest < 60000) {
                    printf("init: %s keeps failing; not restarting it\n", sv->label);
                    continue;
                }
                start_service(sv);
            }
        }
        if (reload || restart) {
            struct service *sv = &services[SSHD];
            sv->wanted = ssh_enabled();
            if (sv->wanted && sv->pid < 0) {
                sv->nstarts = 0;
                start_service(sv);
            } else if (sv->pid > 0 && (!sv->wanted || restart)) {
                kill(sv->pid, SIGTERM); /* restarted when it exits if still wanted */
            }
            reload = restart = 0;
            continue; /* a child may have exited meanwhile */
        }
        sigsuspend(&none); /* returns after a handler ran */
    }
}
