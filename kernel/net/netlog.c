/* UDP log streaming (0.8b). With `netlog=IP:PORT` on the kernel command
 * line, the network task sends the kernel log (from the start of this
 * boot, then every new line) as UDP datagrams of whole lines to that
 * address once DHCP has configured the interface. Lines overwritten in
 * the 32 KiB ring before they could be sent are reported as dropped. */
#include "net/net.h"
#include "core/pstore.h"
#include "core/boot.h"
#include "core/log.h"
#include "abi/aurora_abi.h"
#include "lib.h"

static uint32_t dst_ip;
static uint16_t dst_port;
static int sock = -1;
static uint64_t sent_upto;
static uint64_t packets, dropped_total;

void netlog_configure(void)
{
    const char *v = boot_option("netlog");
    if (!v || !*v)
        return;
    char ip[32];
    const char *colon = strchr(v, ':');
    size_t n = colon ? (size_t)(colon - v) : strlen(v);
    if (n >= sizeof ip)
        return;
    memcpy(ip, v, n);
    ip[n] = 0;
    int port = 0;
    for (const char *p = colon ? colon + 1 : ""; *p >= '0' && *p <= '9'; p++)
        port = port * 10 + (*p - '0');
    if (!net_parse_ip(ip, &dst_ip) || port <= 0 || port > 65535) {
        klog("netlog: cannot parse \"%s\" (want IP:PORT)", v);
        return;
    }
    dst_port = (uint16_t)port;
    klog("netlog: will stream the kernel log to %s:%d", ip, port);
}

/* Called from the network task. */
void netlog_poll(void)
{
    if (!dst_port || !net_info()->configured)
        return;
    if (sock < 0) {
        sock = sock_open(AURORA_SOCK_UDP);
        if (sock < 0)
            return;
    }
    if (arp_try(dst_ip))
        return;
    char buf[1200];
    for (int rounds = 0; rounds < 16; rounds++) {
        uint64_t dropped;
        size_t n = pstore_ring_read(sent_upto, buf, sizeof buf, &dropped);
        if (dropped) {
            sent_upto += dropped;
            dropped_total += dropped;
            char msg[64];
            int m = k_snprintf(msg, sizeof msg, "[netlog: %llu bytes dropped]\n", (unsigned long long)dropped);
            sock_sendto(sock, msg, (uint64_t)m, dst_ip, dst_port);
        }
        if (!n)
            return;
        /* Whole lines only, unless one line fills the datagram. */
        size_t cut = n;
        while (cut > 0 && buf[cut - 1] != '\n')
            cut--;
        if (cut == 0) {
            if (n < sizeof buf)
                return; /* wait for the end of the line */
            cut = n;
        }
        if (sock_sendto(sock, buf, cut, dst_ip, dst_port) < 0)
            return;
        sent_upto += cut;
        if (packets++ == 0)
            klog("netlog: streaming started (%llu bytes dropped so far)", (unsigned long long)dropped_total);
    }
}
