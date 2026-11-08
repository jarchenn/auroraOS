/* snapshot: snapshots of /home on PFS (1.7, root for changes).
 *   snapshot                      list
 *   snapshot create NAME          freeze /home as it is now
 *   snapshot delete NAME          drop it (its space is freed)
 *   snapshot mount NAME           read-only at /snapshots/NAME
 *   snapshot unmount NAME
 *   snapshot restore NAME PATH    copy PATH (below /home) back from the snapshot
 * Names: 1-31 characters from A-Z a-z 0-9 . _ - */
#include <aurora.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static int fail(const char *what, const char *name)
{
    fprintf(stderr, "snapshot %s %s: %s\n", what, name, strerror(errno));
    return 1;
}

int main(int argc, char **argv)
{
    if (argc == 1 || (argc == 2 && !strcmp(argv[1], "list"))) {
        struct aurora_snapshot s[32];
        int n = aurora_snapshot(AURORA_SNAP_LIST, NULL, s, 32);
        if (n < 0) {
            fprintf(stderr, "snapshot: %s\n", errno == ENOTSUP ? "no data disk (/home is in RAM)" : strerror(errno));
            return 1;
        }
        if (n == 0)
            printf("no snapshots\n");
        for (int i = 0; i < n && i < 32; i++) {
            char when[32] = "?";
            time_t t = (time_t)s[i].time;
            struct tm *tm = gmtime(&t);
            if (tm)
                strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", tm);
            printf("%-31s  %s UTC  %u files  generation %llu%s%s\n", s[i].name, when, s[i].files,
                   (unsigned long long)s[i].generation, (s[i].flags & AURORA_SNAP_MOUNTED) ? "  mounted" : "",
                   (s[i].flags & AURORA_SNAP_DAMAGED) ? "  DAMAGED" : "");
        }
        return 0;
    }
    if (argc == 3) {
        static const struct { const char *word; int op; } ops[] = {
            { "create", AURORA_SNAP_CREATE }, { "delete", AURORA_SNAP_DELETE },
            { "mount", AURORA_SNAP_MOUNT }, { "unmount", AURORA_SNAP_UNMOUNT },
        };
        for (unsigned i = 0; i < sizeof ops / sizeof ops[0]; i++)
            if (!strcmp(argv[1], ops[i].word)) {
                if (aurora_snapshot(ops[i].op, argv[2], NULL, 0) != 0)
                    return fail(argv[1], argv[2]);
                if (ops[i].op == AURORA_SNAP_MOUNT)
                    printf("mounted at /snapshots/%s (read-only)\n", argv[2]);
                else
                    printf("snapshot %s: %s done\n", argv[2], argv[1]);
                return 0;
            }
    }
    if (argc == 4 && !strcmp(argv[1], "restore")) {
        const char *path = argv[3];
        if (!strncmp(path, "/home/", 6))
            path += 6;
        if (aurora_snapshot(AURORA_SNAP_RESTORE, argv[2], path, 0) != 0)
            return fail("restore", argv[2]);
        printf("restored /home/%s from snapshot %s\n", path, argv[2]);
        return 0;
    }
    fprintf(stderr, "usage: snapshot [list] | create|delete|mount|unmount NAME | restore NAME PATH\n");
    return 2;
}
