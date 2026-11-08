/* ping [-6] <host|ip> [count]: ICMP / ICMPv6 echo through the kernel's
 * network stack. An IPv6 address, or -6 with a name (AAAA), uses ICMPv6. */
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <aurora.h>

int main(int argc, char **argv)
{
    int ai = 1;
    bool v6 = false;
    if (argc > 1 && !strcmp(argv[1], "-6")) {
        v6 = true;
        ai++;
    }
    if (argc <= ai) {
        printf("usage: ping [-6] <host|ip> [count]\n");
        return 2;
    }
    const char *host = argv[ai];
    long count = argc > ai + 1 ? atol(argv[ai + 1]) : 4;
    struct aurora_sockaddr6 dst;
    memset(&dst, 0, sizeof dst);
    char ipstr[INET6_ADDRSTRLEN];
    uint32_t ip = 0;
    if (inet_pton(AF_INET6, host, dst.addr) == 1)
        v6 = true;
    if (v6) {
        dst.family = AURORA_AF_INET6;
        if (inet_pton(AF_INET6, host, dst.addr) != 1) {
            struct aurora_resolve opt;
            memset(&opt, 0, sizeof opt);
            opt.timeout_ms = 3000;
            if (aurora_resolve2(host, 28, &dst, 1, &opt) < 1) {
                printf("ping: %s: %s\n", host, errno == ENOENT ? "name not found" : strerror(errno));
                return 1;
            }
            dst.family = AURORA_AF_INET6;
        }
        inet_ntop(AF_INET6, dst.addr, ipstr, sizeof ipstr);
    } else {
        int r = aurora_resolve(host, &ip, 3000);
        if (r) {
            printf("ping: %s: %s\n", host, errno == ENOENT ? "name not found" : strerror(errno));
            return 1;
        }
        aurora_format_ipv4(ip, ipstr, sizeof ipstr);
    }
    printf("PING %s (%s)\n", host, ipstr);
    int received = 0;
    for (long i = 1; i <= count; i++) {
        long rtt = v6 ? aurora_ping6(&dst, (uint16_t)i, 2000) : aurora_ping(ip, (uint16_t)i, 2000);
        if (rtt >= 0) {
            printf("reply from %s: seq=%ld time=%ld ms\n", ipstr, i, rtt);
            received++;
        } else {
            printf("seq=%ld: %s\n", i, strerror(errno));
        }
        if (i < count)
            usleep(500000);
    }
    printf("--- %s: %ld sent, %d received ---\n", ipstr, count, received);
    return received ? 0 : 1;
}
