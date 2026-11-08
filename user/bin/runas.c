/* runas: start a program as a user (1.3; used by the display server).
 *   runas UID GID HOME PROGRAM [ARG]
 * Root only: sets the group and user ids (in that order), HOME, USER and
 * the working directory, then executes /system/bin/PROGRAM. The display
 * server stays root (it owns /dev/display and /dev/input) and starts the
 * session's apps through this program. */
#include <errno.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc < 5 || argc > 6 || strchr(argv[4], '/')) {
        fprintf(stderr, "usage: runas UID GID HOME PROGRAM [ARG]\n");
        return 2;
    }
    uid_t uid = (uid_t)strtoul(argv[1], NULL, 10);
    gid_t gid = (gid_t)strtoul(argv[2], NULL, 10);
    if (getuid() != 0 || setgid(gid) != 0 || setuid(uid) != 0 || getuid() != uid) {
        fprintf(stderr, "runas: cannot switch to uid %u: %s\n", (unsigned)uid, strerror(errno));
        return 1;
    }
    struct passwd *pw = getpwuid(uid);
    setenv("HOME", argv[3], 1);
    setenv("USER", pw ? pw->pw_name : "user", 1);
    setenv("LOGNAME", pw ? pw->pw_name : "user", 1);
    if (chdir(argv[3]) != 0)
        chdir("/");
    char path[64];
    snprintf(path, sizeof path, "/system/bin/%s", argv[4]);
    char *av[3] = { argv[4], argc == 6 ? argv[5] : NULL, NULL };
    execv(path, av);
    fprintf(stderr, "runas: %s: %s\n", path, strerror(errno));
    return 127;
}
