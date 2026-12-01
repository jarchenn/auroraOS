/* 0.9d: fuzz the IPv4/UDP/TCP/DNS/DHCP parsers. One byte of the input
 * selects the parser; the rest is the untrusted packet. The IPv4/UDP/TCP
 * paths run the real net_rx() (stack.c + tcp.c) with stubbed I/O
 * (tools/fuzz/harness/net_stubs.c), so this exercises ip_input, udp_input
 * and tcp_input. DNS and DHCP parse the portable decoders directly. */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "net/proto.h"

void net_rx_fuzz(const uint8_t *frame, size_t len); /* net_stubs.c */

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 1)
        return 0;
    uint8_t sel = data[0] % 4;
    const uint8_t *p = data + 1;
    size_t n = size - 1;
    if (sel == 0) {
        /* Raw ethernet frame into the real receive path (IPv4/UDP/TCP). */
        net_rx_fuzz(p, n);
    } else if (sel == 1) {
        uint32_t ip;
        dns_parse_a(p, n, 0x1234, &ip);
    } else if (sel == 2) {
        static const uint8_t mac[6] = { 2, 0, 0, 0, 0, 1 };
        struct dhcp_info info;
        dhcp_parse(p, n, 0xdeadbeef, mac, &info);
    } else {
        /* UDP/TCP checksum and length validation over a synthetic header. */
        if (n >= 8)
            l4_checksum(IPV4(10, 0, 2, 2), IPV4(10, 0, 2, 15), (data[0] & 1) ? 6 : 17, p, n);
    }
    return 0;
}
