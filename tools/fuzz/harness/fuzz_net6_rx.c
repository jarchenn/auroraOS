/* 1.5: fuzz the real receive path of the 1.5 network stack: net_rx() in
 * kernel/net/stack.c with ipv6.c (ND, SLAAC, ICMPv6, IPv6 reassembly),
 * IPv4 reassembly, the packet filter, UDP sockets and tcp.c (listen,
 * passive open, SACK, out-of-order data, window scaling, NewReno), with
 * the kernel services stubbed (net6_stubs.c).
 *
 * Input: byte 0 = options (bit 0: load a default-block pf rule set; bit 1:
 * run the timers between frames), then frames as [len_hi][len_lo][frame].
 * A dual-stack TCP listener on port 7001 and a UDP socket on 7200 exist
 * for every run; the stubs make the ISN 0x12345678, so a seed can complete
 * a handshake and reach the established-state code. */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "net/pf.h"
#include "net/net.h"

void net_rx_fuzz6(const uint8_t *frame, size_t len);
void net_fuzz_setup(void);
void net_fuzz_pf(const struct aurora_pf_rule *rules, int n, bool default_block);
void fuzz_stubs_reset(void);
void fuzz_clock_advance(uint64_t ms);
void tcp_timers(uint64_t now_ms);
void ip6_timers(uint64_t now_ms);
uint64_t time_ms(void);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 1)
        return 0;
    fuzz_stubs_reset();
    net_fuzz_setup();
    struct netaddr any = ip6_unspecified;
    int l = sock_open2(AURORA_AF_INET6, AURORA_SOCK_TCP);
    if (l >= 0 && (sock_bind2(l, &any, 7001) || sock_listen(l, 4)))
        __builtin_trap();
    int u = sock_open2(AURORA_AF_INET6, AURORA_SOCK_UDP);
    if (u >= 0 && sock_bind2(u, &any, 7200))
        __builtin_trap();
    if (data[0] & 1) {
        static struct aurora_pf_rule r[3];
        bool def;
        int line;
        char err[64];
        int n = pf_parse("set default block\npass out all keep state\npass in proto tcp to any port 7001\n", r, 3,
                         &def, &line, err, sizeof err);
        net_fuzz_pf(r, n, def);
    }
    size_t i = 1;
    while (i + 2 <= size) {
        size_t n = (size_t)data[i] << 8 | data[i + 1];
        i += 2;
        if (n > size - i)
            n = size - i;
        net_rx_fuzz6(data + i, n);
        i += n;
        if (data[0] & 2) {
            fuzz_clock_advance(1100);
            tcp_timers(time_ms());
            ip6_timers(time_ms());
        }
    }
    /* drain what the sockets received, as a reader would */
    static uint8_t buf[70000];
    struct netaddr from;
    uint16_t port;
    if (u >= 0)
        while (sock_recvfrom2(u, buf, sizeof buf, &from, &port, 0, SOCKF_NONBLOCK) > 0) {
        }
    if (l >= 0) {
        int c;
        while ((c = sock_accept(l, &from, &port, SOCKF_NONBLOCK)) >= 0) {
            while (sock_recv2(c, buf, sizeof buf, 0, SOCKF_NONBLOCK) > 0) {
            }
            sock_send2(c, "pong", 4, SOCKF_NONBLOCK);
            sock_close(c);
        }
    }
    tcp_timers(time_ms() + 120000);
    return 0;
}
