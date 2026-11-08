/* nslookup [-6] <name> [server[:port]]: DNS lookup through the kernel
 * resolver, using the configured server or the one given. -6 asks for
 * AAAA records (1.5); a server may be IPv4 (a.b.c.d[:port]) or IPv6
 * ([addr][:port]). */
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <arpa/inet.h>
#include <aurora.h>

static bool parse_server(const char *arg, struct aurora_sockaddr6 *sa)
{
    char host[64];
    unsigned port = 53;
    memset(sa, 0, sizeof *sa);
    if (arg[0] == '[') {
        const char *rb = strchr(arg, ']');
        if (!rb || (size_t)(rb - arg - 1) >= sizeof host)
            return false;
        memcpy(host, arg + 1, (size_t)(rb - arg - 1));
        host[rb - arg - 1] = 0;
        if (rb[1] == ':')
            port = (unsigned)atol(rb + 2);
    } else {
        snprintf(host, sizeof host, "%s", arg);
        char *colon = strchr(host, ':');
        if (colon && !strchr(colon + 1, ':')) {
            *colon = 0;
            port = (unsigned)atol(colon + 1);
        }
    }
    uint32_t v4;
    if (aurora_parse_ipv4(host, &v4)) {
        sa->family = AURORA_AF_INET;
        sa->addr[10] = sa->addr[11] = 0xff;
        memcpy(sa->addr + 12, &v4, 4);
    } else if (inet_pton(AF_INET6, host, sa->addr) == 1) {
        sa->family = AURORA_AF_INET6;
    } else {
        return false;
    }
    sa->port = (uint16_t)port;
    return true;
}

int main(int argc, char **argv)
{
    int ai = 1;
    bool v6 = false;
    if (argc > 1 && (!strcmp(argv[1], "-6") || !strcmp(argv[1], "-type=AAAA"))) {
        v6 = true;
        ai++;
    }
    if (argc <= ai) {
        printf("usage: nslookup [-6] <name> [server[:port]]\n");
        return 2;
    }
    const char *name = argv[ai];
    struct aurora_resolve opt;
    memset(&opt, 0, sizeof opt);
    opt.timeout_ms = 4000;
    if (argc > ai + 1 && !parse_server(argv[ai + 1], &opt.server)) {
        printf("nslookup: bad server address %s\n", argv[ai + 1]);
        return 2;
    }
    struct aurora_sockaddr6 out[8];
    int n = aurora_resolve2(name, v6 ? 28 : 1, out, 8, &opt);
    if (n <= 0) {
        printf("nslookup: %s: %s\n", name, errno == ENOENT ? "name not found" : strerror(errno));
        return 1;
    }
    for (int i = 0; i < n; i++) {
        char s[INET6_ADDRSTRLEN];
        if (v6)
            inet_ntop(AF_INET6, out[i].addr, s, sizeof s);
        else
            inet_ntop(AF_INET, out[i].addr + 12, s, sizeof s);
        printf("%s has %saddress %s\n", name, v6 ? "IPv6 " : "", s);
    }
    return 0;
}
