/* quota: per-user quotas on /home (1.7).
 *   quota                 your own use and limit
 *   quota UID             another user's (root)
 *   quota set UID BYTES   set a limit (root); suffixes K and M; 0 removes */
#include <aurora.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int show(unsigned uid)
{
    struct aurora_quota q;
    if (aurora_quota_get(uid, &q) != 0) {
        fprintf(stderr, "quota: %s\n", errno == ENOTSUP ? "no data disk (/home is in RAM)" : strerror(errno));
        return 1;
    }
    if (q.has_limit)
        printf("uid %u: %llu KiB used of %llu KiB\n", uid, (unsigned long long)(q.used / 1024),
               (unsigned long long)(q.limit / 1024));
    else
        printf("uid %u: %llu KiB used, no limit\n", uid, (unsigned long long)(q.used / 1024));
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 1)
        return show((unsigned)getuid());
    if (argc == 2)
        return show((unsigned)strtoul(argv[1], NULL, 10));
    if (argc == 4 && !strcmp(argv[1], "set")) {
        char *end;
        unsigned uid = (unsigned)strtoul(argv[2], NULL, 10);
        unsigned long long v = strtoull(argv[3], &end, 10);
        if (*end == 'K' || *end == 'k')
            v *= 1024;
        else if (*end == 'M' || *end == 'm')
            v *= 1024 * 1024;
        if (aurora_quota_set(uid, v) != 0) {
            fprintf(stderr, "quota set: %s\n", strerror(errno));
            return 1;
        }
        return show(uid);
    }
    fprintf(stderr, "usage: quota [UID] | quota set UID BYTES[K|M]\n");
    return 2;
}
