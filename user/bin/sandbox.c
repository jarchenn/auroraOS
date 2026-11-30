/* sandbox: start a program with only the access it is granted (1.3; on
 * capability handles since 2.0b).
 *   sandbox [--ro DIR]... [--rw DIR]... [--dev DEVICE]... [--net] [--display]
 *           [--ipc] [--keep FD]... [--no-system] PROGRAM [ARGS...]
 *   sandbox --show     the sandbox of this shell, if any
 * /system is granted read-only unless --no-system (programs, fonts and
 * keymaps live there). The kernel enforces the grants on open, stat,
 * directory listing, create/remove/rename, exec and sockets for the
 * program and everything it starts; nothing inside can widen them, and
 * every denial is written to the audit log. Relative directories are
 * taken from the current directory. The program holds only standard
 * input, output and error and the descriptors named by --keep: every
 * other handle of this process is closed when the sandbox starts. */
#include <aurora.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* 2.0b: a directory grant is a directory handle; its rights (decided by
 * the kernel from mode bits, uid and any current sandbox) bound the grant. */
static struct aurora_handle_grant grants[AURORA_HG_MAX];
static unsigned ngrants, ndirs;

static int add_dir(const char *dir, uint32_t access)
{
    if (ndirs >= AURORA_SB_DIRS || ngrants >= AURORA_HG_MAX) {
        fprintf(stderr, "sandbox: at most %d directories\n", AURORA_SB_DIRS);
        return -1;
    }
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "sandbox: %s: %s\n", dir, strerror(errno));
        return -1;
    }
    grants[ngrants++] = (struct aurora_handle_grant){ fd, access, AURORA_HG_DIR, 0 };
    ndirs++;
    return 0;
}

static int keep(int fd)
{
    if (fcntl(fd, F_GETFD) < 0)
        return 0; /* not open: nothing to keep */
    if (ngrants >= AURORA_HG_MAX)
        return -1;
    grants[ngrants++] = (struct aurora_handle_grant){ fd, AURORA_RIGHTS_ALL, AURORA_HG_KEEP, 0 };
    return 0;
}

static void show(void)
{
    struct aurora_sandbox sb;
    if (aurora_sandbox_get(&sb) != 0) {
        perror("sandbox");
        return;
    }
    if (!(sb.flags & AURORA_SB_ACTIVE)) {
        printf("sandbox: not sandboxed\n");
        return;
    }
    printf("sandbox: net=%s display=%s ipc=%s\n", (sb.flags & AURORA_SB_NET) ? "yes" : "no",
           (sb.flags & AURORA_SB_DISPLAY) ? "yes" : "no", (sb.flags & AURORA_SB_IPC) ? "yes" : "no");
    for (uint32_t i = 0; i < sb.ndirs; i++)
        printf("  %s %s\n", sb.dirs[i].access == 3 ? "rw" : sb.dirs[i].access == 2 ? "w " : "r ", sb.dirs[i].path);
    for (uint32_t i = 0; i < sb.ndevs; i++)
        printf("  dev %s\n", sb.devs[i]);
}

int main(int argc, char **argv)
{
    struct aurora_sandbox sb;
    memset(&sb, 0, sizeof sb);
    bool system = true;
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        const char *o = argv[i];
        if (!strcmp(o, "--show")) {
            show();
            return 0;
        } else if ((!strcmp(o, "--ro") || !strcmp(o, "--rw")) && i + 1 < argc) {
            if (add_dir(argv[++i], o[3] == 'w' ? AURORA_RIGHT_READ | AURORA_RIGHT_WRITE : AURORA_RIGHT_READ))
                return 2;
        } else if (!strcmp(o, "--keep") && i + 1 < argc) {
            if (keep(atoi(argv[++i]))) {
                fprintf(stderr, "sandbox: too many grants\n");
                return 2;
            }
        } else if (!strcmp(o, "--dev") && i + 1 < argc) {
            if (sb.ndevs >= AURORA_SB_DEVS || strlen(argv[i + 1]) >= sizeof sb.devs[0]) {
                fprintf(stderr, "sandbox: too many devices or name too long\n");
                return 2;
            }
            strcpy(sb.devs[sb.ndevs++], argv[++i]);
        } else if (!strcmp(o, "--net")) {
            sb.flags |= AURORA_SB_NET;
        } else if (!strcmp(o, "--display")) {
            sb.flags |= AURORA_SB_DISPLAY;
        } else if (!strcmp(o, "--ipc")) {
            sb.flags |= AURORA_SB_IPC;
        } else if (!strcmp(o, "--no-system")) {
            system = false;
        } else if (!strcmp(o, "--")) {
            i++;
            break;
        } else {
            fprintf(stderr, "usage: sandbox [--ro DIR] [--rw DIR] [--dev DEVICE] [--net] [--display] [--ipc] "
                            "[--keep FD] [--no-system] PROGRAM [ARGS...]\n");
            return 2;
        }
    }
    if (i >= argc) {
        fprintf(stderr, "sandbox: no program given\n");
        return 2;
    }
    if (system && add_dir("/system", AURORA_RIGHT_READ))
        return 2;
    for (int fd = 0; fd < 3; fd++)
        keep(fd);
    /* Find the program before the sandbox can hide it. */
    char prog[256];
    if (strchr(argv[i], '/'))
        snprintf(prog, sizeof prog, "%s", argv[i]);
    else
        snprintf(prog, sizeof prog, "/system/bin/%s", argv[i]);
    if (aurora_handle_sandbox(&sb, grants, ngrants) != 0) {
        fprintf(stderr, "sandbox: %s\n", errno == EPERM ? "cannot widen the current sandbox" : strerror(errno));
        return 1;
    }
    aurora_test_event("SANDBOX_START pid=%d prog=%s dirs=%u net=%d", (int)getpid(), prog, ndirs,
                      (sb.flags & AURORA_SB_NET) ? 1 : 0);
    execv(prog, &argv[i]);
    fprintf(stderr, "sandbox: %s: %s\n", prog, strerror(errno));
    return 126;
}
