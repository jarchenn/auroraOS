/* su: run a shell (or one command) as another user (1.3).
 *   su [-S] [USER] [-c COMMAND]
 * USER defaults to root. The kernel checks USER's password (SYS_AUTH su;
 * root needs none), rate limits failures and writes every attempt to the
 * audit log. -S reads the password from standard input instead of the
 * terminal. Becoming root this way is an elevation; root has no password
 * until one is set with `passwd root`, so `sudo` is the usual way. */
#include <aurora.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    bool from_stdin = false;
    const char *user = "root", *cmd = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-S"))
            from_stdin = true;
        else if (!strcmp(argv[i], "-c") && i + 1 < argc)
            cmd = argv[++i];
        else if (argv[i][0] != '-')
            user = argv[i];
        else {
            fprintf(stderr, "usage: su [-S] [USER] [-c COMMAND]\n");
            return 2;
        }
    }
    char pw[128] = "";
    if (getuid() != 0) {
        char prompt[64];
        snprintf(prompt, sizeof prompt, "Password for %s: ", user);
        if (aurora_read_password(prompt, pw, sizeof pw, from_stdin) <= 0) {
            fprintf(stderr, "su: no password given\n");
            return 1;
        }
    }
    struct aurora_account a;
    int r = aurora_auth(AURORA_AUTH_SU, user, pw, &a);
    memset(pw, 0, sizeof pw);
    if (r != 0) {
        if (errno == EAGAIN)
            fprintf(stderr, "su: too many failed attempts; wait a few seconds and try again\n");
        else if (errno == EPERM)
            fprintf(stderr, "su: not allowed here\n");
        else
            fprintf(stderr, "su: authentication failure\n");
        aurora_test_event("SU result=fail errno=%d user=%s", errno, user);
        return 1;
    }
    aurora_test_event("SU result=ok user=%s uid=%u", a.name, a.uid);
    setenv("HOME", a.home, 1);
    setenv("USER", a.name, 1);
    setenv("LOGNAME", a.name, 1);
    char *sh_argv[4] = { "sh", NULL, NULL, NULL };
    if (cmd) {
        sh_argv[1] = "-c";
        sh_argv[2] = (char *)cmd;
    }
    execv("/system/bin/sh", sh_argv);
    fprintf(stderr, "su: cannot run sh: %s\n", strerror(errno));
    return 1;
}
