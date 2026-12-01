/* drvsup: the 2.0c driver supervisor, started by init. It opens each
 * device the kernel offers (drivers=user, the default), starts its driver
 * with the device handle (inherited as a descriptor), and restarts the
 * driver when it exits, with the back-off of policy.c. A device whose
 * driver keeps crashing goes back to the in-kernel driver
 * (AURORA_DCTL_FALLBACK). The supervisor and the drivers it starts may run
 * kernel code while a block request waits for a driver (the BKL gate,
 * D-2.0c-2): so none of them touches files on /home. Replaying requests is
 * the kernel's part (it keeps them); this process only decides when a
 * driver runs. */
#include "drv.h"
#include "policy.h"
#include <errno.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

#define TAKEBACK_DELAY_MS 3000

struct driver {
    const char *dev, *path, *argv0;
    int handle;  /* ours (a handle value) */
    int slot;    /* its descriptor number: what the driver inherits */
    pid_t pid;
    struct drv_track t;
    uint64_t restart_at; /* 0: not waiting to restart */
};

static struct driver drivers[] = {
    { .dev = "nvme0", .path = "/system/bin/nvmed", .argv0 = "nvmed", .handle = -1, .slot = -1, .pid = -1 },
    { .dev = "vnet0", .path = "/system/bin/vnetd", .argv0 = "vnetd", .handle = -1, .slot = -1, .pid = -1 },
};
#define NDRIVERS ((int)(sizeof drivers / sizeof drivers[0]))

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void start(struct driver *dv)
{
    char hbuf[16];
    snprintf(hbuf, sizeof hbuf, "%d", dv->slot); /* a spawned child gets new tags: the slot is the name */
    char *argv[] = { (char *)dv->argv0, hbuf, NULL };
    pid_t pid;
    /* 2.4 merge: drivers get the default actions for the signals init
     * ignores (ignored signals survive exec, so SIGTERM could not end one). */
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    sigset_t def;
    sigemptyset(&def);
    sigaddset(&def, SIGINT);
    sigaddset(&def, SIGTERM);
    sigaddset(&def, SIGHUP);
    sigaddset(&def, SIGPIPE);
    posix_spawnattr_setsigdefault(&at, &def);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGDEF);
    int r = posix_spawn(&pid, dv->path, NULL, &at, argv, environ);
    posix_spawnattr_destroy(&at);
    dv->restart_at = 0;
    if (r) {
        printf("drvsup: cannot start %s: %s\n", dv->path, strerror(r));
        dv->pid = -1;
        dv->restart_at = now_ms() + 1000;
        return;
    }
    dv->pid = pid;
    drv_track_started(&dv->t, now_ms());
    printf("drvsup: %s started for %s (pid %d)\n", dv->argv0, dv->dev, pid);
    aurora_test_event("DRVSUP_START name=%s pid=%d starts=%llu", dv->dev, pid, (unsigned long long)dv->t.starts);
}

static void exited(struct driver *dv, int st)
{
    dv->pid = -1;
    struct aurora_device_info in;
    bool taken_back = aurora_device_info(dv->handle, &in) == 0 && in.state == AURORA_DSTATE_KERNEL;
    if (WIFSIGNALED(st))
        printf("drvsup: %s (%s) killed by signal %d\n", dv->argv0, dv->dev, WTERMSIG(st));
    else
        printf("drvsup: %s (%s) exited with status %d\n", dv->argv0, dv->dev, WEXITSTATUS(st));
    aurora_test_event("DRVSUP_EXIT name=%s status=%d kernel=%d", dv->dev, st, taken_back ? 1 : 0);
    if (taken_back) {
        /* The kernel took the device back (suspend, or no driver for too
         * long): not the driver's fault; start it again, after a pause so
         * that what the system does right after a resume (DHCP renewal,
         * PFS sync) is not cut by the hand-over (D-2.0c-5). */
        dv->restart_at = now_ms() + TAKEBACK_DELAY_MS;
        return;
    }
    int64_t delay = drv_track_exited(&drv_policy_default, &dv->t, now_ms());
    if (delay < 0) {
        int r = aurora_device_ctl(dv->handle, AURORA_DCTL_FALLBACK, 0);
        printf("drvsup: %s keeps crashing; %s goes back to the in-kernel driver (%s)\n", dv->argv0, dv->dev,
               r ? strerror(errno) : "done");
        aurora_test_event("DRVSUP_GIVEUP name=%s fallback=%d", dv->dev, r ? -errno : 0);
        return;
    }
    dv->restart_at = now_ms() + (uint64_t)delay;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (aurora_drv_supervise() < 0) {
        printf("drvsup: not allowed to supervise drivers: %s\n", strerror(errno));
        return 1;
    }
    int n = 0;
    for (int i = 0; i < NDRIVERS; i++) {
        struct driver *dv = &drivers[i];
        drv_track_init(&dv->t);
        dv->handle = aurora_device_open(dv->dev, 0); /* inherited by the driver */
        if (dv->handle < 0)
            continue; /* no such device, or drivers=kernel */
        struct aurora_handle_info hi;
        if (aurora_handle_info(dv->handle, &hi) < 0)
            continue;
        dv->slot = hi.fd;
        if (access(dv->path, X_OK)) {
            printf("drvsup: %s has no driver program %s\n", dv->dev, dv->path);
            dv->handle = -1;
            continue;
        }
        start(dv);
        n++;
    }
    printf("drvsup: supervising %d driver(s)\n", n);
    aurora_test_event("DRVSUP_READY drivers=%d", n);
    if (!n)
        for (;;)
            pause(); /* nothing to supervise (no device, or drivers=kernel): stay, so init does not restart us */
    for (;;) {
        int st;
        pid_t pid;
        while ((pid = waitpid(-1, &st, WNOHANG)) > 0)
            for (int i = 0; i < NDRIVERS; i++)
                if (drivers[i].pid == pid)
                    exited(&drivers[i], st);
        uint64_t now = now_ms();
        for (int i = 0; i < NDRIVERS; i++)
            if (drivers[i].restart_at && now >= drivers[i].restart_at)
                start(&drivers[i]);
        usleep(20000);
    }
}
