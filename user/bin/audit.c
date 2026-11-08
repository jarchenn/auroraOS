/* audit: the security audit log (1.3).
 *   audit [show] [N]   the last N lines (default 20) of /home/.aurora/audit.log (root)
 *   audit stats        events written since boot, failures, last sequence number
 *   audit log TEXT     add a "user" event (tagged with your uid; 20 per minute)
 * The kernel writes the log; nobody, root included, can truncate, rename or
 * rewrite it from user space. */
#include <aurora.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int show(int n)
{
    static char buf[64 * 1024 + 1];
    size_t len = 0;
    const char *files[] = { "/home/.aurora/audit.log.1", "/home/.aurora/audit.log" };
    for (int k = 0; k < 2; k++) {
        FILE *f = fopen(files[k], "r");
        if (!f) {
            if (k == 1 && errno != ENOENT) {
                fprintf(stderr, "audit: %s: %s\n", files[k], strerror(errno));
                return 1;
            }
            continue;
        }
        if (len > sizeof buf / 2)
            len = 0; /* keep the newer file whole */
        len += fread(buf + len, 1, sizeof buf - 1 - len, f);
        fclose(f);
    }
    buf[len] = 0;
    int lines = 0;
    size_t start = len;
    while (start > 0) {
        if (buf[start - 1] == '\n' && start != len && ++lines >= n)
            break;
        start--;
    }
    fputs(buf + start, stdout);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "stats")) {
        struct aurora_audit_stats st;
        if (aurora_audit_stats(&st) != 0) {
            perror("audit");
            return 1;
        }
        printf("audit: %llu events since boot, %llu not stored, last seq %llu, %s\n",
               (unsigned long long)st.events, (unsigned long long)st.failures, (unsigned long long)st.seq,
               st.persistent ? "on the data disk" : "in RAM (no data disk)");
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "log")) {
        char text[160] = "";
        for (int i = 2; i < argc; i++) {
            strncat(text, argv[i], sizeof text - strlen(text) - 2);
            if (i + 1 < argc)
                strncat(text, " ", sizeof text - strlen(text) - 1);
        }
        if (aurora_audit(text) != 0) {
            fprintf(stderr, "audit: %s\n", errno == EAGAIN ? "too many events; try again in a minute" : strerror(errno));
            return 1;
        }
        return 0;
    }
    int n = 20;
    int a = argc >= 2 && !strcmp(argv[1], "show") ? 2 : 1;
    if (a < argc)
        n = atoi(argv[a]);
    return show(n > 0 ? n : 20);
}
