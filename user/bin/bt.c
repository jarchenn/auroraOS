/* bt: the Bluetooth command (2.1f). Talks to btd over the local socket
 * "bt" (user/bt/btproto.h).
 *
 *   bt status | devices        adapter and known devices
 *   bt power on|off
 *   bt scan [SECONDS]          discover nearby devices (default 10 s)
 *   bt pair ADDR | NAME        pair (shows the passkey to type on a keyboard)
 *   bt forget ADDR             remove a bond (and its keys)
 *   bt disconnect ADDR
 *   bt connect ADDR            connect a paired headset (2.2; it also reconnects by itself)
 *   bt audio                   the headset stream: codec settings, volume, packets, underruns (2.2)
 *   bt agent                   print pairing requests; answer passkey requests
 *   bt l2test ADDR [PSM LEN N] LE credit-based channel echo test
 *   bt wait PREFIX [SECONDS]   wait for an event line starting with PREFIX
 *   bt checkperm               check that other users cannot read the bonds */
#include "btproto.h"
#include "bondstore.h"
#include <aurora.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static long ms_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int simple(const char *req)
{
    char out[4096];
    if (bt_request(req, out, sizeof out, 5000)) {
        fprintf(stderr, "bt: the Bluetooth service (btd) is not running\n");
        return 1;
    }
    fputs(out, stdout);
    return strncmp(out, "error", 5) == 0;
}

/* Reads event lines for up to ms; calls fn for each; stops when fn returns != 0. */
static int events(int fd, long ms, int (*fn)(const char *line, void *ctx), void *ctx)
{
    char buf[1024];
    size_t len = 0;
    long deadline = ms_now() + ms;
    while (ms_now() < deadline) {
        struct pollfd p = { fd, POLLIN, 0 };
        poll(&p, 1, 200);
        ssize_t n = read(fd, buf + len, sizeof buf - 1 - len);
        if (n == 0)
            return -1;
        if (n < 0)
            continue;
        len += (size_t)n;
        buf[len] = 0;
        char *nl;
        while ((nl = strchr(buf, '\n'))) {
            *nl = 0;
            int r = 0;
            if (!strncmp(buf, "event ", 6))
                r = fn(buf + 6, ctx);
            size_t used = (size_t)(nl - buf) + 1;
            memmove(buf, nl + 1, len - used + 1);
            len -= used;
            if (r)
                return r;
        }
        if (len >= sizeof buf - 1)
            len = 0;
    }
    return 0;
}

static int print_device(const char *l, void *ctx)
{
    (void)ctx;
    if (!strncmp(l, "device ", 7))
        printf("  %s\n", l + 7);
    return 0;
}

static int scan(int seconds)
{
    int fd = bt_subscribe();
    if (fd < 0) {
        fprintf(stderr, "bt: the Bluetooth service (btd) is not running\n");
        return 1;
    }
    char out[256];
    bt_request("discover on", out, sizeof out, 3000);
    if (strncmp(out, "ok", 2)) {
        printf("bt: %s", out);
        close(fd);
        return 1;
    }
    printf("Scanning for %d s...\n", seconds);
    events(fd, seconds * 1000L, print_device, NULL);
    bt_request("discover off", out, sizeof out, 3000);
    close(fd);
    return 0;
}

struct pairctx {
    char addr[18];
    int result;
};

static int pair_events(const char *l, void *ctx)
{
    struct pairctx *p = ctx;
    char kw[24], a[18];
    if (sscanf(l, "%23s %17s", kw, a) != 2 || strcmp(a, p->addr))
        return 0;
    if (!strcmp(kw, "passkey")) {
        const char *pk = l + strlen("passkey ") + 18;
        printf("\n    Type %s on the keyboard, then press Enter.\n\n", pk);
    } else if (!strcmp(kw, "passkey-request")) {
        printf("Enter the passkey shown on the device: ");
        fflush(stdout);
        char line[32], req[64];
        if (fgets(line, sizeof line, stdin)) {
            snprintf(req, sizeof req, "passkey %s %ld", p->addr, strtol(line, NULL, 10));
            char out[64];
            bt_request(req, out, sizeof out, 3000);
        }
    } else if (!strcmp(kw, "confirm")) {
        printf("Does the device show %s? [y/n] ", l + strlen("confirm ") + 18);
        fflush(stdout);
        char line[16], req[64], out[64];
        bool yes = fgets(line, sizeof line, stdin) && (line[0] == 'y' || line[0] == 'Y');
        snprintf(req, sizeof req, "confirm %s %s", p->addr, yes ? "yes" : "no");
        bt_request(req, out, sizeof out, 3000);
    } else if (!strcmp(kw, "paired")) {
        printf("Paired: %s\n", l + 7);
    } else if (!strcmp(kw, "connected")) {
        printf("Connected: %s\n", l + 10);
        p->result = 0;
        return 1;
    } else if (!strcmp(kw, "pair-failed")) {
        printf("Pairing failed: %s\n", l + 12);
        p->result = 1;
        return 1;
    } else if (!strcmp(kw, "audio-failed")) { /* 2.2: paired, but no stream could be set up */
        printf("Paired, but the audio stream failed: %s\n", l + 13 + 18);
        p->result = 1;
        return 1;
    }
    return 0;
}

struct findctx {
    const char *name;
    char addr[18];
};

static int find_name(const char *l, void *ctx)
{
    struct findctx *f = ctx;
    char a[18], link[4], kind[12];
    int rssi, off = 0;
    if (strncmp(l, "device ", 7) || sscanf(l + 7, "%17s %3s %11s %d %n", a, link, kind, &rssi, &off) < 4 || !off)
        return 0;
    if (!strcmp(l + 7 + off, f->name)) {
        snprintf(f->addr, sizeof f->addr, "%s", a);
        return 1;
    }
    return 0;
}

static int pair(const char *target, int seconds)
{
    int fd = bt_subscribe();
    if (fd < 0) {
        fprintf(stderr, "bt: the Bluetooth service (btd) is not running\n");
        return 1;
    }
    struct pairctx p = { "", 2 };
    char out[256], req[96];
    if (strlen(target) == 17 && target[2] == ':') {
        snprintf(p.addr, sizeof p.addr, "%s", target);
    } else { /* a name: discover until it shows up */
        struct findctx f = { target, "" };
        bt_request("discover on", out, sizeof out, 3000);
        printf("Looking for \"%s\"...\n", target);
        events(fd, 30000, find_name, &f);
        if (!f.addr[0]) {
            printf("bt: no device named \"%s\" found\n", target);
            close(fd);
            return 1;
        }
        snprintf(p.addr, sizeof p.addr, "%s", f.addr);
        printf("Found %s\n", p.addr);
    }
    snprintf(req, sizeof req, "pair %s", p.addr);
    bt_request(req, out, sizeof out, 5000);
    if (strncmp(out, "ok", 2)) {
        printf("bt: %s", out);
        close(fd);
        return 1;
    }
    events(fd, seconds * 1000L, pair_events, &p);
    bt_request("discover off", out, sizeof out, 3000);
    close(fd);
    if (p.result == 2)
        printf("bt: pairing did not finish in %d s\n", seconds);
    return p.result != 0;
}

static int agent_events(const char *l, void *ctx)
{
    (void)ctx;
    printf("%s\n", l);
    fflush(stdout);
    return 0;
}

struct waitctx {
    const char *prefix;
};

static int wait_events(const char *l, void *ctx)
{
    struct waitctx *w = ctx;
    if (!strncmp(l, w->prefix, strlen(w->prefix))) {
        printf("%s\n", l);
        return 1;
    }
    return 0;
}

static int checkperm(void)
{
    char path[160];
    bt_store_path(BT_STORE_SYSTEM, 0, path, sizeof path);
    struct stat st, dst;
    int ok = 1;
    if (stat(path, &st) != 0) {
        printf("checkperm: %s missing (%s)\n", path, strerror(errno));
        return 1;
    }
    stat(BT_SYSTEM_STORE_DIR, &dst);
    printf("checkperm: file uid=%u mode=%o\n", (unsigned)st.st_uid, (unsigned)(st.st_mode & 0777));
    printf("checkperm: dir uid=%u mode=%o\n", (unsigned)dst.st_uid, (unsigned)(dst.st_mode & 0777));
    aurora_test_event("BT_CHECKPERM_MODES file_uid=%u file_mode=%o dir_uid=%u dir_mode=%o", (unsigned)st.st_uid,
                      (unsigned)(st.st_mode & 0777), (unsigned)dst.st_uid, (unsigned)(dst.st_mode & 0777));
    ok &= st.st_uid == 0 && (st.st_mode & 0077) == 0 && dst.st_uid == 0 && (dst.st_mode & 0077) == 0;
    pid_t pid = fork();
    if (pid == 0) {
        if (setuid(1000) != 0)
            _exit(3);
        int fd = open(path, O_RDONLY);
        int e = errno;
        int fd2 = open(BT_SYSTEM_STORE_DIR "/bonds.copy", O_WRONLY | O_CREAT, 0644);
        printf("checkperm: uid 1000 read: %s\n", fd < 0 ? strerror(e) : "ALLOWED");
        printf("checkperm: uid 1000 create: %s\n", fd2 < 0 ? "refused" : "ALLOWED");
        aurora_test_event("BT_CHECKPERM_USER read=%s create=%s", fd < 0 ? "refused" : "allowed",
                          fd2 < 0 ? "refused" : "allowed");
        _exit(fd < 0 && fd2 < 0 ? 0 : 1);
    }
    int stv = 1;
    waitpid(pid, &stv, 0);
    ok &= WIFEXITED(stv) && WEXITSTATUS(stv) == 0;
    printf("checkperm: %s\n", ok ? "ok" : "FAIL");
    aurora_test_event("BT_CHECKPERM ok=%d", ok);
    return !ok;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *cmd = argc > 1 ? argv[1] : "status";
    char req[128];
    if (!strcmp(cmd, "status") || !strcmp(cmd, "devices"))
        return simple("status");
    if (!strcmp(cmd, "power") && argc == 3) {
        snprintf(req, sizeof req, "power %s", argv[2]);
        return simple(req);
    }
    if (!strcmp(cmd, "scan"))
        return scan(argc > 2 ? atoi(argv[2]) : 10);
    if (!strcmp(cmd, "pair") && argc >= 3)
        return pair(argv[2], argc > 3 ? atoi(argv[3]) : 90);
    if (!strcmp(cmd, "audio")) { /* 2.2 */
        char out[2048];
        if (bt_request("audio", out, sizeof out, 5000)) {
            fprintf(stderr, "bt: the Bluetooth service (btd) is not running\n");
            return 1;
        }
        fputs(out, stdout);
        for (char *l = strtok(out, "\n"); l; l = strtok(NULL, "\n"))
            if (strcmp(l, "end"))
                aurora_test_event("BT_AUDIO %s", l); /* whole lines for the tests (the Terminal wraps them) */
        return 0;
    }
    if ((!strcmp(cmd, "forget") || !strcmp(cmd, "disconnect") || !strcmp(cmd, "connect")) && argc == 3) {
        snprintf(req, sizeof req, "%s %s", cmd, argv[2]);
        return simple(req);
    }
    if (!strcmp(cmd, "l2test") && argc >= 3) {
        snprintf(req, sizeof req, "l2test %s %s %s %s", argv[2], argc > 3 ? argv[3] : "0x81",
                 argc > 4 ? argv[4] : "300", argc > 5 ? argv[5] : "3");
        char out[128] = "";
        int n = argc > 5 ? atoi(argv[5]) : 3;
        for (int k = 0; k < n; k++) {
            for (int i = 0; i < 100; i++) { /* the channel opens first; one SDU at a time */
                if (bt_request(req, out, sizeof out, 3000))
                    return 1;
                if (strncmp(out, "pending", 7))
                    break;
                usleep(100000);
            }
            if (strncmp(out, "ok", 2))
                break;
        }
        fputs(out, stdout);
        return strncmp(out, "ok", 2) != 0;
    }
    if (!strcmp(cmd, "agent") || !strcmp(cmd, "wait")) {
        int fd = bt_subscribe();
        if (fd < 0) {
            fprintf(stderr, "bt: the Bluetooth service (btd) is not running\n");
            return 1;
        }
        if (!strcmp(cmd, "agent"))
            return events(fd, 24L * 3600 * 1000, agent_events, NULL) < 0;
        struct waitctx w = { argc > 2 ? argv[2] : "" };
        int r = events(fd, (argc > 3 ? atoi(argv[3]) : 30) * 1000L, wait_events, &w);
        return r == 1 ? 0 : 1;
    }
    if (!strcmp(cmd, "checkperm"))
        return checkperm();
    fprintf(stderr, "usage: bt status|power on|off|scan [s]|pair ADDR|NAME|forget ADDR|disconnect ADDR|connect ADDR|audio|agent|"
                    "l2test ADDR|wait PREFIX [s]|checkperm\n");
    return 2;
}
