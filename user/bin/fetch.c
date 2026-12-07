/* fetch [-v] <http://host[:port]/path> [file]: HTTP/1.1 GET over the
 * kernel's TCP. Prints the status line and a summary (or saves the body to
 * a file). 1.5: IPv4 and IPv6 (http://[addr]:port/ and names with AAAA
 * records, through getaddrinfo); -v prints the addresses used. Plain HTTP
 * only: there is no TLS in this release line yet. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <aurora.h>

static uint32_t crc32_user(const uint8_t *p, size_t n, uint32_t crc)
{
    crc = ~crc;
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static char resp[65536 + 4096];

static void addr_text(const struct sockaddr *sa, char *buf, size_t cap)
{
    char h[INET6_ADDRSTRLEN];
    if (sa->sa_family == AF_INET6) {
        const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)sa;
        inet_ntop(AF_INET6, &in6->sin6_addr, h, sizeof h);
        snprintf(buf, cap, "[%s]:%u", h, ntohs(in6->sin6_port));
    } else {
        const struct sockaddr_in *in = (const struct sockaddr_in *)sa;
        inet_ntop(AF_INET, &in->sin_addr, h, sizeof h);
        snprintf(buf, cap, "%s:%u", h, ntohs(in->sin_port));
    }
}

/* Connects with a timeout: non-blocking connect, then poll. */
static int connect_timeout(int s, const struct sockaddr *sa, socklen_t len, int ms)
{
    int fl = fcntl(s, F_GETFL);
    fcntl(s, F_SETFL, fl | O_NONBLOCK);
    int r = connect(s, sa, len);
    if (r < 0 && errno == EINPROGRESS) {
        struct pollfd p = { s, POLLOUT, 0 };
        r = poll(&p, 1, ms);
        if (r == 0) {
            errno = ETIMEDOUT;
            r = -1;
        } else if (r > 0) {
            int err = 0;
            socklen_t el = sizeof err;
            getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &el);
            if (err) {
                errno = err;
                r = -1;
            } else {
                r = 0;
            }
        }
    }
    fcntl(s, F_SETFL, fl);
    return r;
}

int main(int argc, char **argv)
{
    /* 0.9g: HTTPS is handled by the TLS client; fetch execs it. */
    if (argc >= 2 && !strncmp(argv[1], "https://", 8)) {
        execv("/system/bin/https", argv);
        printf("fetch: cannot run the https client: %s\n", strerror(errno));
        return 1;
    }
    bool verbose = false;
    int ai = 1;
    if (argc > 1 && !strcmp(argv[1], "-v")) {
        verbose = true;
        ai++;
    }
    if (argc <= ai || strncmp(argv[ai], "http://", 7) != 0) {
        printf("usage: fetch [-v] http://host[:port]/path [save-to-file]\n");
        printf("       fetch https://host[:port]/path [save-to-file]  (TLS)\n");
        return 2;
    }
    const char *url = argv[ai];
    const char *save = argc > ai + 1 ? argv[ai + 1] : NULL;
    char host[128], hosthdr[140], path[200], portstr[8] = "80";
    const char *h = url + 7;
    const char *slash = strchr(h, '/');
    size_t hl = slash ? (size_t)(slash - h) : strlen(h);
    if (hl == 0 || hl >= sizeof host) {
        printf("fetch: bad URL\n");
        return 2;
    }
    memcpy(hosthdr, h, hl);
    hosthdr[hl] = 0;
    snprintf(path, sizeof path, "%s", slash ? slash : "/");
    const char *portp = NULL;
    if (hosthdr[0] == '[') {
        char *rb = strchr(hosthdr, ']');
        if (!rb) {
            printf("fetch: bad URL\n");
            return 2;
        }
        size_t n = (size_t)(rb - hosthdr - 1);
        memcpy(host, hosthdr + 1, n);
        host[n] = 0;
        if (rb[1] == ':')
            portp = rb + 2;
    } else {
        snprintf(host, sizeof host, "%s", hosthdr);
        char *colon = strchr(host, ':');
        if (colon) {
            *colon = 0;
            portp = colon + 1;
        }
    }
    if (portp)
        snprintf(portstr, sizeof portstr, "%s", portp);
    unsigned port = (unsigned)atol(portstr);
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_socktype = SOCK_STREAM;
    int g = getaddrinfo(host, portstr, &hints, &res);
    if (g) {
        printf("fetch: %s: %s\n", host, g == EAI_NONAME ? "name not found" : gai_strerror(g));
        return 1;
    }
    uint64_t t0 = aurora_uptime_ms();
    int s = -1, err = 0;
    for (struct addrinfo *a = res; a; a = a->ai_next) {
        s = socket(a->ai_family, a->ai_socktype, 0);
        if (s < 0) {
            err = errno;
            continue;
        }
        if (connect_timeout(s, a->ai_addr, a->ai_addrlen, 5000) == 0) {
            if (verbose) {
                char peer[64], self[64];
                struct sockaddr_storage ss;
                socklen_t sl = sizeof ss;
                getsockname(s, (struct sockaddr *)&ss, &sl);
                addr_text(a->ai_addr, peer, sizeof peer);
                addr_text((struct sockaddr *)&ss, self, sizeof self);
                printf("fetch: connected to %s from %s\n", peer, self);
            }
            break;
        }
        err = errno;
        close(s);
        s = -1;
    }
    freeaddrinfo(res);
    if (s < 0) {
        printf("fetch: connect %s:%u: %s\n", host, port, strerror(err));
        return 1;
    }
    char req[512];
    int n = snprintf(req, sizeof req, "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: Aurora-fetch/0.2\r\nConnection: close\r\n\r\n",
                     path, hosthdr);
    if (write(s, req, (size_t)n) != n) {
        printf("fetch: send failed\n");
        close(s);
        return 1;
    }
    size_t total = 0;
    long got = 0;
    while (total < sizeof resp) {
        struct pollfd p = { s, POLLIN, 0 };
        if (poll(&p, 1, 10000) == 0) {
            errno = ETIMEDOUT;
            got = -1;
            break;
        }
        got = read(s, resp + total, sizeof resp - total);
        if (got <= 0)
            break;
        total += (size_t)got;
    }
    close(s);
    if (got < 0 && total == 0) {
        printf("fetch: receive: %s\n", strerror(errno));
        return 1;
    }
    /* Split headers and body. */
    size_t hdr_end = 0;
    for (size_t i = 0; i + 3 < total; i++)
        if (resp[i] == '\r' && resp[i + 1] == '\n' && resp[i + 2] == '\r' && resp[i + 3] == '\n') {
            hdr_end = i + 4;
            break;
        }
    if (!hdr_end) {
        printf("fetch: malformed response (%zu bytes)\n", total);
        return 1;
    }
    char status[96];
    size_t sl = 0;
    while (sl < sizeof status - 1 && resp[sl] != '\r')
        status[sl] = resp[sl], sl++;
    status[sl] = 0;
    size_t body = total - hdr_end;
    uint32_t crc = crc32_user((const uint8_t *)resp + hdr_end, body, 0);
    printf("%s\n", status);
    printf("fetch: %zu body bytes in %llu ms, crc32 %08x\n", body, (unsigned long long)(aurora_uptime_ms() - t0), crc);
    if (save) {
        int fd = open(save, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0 || write(fd, resp + hdr_end, body) != (long)body) {
            printf("fetch: cannot save to %s: %s\n", save, strerror(errno));
            return 1;
        }
        close(fd);
        printf("fetch: saved to %s\n", save);
    } else {
        size_t show = body < 300 ? body : 300;
        write(1, resp + hdr_end, show);
        if (show && resp[hdr_end + show - 1] != '\n')
            printf("\n");
        if (show < body)
            printf("... (%zu more bytes)\n", body - show);
    }
    /* "HTTP/1.x 200 ..." */
    return strncmp(status, "HTTP/1.", 7) == 0 && strncmp(status + 8, " 200", 4) == 0 ? 0 : 1;
}
