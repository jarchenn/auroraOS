/* lp (2.4): prints files on an IPP printer (Print-Job over HTTP, RFC
 * 8010/8011; user/print/ipp.c).
 *
 *   lp [-d ipp://host[:port]/path] FILE...
 *   lp -s ipp://host[:port]/path     remembers the printer in ~/.printer
 *
 * The document goes as it is (text/plain for text files, else
 * application/octet-stream): the printer does the rendering, as with
 * IPP Everywhere printers. Notes and the Code editor print with Ctrl+P
 * through this program. No TLS (ipps://) yet. */
#include "../print/ipp.h"
#include <aurora.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *printer_file(void)
{
    static char p[160];
    const char *h = getenv("HOME");
    snprintf(p, sizeof p, "%s/.printer", h && h[0] ? h : "/home");
    return p;
}

static bool is_text(const char *path)
{
    static const char *const ext[] = { ".txt", ".c", ".h", ".md", ".py", ".lua", ".sh", ".conf", ".json" };
    const char *dot = strrchr(path, '.');
    for (size_t i = 0; dot && i < sizeof ext / sizeof ext[0]; i++)
        if (!strcasecmp(dot, ext[i]))
            return true;
    return false;
}

static bool send_all(int s, const void *p, size_t n)
{
    const uint8_t *b = p;
    while (n) {
        long r = aurora_send(s, b, n);
        if (r <= 0)
            return false;
        b += r;
        n -= (size_t)r;
    }
    return true;
}

static int print_file(const char *uri, const char *path)
{
    char host[128], rpath[256];
    uint16_t port;
    if (!ipp_split_uri(uri, host, sizeof host, &port, rpath, sizeof rpath)) {
        fprintf(stderr, "lp: %s is not an ipp:// printer address\n", uri);
        return 1;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode)) {
        fprintf(stderr, "lp: %s: %s\n", path, fd < 0 ? strerror(errno) : "not a regular file");
        if (fd >= 0)
            close(fd);
        return 1;
    }
    const char *user = getenv("USER");
    const char *base = strrchr(path, '/');
    static uint8_t ipp[4096];
    size_t hl = ipp_print_job(ipp, sizeof ipp, (uint32_t)getpid(), uri, user && user[0] ? user : "aurora",
                              base ? base + 1 : path, is_text(path) ? "text/plain" : "application/octet-stream");
    uint32_t ip;
    int s = -1;
    if (!hl || aurora_resolve(host, &ip, 4000) || (s = aurora_socket(AURORA_SOCK_TCP)) < 0 ||
        aurora_connect(s, ip, port, 8000)) {
        fprintf(stderr, "lp: cannot reach the printer %s:%u: %s\n", host, port, strerror(errno));
        if (s >= 0)
            close(s);
        close(fd);
        return 1;
    }
    char http[512];
    int n = snprintf(http, sizeof http,
                     "POST %s HTTP/1.1\r\nHost: %s:%u\r\nContent-Type: application/ipp\r\nContent-Length: %llu\r\n"
                     "Connection: close\r\n\r\n",
                     rpath, host, port, (unsigned long long)(hl + (uint64_t)st.st_size));
    bool ok = send_all(s, http, (size_t)n) && send_all(s, ipp, hl);
    static uint8_t buf[16384];
    uint64_t sent = 0;
    long got;
    while (ok && (got = read(fd, buf, sizeof buf)) > 0) {
        ok = send_all(s, buf, (size_t)got);
        sent += (uint64_t)got;
    }
    close(fd);
    if (!ok || sent != (uint64_t)st.st_size) {
        fprintf(stderr, "lp: sending %s failed after %llu bytes\n", path, (unsigned long long)sent);
        close(s);
        return 1;
    }
    /* the reply: HTTP status, headers, then the IPP response */
    size_t have = 0;
    for (;;) {
        long r = aurora_recv(s, buf + have, sizeof buf - 1 - have, 15000);
        if (r <= 0)
            break;
        have += (size_t)r;
        if (have == sizeof buf - 1)
            break;
    }
    close(s);
    buf[have] = 0;
    int code = 0;
    sscanf((char *)buf, "HTTP/1.%*d %d", &code);
    uint8_t *body = (uint8_t *)strstr((char *)buf, "\r\n\r\n");
    struct ipp_response rsp;
    if (code != 200 || !body || !ipp_parse_response(body + 4, have - (size_t)(body + 4 - buf), &rsp)) {
        fprintf(stderr, "lp: the printer answered HTTP %d without a valid IPP response\n", code);
        return 1;
    }
    if (rsp.status > 0x00FF) {
        fprintf(stderr, "lp: the printer refused the job: status 0x%04x %s\n", rsp.status, rsp.message);
        return 1;
    }
    printf("lp: request id is %d (%llu bytes of %s to %s)\n", rsp.job_id, (unsigned long long)sent, path, uri);
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    char uri[300] = "";
    int i = 1;
    if (argc == 3 && !strcmp(argv[1], "-s")) {
        FILE *f = fopen(printer_file(), "w");
        if (!f || fprintf(f, "%s\n", argv[2]) < 0 || fclose(f)) {
            fprintf(stderr, "lp: cannot write %s\n", printer_file());
            return 1;
        }
        printf("lp: default printer %s\n", argv[2]);
        return 0;
    }
    if (argc > 2 && !strcmp(argv[1], "-d")) {
        snprintf(uri, sizeof uri, "%s", argv[2]);
        i = 3;
    } else {
        FILE *f = fopen(printer_file(), "r");
        if (f) {
            if (fgets(uri, sizeof uri, f))
                uri[strcspn(uri, "\r\n")] = 0;
            fclose(f);
        }
    }
    if (i >= argc) {
        fprintf(stderr, "usage: lp [-d ipp://host[:port]/path] FILE...\n       lp -s ipp://host[:port]/path\n");
        return 2;
    }
    if (!uri[0]) {
        fprintf(stderr, "lp: no printer: use -d URI, or lp -s URI to choose one\n");
        return 1;
    }
    int rc = 0;
    for (; i < argc; i++)
        rc |= print_file(uri, argv[i]);
    return rc;
}
