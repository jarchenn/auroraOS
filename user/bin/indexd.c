/* indexd (2.4): the file-search index of a session (D-2.4-4).
 *
 *   indexd                 the service: scans the file system the user can
 *                          see, keeps the index current from /dev/fsevents,
 *                          answers queries on the local socket "search.<uid>"
 *   indexd query TEXT      prints the paths whose file name contains TEXT
 *   indexd probe PATH      creates PATH and reports how long (guest time,
 *                          CLOCK_MONOTONIC_RAW) until a query finds it
 *
 * The display server starts the service at login as the session user.
 * A query carries a key from ~/.searchkey (mode 0600, written by the
 * service), so other users cannot ask this user's index (local sockets
 * have no peer credentials). Matching: the file name contains the query,
 * case-insensitively; names starting with it come first. /dev and
 * /snapshots are not indexed. */
#include <aurora.h>
#include <aurora09.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MAX_ENTRIES 20000
#define MAX_RESULTS 200
#define MAX_CLIENTS 8
#define REPLY_MAX 60000
#define KEY_LEN 32

static char **paths;
static int npaths;
static char key[KEY_LEN + 1];
static unsigned long long scans, events, rescans;

static const char *home(void)
{
    const char *h = getenv("HOME");
    return h && h[0] ? h : "/home";
}

static void key_path(char *out, size_t cap) { snprintf(out, cap, "%s/.searchkey", home()); }

static void sock_name(char *out, size_t cap) { snprintf(out, cap, "search.%u", (unsigned)getuid()); }

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(5 /* CLOCK_MONOTONIC_RAW: HPET, D-2.2-11 */, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

/* ---- the index ------------------------------------------------------------------ */

static bool skipped(const char *p)
{
    return !strcmp(p, "/dev") || !strncmp(p, "/dev/", 5) || !strcmp(p, "/snapshots") || !strncmp(p, "/snapshots/", 11);
}

static int find(const char *p)
{
    for (int i = 0; i < npaths; i++)
        if (!strcmp(paths[i], p))
            return i;
    return -1;
}

static void add(const char *p)
{
    if (skipped(p) || npaths >= MAX_ENTRIES || find(p) >= 0)
        return;
    char *c = strdup(p);
    if (c)
        paths[npaths++] = c;
}

/* p and everything below it */
static void remove_tree(const char *p)
{
    size_t l = strlen(p);
    for (int i = 0; i < npaths;) {
        if (!strcmp(paths[i], p) || (!strncmp(paths[i], p, l) && (paths[i][l] == '/' || l == 1))) {
            free(paths[i]);
            paths[i] = paths[--npaths];
        } else {
            i++;
        }
    }
}

static void scan(const char *dir, int depth)
{
    if (skipped(dir) || depth > 24)
        return;
    DIR *d = opendir(dir);
    if (!d)
        return;
    struct dirent *e;
    char p[512];
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        snprintf(p, sizeof p, "%s%s%s", dir, strcmp(dir, "/") ? "/" : "", e->d_name);
        add(p);
        struct stat st;
        if (stat(p, &st) == 0 && S_ISDIR(st.st_mode))
            scan(p, depth + 1);
    }
    closedir(d);
}

static void add_tree(const char *p)
{
    struct stat st;
    if (stat(p, &st) != 0)
        return;
    if (strcmp(p, "/"))
        add(p);
    if (S_ISDIR(st.st_mode))
        scan(p, 0);
}

static void full_scan(void)
{
    for (int i = 0; i < npaths; i++)
        free(paths[i]);
    npaths = 0;
    scan("/", 0);
    scans++;
}

/* One line of /dev/fsevents: seq TAB op TAB path [TAB path2]. */
static void event(char *ln)
{
    char *f[4] = { 0 };
    int n = 0;
    for (char *s = ln; n < 4; n++) {
        f[n] = s;
        char *t = strchr(s, '\t');
        if (!t) {
            n++;
            break;
        }
        *t = 0;
        s = t + 1;
    }
    if (n < 3)
        return;
    events++;
    const char *op = f[1], *a = f[2];
    if (!strcmp(op, "create"))
        add(a);
    else if (!strcmp(op, "mkdir"))
        add_tree(a);
    else if (!strcmp(op, "remove"))
        remove_tree(a);
    else if (!strcmp(op, "rename") && n >= 4) {
        remove_tree(a);
        add_tree(f[3]);
    } else if (!strcmp(op, "rescan")) {
        remove_tree(a);
        add_tree(a);
        rescans++;
    } else if (!strcmp(op, "dropped")) {
        full_scan();
    }
}

static void read_events(int fd)
{
    static char buf[8192];
    long n = read(fd, buf, sizeof buf - 1);
    if (n <= 0)
        return;
    buf[n] = 0;
    for (char *s = buf; *s;) {
        char *nl = strchr(s, '\n');
        if (!nl)
            break;
        *nl = 0;
        event(s);
        s = nl + 1;
    }
}

static const char *base(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

static int by_rank_q;
static const char *rank_q;

static int cmp(const void *a, const void *b)
{
    const char *pa = *(const char *const *)a, *pb = *(const char *const *)b;
    int ra = strncasecmp(base(pa), rank_q, (size_t)by_rank_q) != 0, rb = strncasecmp(base(pb), rank_q, (size_t)by_rank_q) != 0;
    return ra != rb ? ra - rb : strcmp(pa, pb);
}

/* The reply to a query: newline-separated paths. */
static size_t answer(const char *q, char *out, size_t cap)
{
    static const char *hits[MAX_ENTRIES];
    int nh = 0;
    size_t ql = strlen(q);
    if (!ql)
        return 0;
    for (int i = 0; i < npaths; i++) {
        const char *b = base(paths[i]);
        for (const char *s = b; *s; s++)
            if (!strncasecmp(s, q, ql)) {
                hits[nh++] = paths[i];
                break;
            }
    }
    rank_q = q;
    by_rank_q = (int)ql;
    qsort(hits, (size_t)nh, sizeof hits[0], cmp);
    size_t n = 0;
    for (int i = 0; i < nh && i < MAX_RESULTS; i++) {
        size_t l = strlen(hits[i]);
        if (n + l + 1 >= cap)
            break;
        memcpy(out + n, hits[i], l);
        out[n + l] = '\n';
        n += l + 1;
    }
    return n;
}

static void serve(int c)
{
    static char req[512], out[REPLY_MAX];
    long n = read(c, req, sizeof req - 1);
    if (n <= 0)
        return;
    req[n] = 0;
    size_t len = 0;
    if ((size_t)n > KEY_LEN && !memcmp(req, key, KEY_LEN) && req[KEY_LEN] == ' ') {
        if (!strcmp(req + KEY_LEN + 1, "\x01stats"))
            len = (size_t)snprintf(out, sizeof out, "entries=%d scans=%llu events=%llu rescans=%llu\n", npaths, scans,
                                   events, rescans);
        else
            len = answer(req + KEY_LEN + 1, out, sizeof out);
    } else {
        len = (size_t)snprintf(out, sizeof out, "!denied\n");
    }
    if (write(c, out, len ? len : 1) < 0) /* an empty message is "no results" */
        return;
}

static int service(void)
{
    char name[48];
    sock_name(name, sizeof name);
    int lfd = aurora_local_listen(name, 8, O_CLOEXEC | O_NONBLOCK);
    if (lfd < 0) {
        fprintf(stderr, "indexd: cannot listen on %s: %s\n", name, strerror(errno));
        return 1; /* one per user (a second login of the same user) */
    }
    /* The key: random, readable by this user only. An existing key file
     * (this user's, mode 0600, KEY_LEN hex digits) is kept, so /home does not
     * change on every login (final integration: upgrade_test saw .searchkey
     * change across a reboot as a changed user file). */
    char kp[256];
    key_path(kp, sizeof kp);
    struct stat ks;
    int ofd = open(kp, O_RDONLY | O_CLOEXEC);
    bool reuse = ofd >= 0 && fstat(ofd, &ks) == 0 && S_ISREG(ks.st_mode) && ks.st_uid == getuid() &&
                 (ks.st_mode & 0777) == 0600 && ks.st_size == KEY_LEN && read(ofd, key, KEY_LEN) == KEY_LEN;
    for (int i = 0; reuse && i < KEY_LEN; i++)
        reuse = (key[i] >= '0' && key[i] <= '9') || (key[i] >= 'a' && key[i] <= 'f');
    if (ofd >= 0)
        close(ofd);
    if (reuse)
        goto keyed;
    uint8_t raw[KEY_LEN / 2];
    if (aurora_getrandom(raw, sizeof raw, 0) != (long)sizeof raw)
        return 1;
    for (int i = 0; i < KEY_LEN / 2; i++)
        snprintf(key + 2 * i, 3, "%02x", raw[i]);
    unlink(kp);
    int kfd = open(kp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (kfd < 0 || write(kfd, key, KEY_LEN) != KEY_LEN) {
        fprintf(stderr, "indexd: cannot write %s: %s\n", kp, strerror(errno));
        return 1;
    }
    close(kfd);
keyed:
    key[KEY_LEN] = 0;
    paths = calloc(MAX_ENTRIES, sizeof *paths);
    int efd = open("/dev/fsevents", O_RDONLY | O_CLOEXEC | O_NONBLOCK); /* before the scan: nothing is missed */
    if (!paths || efd < 0) {
        fprintf(stderr, "indexd: /dev/fsevents: %s\n", strerror(errno));
        return 1;
    }
    uint64_t t0 = now_ms();
    full_scan();
    printf("indexd: %d entries indexed in %llu ms (uid %u)\n", npaths, (unsigned long long)(now_ms() - t0),
           (unsigned)getuid());
    fflush(stdout);
    int clients[MAX_CLIENTS];
    for (int i = 0; i < MAX_CLIENTS; i++)
        clients[i] = -1;
    for (;;) {
        struct pollfd p[2 + MAX_CLIENTS];
        p[0].fd = efd;
        p[0].events = POLLIN;
        p[1].fd = lfd;
        p[1].events = POLLIN;
        for (int i = 0; i < MAX_CLIENTS; i++) {
            p[2 + i].fd = clients[i];
            p[2 + i].events = POLLIN;
        }
        if (poll(p, 2 + MAX_CLIENTS, -1) < 0 && errno != EINTR)
            return 1;
        if (p[0].revents)
            read_events(efd);
        if (p[1].revents) {
            int c = aurora_accept(lfd, O_CLOEXEC | O_NONBLOCK);
            int slot = -1;
            for (int i = 0; i < MAX_CLIENTS && c >= 0 && slot < 0; i++)
                if (clients[i] < 0)
                    slot = i;
            if (slot >= 0)
                clients[slot] = c;
            else if (c >= 0)
                close(c);
        }
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (clients[i] < 0 || !p[2 + i].revents)
                continue;
            if (p[2 + i].revents & (POLLHUP | POLLERR)) {
                close(clients[i]);
                clients[i] = -1;
                continue;
            }
            read_events(efd); /* answer from the newest state */
            serve(clients[i]);
        }
    }
}

/* ---- the client side ------------------------------------------------------------- */

static int ask(const char *q, char *out, size_t cap)
{
    char kp[256], k[KEY_LEN + 1] = "", name[48];
    key_path(kp, sizeof kp);
    sock_name(name, sizeof name);
    int kfd = open(kp, O_RDONLY | O_CLOEXEC);
    if (kfd < 0 || read(kfd, k, KEY_LEN) != KEY_LEN) {
        if (kfd >= 0)
            close(kfd);
        return -1;
    }
    close(kfd);
    int s = aurora_local_connect(name, O_CLOEXEC);
    if (s < 0)
        return -1;
    char req[512];
    int l = snprintf(req, sizeof req, "%s %s", k, q);
    long n = -1;
    if (write(s, req, (size_t)l) == l)
        n = read(s, out, cap - 1);
    close(s);
    if (n < 0)
        return -1;
    out[n] = 0;
    if (n == 1 && out[0] != '\n' && out[0] != '/')
        out[0] = 0;
    return (int)n;
}

static bool has_line(const char *text, const char *line)
{
    size_t l = strlen(line);
    for (const char *s = text; (s = strstr(s, line)); s++)
        if ((s == text || s[-1] == '\n') && (s[l] == '\n' || !s[l]))
            return true;
    return false;
}

int main(int argc, char **argv)
{
    static char out[REPLY_MAX + 1];
    if (argc == 1)
        return service();
    if (argc == 3 && !strcmp(argv[1], "query")) {
        if (ask(argv[2], out, sizeof out) < 0) {
            fprintf(stderr, "indexd: the search service is not running\n");
            return 1;
        }
        fputs(out, stdout);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "stats")) {
        if (ask("\x01stats", out, sizeof out) < 0)
            return 1;
        fputs(out, stdout);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "probe")) {
        const char *path = argv[2];
        if (ask("\x01stats", out, sizeof out) < 0) {
            fprintf(stderr, "indexd: the search service is not running\n");
            return 1;
        }
        uint64_t t0 = now_ms();
        int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
        if (fd < 0 || write(fd, "probe\n", 6) != 6) {
            fprintf(stderr, "indexd: cannot create %s: %s\n", path, strerror(errno));
            return 1;
        }
        close(fd);
        int tries = 0;
        for (;;) {
            tries++;
            if (ask(base(path), out, sizeof out) >= 0 && has_line(out, path)) {
                printf("indexd: probe found %s after %llu ms guest time (%d queries)\n", path,
                       (unsigned long long)(now_ms() - t0), tries);
                return 0;
            }
            if (now_ms() - t0 > 30000) {
                printf("indexd: probe did not find %s within 30000 ms\n", path);
                return 1;
            }
            usleep(5000);
        }
    }
    fprintf(stderr, "usage: indexd [query TEXT | probe PATH | stats]\n");
    return 2;
}
