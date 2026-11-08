/* sudo: run one command as root (1.3).
 *   sudo [-S] COMMAND [ARGS...]
 * Asks for the caller's own password; only administrators (accounts with
 * the admin flag) may elevate. The kernel checks the password (SYS_AUTH
 * sudo), rate limits failures (1, 2, 4 ... 32 s) and writes every attempt,
 * failed or not, to the audit log. -S reads the password from standard
 * input. */
#include <aurora.h>
#include <errno.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    int i = 1;
    bool from_stdin = false;
    if (i < argc && !strcmp(argv[i], "-S")) {
        from_stdin = true;
        i++;
    }
    if (i >= argc) {
        fprintf(stderr, "usage: sudo [-S] COMMAND [ARGS...]\n");
        return 2;
    }
    if (getuid() != 0) {
        struct passwd *me = getpwuid(getuid());
        char prompt[80], pw[128];
        snprintf(prompt, sizeof prompt, "[sudo] password for %s: ", me ? me->pw_name : "you");
        if (aurora_read_password(prompt, pw, sizeof pw, from_stdin) <= 0) {
            fprintf(stderr, "sudo: no password given\n");
            return 1;
        }
        int r = aurora_auth(AURORA_AUTH_SUDO, NULL, pw, NULL);
        memset(pw, 0, sizeof pw);
        if (r != 0) {
            int e = errno;
            if (e == EAGAIN)
                fprintf(stderr, "sudo: too many failed attempts; wait a few seconds and try again\n");
            else if (e == EPERM)
                fprintf(stderr, "sudo: %s is not an administrator (this attempt was logged)\n",
                        me ? me->pw_name : "this user");
            else
                fprintf(stderr, "sudo: wrong password (this attempt was logged)\n");
            aurora_test_event("SUDO result=fail errno=%d", e);
            return 1;
        }
    }
    aurora_test_event("SUDO result=ok uid=%u", (unsigned)getuid());
    setenv("USER", "root", 1);
    execvp(argv[i], &argv[i]);
    fprintf(stderr, "sudo: %s: %s\n", argv[i], strerror(errno));
    return 127;
}
