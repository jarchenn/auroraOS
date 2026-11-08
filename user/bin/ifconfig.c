/* ifconfig [-s]: the interface's IPv4 and IPv6 configuration (1.5).
 * -s adds the IPv6 and fragment-reassembly counters. */
#include <stdio.h>
#include <string.h>
#include <arpa/inet.h>
#include <aurora.h>

int main(int argc, char **argv)
{
    struct aurora_netinfo ni;
    memset(&ni, 0, sizeof ni);
    if (aurora_netinfo(&ni) != 0 || !ni.up) {
        printf("net0: no network card\n");
        return 1;
    }
    char ip[16], mask[16], gw[16], dns[16];
    aurora_format_ipv4(ni.ip, ip, sizeof ip);
    aurora_format_ipv4(ni.netmask, mask, sizeof mask);
    aurora_format_ipv4(ni.gateway, gw, sizeof gw);
    aurora_format_ipv4(ni.dns, dns, sizeof dns);
    printf("net0: mac %02x:%02x:%02x:%02x:%02x:%02x  rx %llu tx %llu packets\n", ni.mac[0], ni.mac[1], ni.mac[2],
           ni.mac[3], ni.mac[4], ni.mac[5], (unsigned long long)ni.rx_packets, (unsigned long long)ni.tx_packets);
    if (ni.configured)
        printf("      inet %s netmask %s gateway %s dns %s\n", ip, mask, gw, dns);
    else
        printf("      inet: not configured\n");
    struct aurora_netinfo6 n6;
    if (aurora_netinfo6(&n6) == 0) {
        for (int i = 0; i < n6.naddr; i++) {
            char a[INET6_ADDRSTRLEN];
            inet_ntop(AF_INET6, n6.addr[i].addr, a, sizeof a);
            unsigned f = n6.addr[i].flags;
            printf("      inet6 %s/%u %s%s%s%s\n", a, n6.addr[i].prefix_len, (f & 1) ? "link-local" : "",
                   (f & 2) ? "slaac" : "", (f & 4) ? "temporary" : "", (f & 8) ? " tentative" : "");
        }
        if (n6.has_router) {
            char r[INET6_ADDRSTRLEN];
            inet_ntop(AF_INET6, n6.router, r, sizeof r);
            printf("      inet6 router %s mtu %u\n", r, n6.mtu);
        }
        for (int i = 0; i < n6.ndns; i++) {
            char d[INET6_ADDRSTRLEN];
            inet_ntop(AF_INET6, n6.dns[i], d, sizeof d);
            printf("      inet6 dns %s\n", d);
        }
        if (argc > 1 && !strcmp(argv[1], "-s")) {
            printf("      ipv6 rx %llu tx %llu ns %llu na %llu ra %llu dad-failures %llu\n",
                   (unsigned long long)n6.rx6, (unsigned long long)n6.tx6, (unsigned long long)n6.ns_sent,
                   (unsigned long long)n6.na_sent, (unsigned long long)n6.ra_received,
                   (unsigned long long)n6.dad_failures);
            printf("      reassembly fragments %llu reassembled %llu overlaps %llu duplicates %llu poisoned %llu "
                   "too-big %llu bad %llu timeouts %llu evicted %llu\n",
                   (unsigned long long)n6.frags, (unsigned long long)n6.reassembled,
                   (unsigned long long)n6.frag_overlaps, (unsigned long long)n6.frag_duplicates,
                   (unsigned long long)n6.frag_poisoned, (unsigned long long)n6.frag_too_big,
                   (unsigned long long)n6.frag_bad, (unsigned long long)n6.frag_timeouts,
                   (unsigned long long)n6.frag_evicted);
            printf("      tcp syn-received %llu listen-drops %llu\n", (unsigned long long)n6.tcp_syn_received,
                   (unsigned long long)n6.tcp_listen_drops);
        }
    }
    return 0;
}
