/* 1.5: fuzz the IPv6 header-chain parser (kernel/net/proto6.c,
 * ip6_parse_hdr) and what follows it: extension headers, the Fragment
 * header, ICMPv6/ND parsing of the payload, the pseudo-header checksum and
 * the address text forms. */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "net/proto6.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct ip6_info in;
    if (ip6_parse_hdr(data, size, &in) == IP6_OK) {
        /* everything the parser reports must lie inside the input */
        if (in.off > size || in.len > size - in.off || in.pkt_len > size)
            __builtin_trap();
        if (in.frag && in.frag_hdr_off + 8 > size)
            __builtin_trap();
        const uint8_t *p = data + in.off;
        l4_checksum6(&in.src, &in.dst, in.proto, p, in.len);
        if (in.proto == NH_ICMP6) {
            struct nd_msg nd;
            nd_parse(&in, p, in.len, &nd);
        }
        char buf[NETADDR_STRLEN];
        ip6_format(&in.src, buf, sizeof buf);
        struct netaddr back;
        if (!ip6_parse(buf, &back) || !netaddr_eq(&back, &in.src))
            __builtin_trap(); /* formatting must round-trip */
    }
    /* the text parser on the raw input */
    char text[64];
    size_t n = size < sizeof text - 1 ? size : sizeof text - 1;
    memcpy(text, data, n);
    text[n] = 0;
    struct netaddr a;
    if (netaddr_parse(text, &a)) {
        char out[NETADDR_STRLEN];
        netaddr_format(&a, out, sizeof out);
        struct netaddr b;
        if (!netaddr_parse(out, &b) || !netaddr_eq(&a, &b))
            __builtin_trap();
    }
    return 0;
}
