/* netwait [-4|-6] [SECONDS]: waits until the network is configured (1.5).
 * -4: an IPv4 lease (the default); -6: a usable global IPv6 address (SLAAC
 * from a router advertisement, duplicate address detection done). Prints
 * the address and exits 0, or exits 1 after SECONDS (default 60). */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <aurora.h>

int main(int argc, char **argv)
{
    bool v6 = false;
    int i = 1;
    if (i < argc && (!strcmp(argv[i], "-6") || !strcmp(argv[i], "-4"))) {
        v6 = argv[i][1] == '6';
        i++;
    }
    long secs = i < argc ? atol(argv[i]) : 60;
    uint64_t deadline = aurora_uptime_ms() + (uint64_t)secs * 1000;
    for (;;) {
        if (v6) {
            struct aurora_netinfo6 n6;
            if (aurora_netinfo6(&n6) == 0)
                for (int k = 0; k < n6.naddr; k++)
                    if (!(n6.addr[k].flags & (1 | 8))) {
                        char a[INET6_ADDRSTRLEN];
                        inet_ntop(AF_INET6, n6.addr[k].addr, a, sizeof a);
                        printf("netwait: inet6 %s\n", a);
                        return 0;
                    }
        } else {
            struct aurora_netinfo ni;
            if (aurora_netinfo(&ni) == 0 && ni.configured) {
                char a[16];
                aurora_format_ipv4(ni.ip, a, sizeof a);
                printf("netwait: inet %s\n", a);
                return 0;
            }
        }
        if (aurora_uptime_ms() >= deadline) {
            printf("netwait: no %s address after %ld s\n", v6 ? "IPv6" : "IPv4", secs);
            return 1;
        }
        usleep(100000);
    }
}
