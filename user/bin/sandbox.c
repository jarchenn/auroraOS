/* sandbox: start a program with only the access it is granted (1.3).
 *   sandbox [--ro DIR]... [--rw DIR]... [--dev DEVICE]... [--net] [--display]
 *           [--ipc] [--no-system] PROGRAM [ARGS...]
 *   sandbox --show     the sandbox of this shell, if any
 * /system is granted read-only unless --no-system (programs, fonts and
 * keymaps live there). The kernel enforces the grants on open, stat,
 * directory listing, create/remove/rename, exec and sockets for the
 * program and everything it starts; nothing inside can widen them, and
 * every denial is written to the audit log. Relative directories are
 * taken from the current directory. */
#include <aurora.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int add_dir(struct aurora_sandbox *sb, const char *dir, uint32_t access)
{
    if (sb->ndirs >= AURORA_SB_DIRS) {
        fprintf(stderr, "sandbox: at most %d directories\n", AURORA_SB_DIRS);
        return -1;
    }
    char cwd[256], path[256];
    if (dir[0] == '/')
        snprintf(path, sizeof path, "%s", dir);
    else
        snprintf(path, sizeof path, "%s/%s", getcwd(cwd, sizeof cwd) ? cwd : "/", dir);
    /* Normalise: drop "." and "x/.." components and trailing slashes. */
    char out[256] = "";
    size_t o = 0;
    char *save = NULL;
    for (char *c = strtok_r(path, "/", &save); c; c = strtok_r(NULL, "/", &save)) {
        if (!strcmp(c, "."))
            continue;
        if (!strcmp(c, "..")) {
            while (o > 0 && out[o - 1] != '/')
                o--;
            if (o > 0)
                o--;
            out[o] = 0;
            continue;
        }
        o += (size_t)snprintf(out + o, sizeof out - o, "/%s", c);
        if (o >= sizeof out)
            return -1;
    }
    if (!o)
        strcpy(out, "/");
    if (strlen(out) >= sizeof sb->dirs[0].path) {
        fprintf(stderr, "sandbox: %s: path too long\n", out);
        return -1;
    }
    strcpy(sb->dirs[sb->ndirs].path, out);
    sb->dirs[sb->ndirs].access = access;
    sb->ndirs++;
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
            if (add_dir(&sb, argv[++i], o[3] == 'w' ? AURORA_SB_READ | AURORA_SB_WRITE : AURORA_SB_READ))
                return 2;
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
                            "[--no-system] PROGRAM [ARGS...]\n");
            return 2;
        }
    }
    if (i >= argc) {
        fprintf(stderr, "sandbox: no program given\n");
        return 2;
    }
    if (system && add_dir(&sb, "/system", AURORA_SB_READ))
        return 2;
    /* Find the program before the sandbox can hide it. */
    char prog[256];
    if (strchr(argv[i], '/'))
        snprintf(prog, sizeof prog, "%s", argv[i]);
    else
        snprintf(prog, sizeof prog, "/system/bin/%s", argv[i]);
    if (aurora_sandbox_apply(&sb) != 0) {
        fprintf(stderr, "sandbox: %s\n", errno == EPERM ? "cannot widen the current sandbox" : strerror(errno));
        return 1;
    }
    aurora_test_event("SANDBOX_START pid=%d prog=%s dirs=%u net=%d", (int)getpid(), prog, sb.ndirs,
                      (sb.flags & AURORA_SB_NET) ? 1 : 0);
    execv(prog, &argv[i]);
    fprintf(stderr, "sandbox: %s: %s\n", prog, strerror(errno));
    return 126;
}
