/* passwd: change a password (1.3).
 *   passwd [-S] [USER]
 * Your own password needs the current one; root can set any account's
 * (including root's own, which enables `su`). -S reads the passwords from
 * standard input, one per line (current, then new). */
#include <aurora.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    struct aurora_account_req req;
    memset(&req, 0, sizeof req);
    bool from_stdin = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-S"))
            from_stdin = true;
        else if (argv[i][0] != '-' && strlen(argv[i]) < sizeof req.name)
            strcpy(req.name, argv[i]);
        else {
            fprintf(stderr, "usage: passwd [-S] [USER]\n");
            return 2;
        }
    }
    if (getuid() != 0 &&
        aurora_read_password("Current password: ", req.old_password, sizeof req.old_password, from_stdin) <= 0) {
        fprintf(stderr, "passwd: no password given\n");
        return 1;
    }
    if (aurora_read_password("New password: ", req.password, sizeof req.password, from_stdin) <= 0) {
        fprintf(stderr, "passwd: no password given\n");
        return 1;
    }
    if (!from_stdin) {
        char again[128];
        if (aurora_read_password("Repeat the password: ", again, sizeof again, false) <= 0 ||
            strcmp(again, req.password)) {
            fprintf(stderr, "passwd: the passwords differ\n");
            return 1;
        }
        memset(again, 0, sizeof again);
    }
    int r = aurora_account_passwd(&req);
    memset(&req, 0, sizeof req);
    if (r != 0) {
        fprintf(stderr, "passwd: %s\n",
                errno == EACCES   ? "wrong password (this attempt was logged)"
                : errno == EAGAIN ? "too many failed attempts; wait a few seconds"
                : errno == EPERM  ? "not allowed"
                                  : strerror(errno));
        return 1;
    }
    printf("passwd: password changed\n");
    return 0;
}
