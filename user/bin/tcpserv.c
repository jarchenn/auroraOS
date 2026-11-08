/* tcpserv [-4|-6] [-n N] PORT: a TCP echo server (1.5, listen/accept).
 * Default: one dual-stack socket on [::]:PORT (IPv4 clients appear as
 * ::ffff:a.b.c.d); -4 listens on 0.0.0.0, -6 on [::] with IPV6_V6ONLY.
 * Serves one connection at a time, echoing everything back; prints a line
 * per connection with the byte count and CRC-32 of what it received.
 * -n N exits after N connections. */
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <aurora.h>

static void peer_text(const struct sockaddr_storage *ss, char *buf, size_t cap)
{
    char h[INET6_ADDRSTRLEN];
    if (ss->ss_family == AF_INET6) {
        const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)ss;
        inet_ntop(AF_INET6, &in6->sin6_addr, h, sizeof h);
        snprintf(buf, cap, "[%s]:%u", h, ntohs(in6->sin6_port));
    } else {
        const struct sockaddr_in *in = (const struct sockaddr_in *)ss;
        inet_ntop(AF_INET, &in->sin_addr, h, sizeof h);
        snprintf(buf, cap, "%s:%u", h, ntohs(in->sin_port));
    }
}

int main(int argc, char **argv)
{
    int fam = AF_INET6, v6only = 0;
    long limit = -1;
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "-4"))
            fam = AF_INET;
        else if (!strcmp(argv[i], "-6"))
            v6only = 1;
        else if (!strcmp(argv[i], "-n") && i + 1 < argc)
            limit = atol(argv[++i]);
        else
            break;
    }
    if (i >= argc) {
        printf("usage: tcpserv [-4|-6] [-n N] PORT\n");
        return 2;
    }
    int port = atoi(argv[i]);
    int s = socket(fam, SOCK_STREAM, 0);
    if (s < 0) {
        printf("tcpserv: socket: %s\n", strerror(errno));
        return 1;
    }
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (fam == AF_INET6)
        setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof v6only);
    struct sockaddr_storage ss;
    memset(&ss, 0, sizeof ss);
    socklen_t sl;
    if (fam == AF_INET) {
        struct sockaddr_in *in = (struct sockaddr_in *)&ss;
        in->sin_family = AF_INET;
        in->sin_port = htons((uint16_t)port);
        sl = sizeof *in;
    } else {
        struct sockaddr_in6 *in6 = (struct sockaddr_in6 *)&ss;
        in6->sin6_family = AF_INET6;
        in6->sin6_port = htons((uint16_t)port);
        sl = sizeof *in6;
    }
    if (bind(s, (struct sockaddr *)&ss, sl) < 0) {
        printf("tcpserv: bind: %s\n", strerror(errno));
        return 1;
    }
    if (listen(s, 8) < 0) {
        printf("tcpserv: listen: %s\n", strerror(errno));
        return 1;
    }
    printf("tcpserv: listening on %s port %d%s\n", fam == AF_INET ? "0.0.0.0" : "[::]", port,
           fam == AF_INET6 ? (v6only ? " (IPv6 only)" : " (dual-stack)") : "");
    fflush(stdout);
    static char buf[16384];
    for (long served = 0; limit < 0 || served < limit; served++) {
        struct sockaddr_storage peer;
        socklen_t pl = sizeof peer;
        int c = accept(s, (struct sockaddr *)&peer, &pl);
        if (c < 0) {
            printf("tcpserv: accept: %s\n", strerror(errno));
            return 1;
        }
        char who[80];
        peer_text(&peer, who, sizeof who);
        printf("tcpserv: accepted %s\n", who);
        fflush(stdout);
        unsigned long long total = 0;
        uint32_t crc = 0;
        for (;;) {
            ssize_t n = read(c, buf, sizeof buf);
            if (n <= 0)
                break;
            crc = crc32_update(crc, buf, (size_t)n);
            total += (unsigned long long)n;
            for (ssize_t o = 0; o < n;) {
                ssize_t w = write(c, buf + o, (size_t)(n - o));
                if (w <= 0)
                    break;
                o += w;
            }
        }
        struct aurora_tcpinfo ti;
        socklen_t tl = sizeof ti;
        if (getsockopt(c, IPPROTO_TCP, TCP_INFO, &ti, &tl) == 0)
            printf("tcpserv: tcpinfo %s mss=%u snd_wscale=%u rcv_wscale=%u sack=%u retransmits=%llu "
                   "fast_retransmits=%llu sack_retransmits=%llu timeouts=%llu ooo=%llu srtt=%u rto=%u\n",
                   who, ti.mss, ti.snd_wscale, ti.rcv_wscale, ti.sack_ok, (unsigned long long)ti.retransmits,
                   (unsigned long long)ti.fast_retransmits, (unsigned long long)ti.sacked_retransmits,
                   (unsigned long long)ti.timeouts, (unsigned long long)ti.ooo_segments, ti.srtt_ms, ti.rto_ms);
        close(c);
        printf("tcpserv: closed %s bytes=%llu crc=%08x\n", who, total, crc);
        fflush(stdout);
    }
    close(s);
    return 0;
}
