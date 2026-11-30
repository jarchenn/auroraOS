/* sshd: starts the SSH server, Dropbear (D-SSH-4). init runs it when
 * /home/.system/ssh/config says `enabled yes` (`systemctl enable ssh`)
 * and restarts it when it exits. It
 *   - creates /home/.system/ssh (root, 0700) on the data disk,
 *   - generates the host keys (Ed25519 and ECDSA P-256, root, 0600) once,
 *     the first time the service starts,
 *   - starts /system/bin/dropbear in the foreground with the settings of
 *     the config file (one `key value` per line, # comments):
 *       port N                      default 22
 *       permit_root_login no|yes|prohibit-password   default no
 *       password_authentication yes|no               default yes
 * Root only. Dropbear logs to the console (init's standard error: Aurora
 * has no syslog, so Dropbear is built without it). */
#include <errno.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

#define DIR "/home/.system/ssh"
#define CONF DIR "/config"

static int keygen(const char *type, const char *path)
{
    if (access(path, F_OK) == 0)
        return 0;
    char *av[] = { "dropbearkey", "-t", (char *)type, "-f", (char *)path, NULL };
    pid_t pid;
    int st;
    if (posix_spawn(&pid, "/system/bin/dropbearkey", NULL, NULL, av, environ) != 0 || waitpid(pid, &st, 0) != pid ||
        !WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        fprintf(stderr, "sshd: cannot generate the %s host key\n", type);
        return -1;
    }
    chmod(path, 0600);
    printf("sshd: generated the %s host key %s\n", type, path);
    return 0;
}

int main(void)
{
    if (getuid() != 0) {
        fprintf(stderr, "sshd: must be run as root\n");
        return 1;
    }
    /* init ignores these; the server and the sessions it starts must not. */
    signal(SIGHUP, SIG_DFL);
    signal(SIGINT, SIG_DFL);
    signal(SIGTERM, SIG_DFL);
    mkdir("/home/.system", 0700);
    if (mkdir(DIR, 0700) != 0 && errno != EEXIST) {
        fprintf(stderr, "sshd: %s: %s\n", DIR, strerror(errno));
        return 1;
    }
    chmod(DIR, 0700);

    char port[8] = "22", root[24] = "no", password[8] = "yes", line[128], k[40], v[40];
    FILE *f = fopen(CONF, "r");
    while (f && fgets(line, sizeof line, f)) {
        if (sscanf(line, " %39s %39s", k, v) != 2 || k[0] == '#')
            continue;
        if (!strcmp(k, "port") && atoi(v) > 0 && atoi(v) < 65536)
            snprintf(port, sizeof port, "%d", atoi(v));
        else if (!strcmp(k, "permit_root_login") &&
                 (!strcmp(v, "no") || !strcmp(v, "yes") || !strcmp(v, "prohibit-password")))
            snprintf(root, sizeof root, "%s", v);
        else if (!strcmp(k, "password_authentication") && (!strcmp(v, "yes") || !strcmp(v, "no")))
            snprintf(password, sizeof password, "%s", v);
    }
    if (f)
        fclose(f);

    if (keygen("ed25519", DIR "/dropbear_ed25519_host_key") || keygen("ecdsa", DIR "/dropbear_ecdsa_host_key"))
        return 1;

    char *av[16];
    int n = 0;
    av[n++] = "dropbear";
    av[n++] = "-F"; /* foreground: init supervises it */
    av[n++] = "-p";
    av[n++] = port;
    av[n++] = "-r";
    av[n++] = DIR "/dropbear_ed25519_host_key";
    av[n++] = "-r";
    av[n++] = DIR "/dropbear_ecdsa_host_key";
    if (!strcmp(root, "no"))
        av[n++] = "-w";
    else if (!strcmp(root, "prohibit-password"))
        av[n++] = "-g";
    if (!strcmp(password, "no"))
        av[n++] = "-s";
    av[n] = NULL;
    printf("sshd: starting Dropbear on port %s (root login: %s, passwords: %s)\n", port, root, password);
    fflush(stdout);
    execv("/system/bin/dropbear", av);
    fprintf(stderr, "sshd: /system/bin/dropbear: %s\n", strerror(errno));
    return 127;
}
