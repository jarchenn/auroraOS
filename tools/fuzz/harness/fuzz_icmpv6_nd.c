/* 1.5: fuzz neighbor-discovery parsing (kernel/net/proto6.c, nd_parse and
 * nd_parse_opts): router advertisements with prefix/MTU/RDNSS options,
 * neighbor solicitations and advertisements, redirects. The first byte
 * chooses the IP-level facts (hop limit, source kind, destination). */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "net/proto6.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 1)
        return 0;
    struct ip6_info ip;
    memset(&ip, 0, sizeof ip);
    uint8_t sel = data[0];
    ip.hop_limit = (sel & 1) ? 255 : 64;
    if (sel & 2) {
        ip.src.b[0] = 0xFE;
        ip.src.b[1] = 0x80;
        ip.src.b[15] = 2;
    } else if (sel & 4) {
        ip.src.b[0] = 0xFE; /* fec0::2 */
        ip.src.b[1] = 0xC0;
        ip.src.b[15] = 2;
    } /* else :: */
    if (sel & 8) {
        ip.dst = ip6_all_nodes;
    } else {
        ip.dst.b[0] = 0xFF;
        ip.dst.b[1] = 0x02;
        ip.dst.b[11] = 1;
        ip.dst.b[12] = 0xFF;
    }
    struct nd_msg nd;
    if (nd_parse(&ip, data + 1, size - 1, &nd) == ND_OK) {
        if (nd.opts.nprefix > ND_MAX_PREFIX || nd.opts.nrdnss > ND_MAX_RDNSS)
            __builtin_trap();
        for (int i = 0; i < nd.opts.nprefix; i++)
            if (nd.opts.prefix[i].len > 128)
                __builtin_trap();
    }
    struct nd_opts o;
    nd_parse_opts(data + 1, size - 1, &o);
    /* builders never exceed their buffer */
    uint8_t out[40];
    struct netaddr t = ip.src;
    nd_build_ns(out, sizeof out, &ip.src, &ip.dst, &t, ((sel & 16) && size >= 6) ? data : NULL);
    if (size >= 7)
        nd_build_na(out, sizeof out, &ip.src, &ip.dst, &t, data + 1, (sel & 32) != 0, (sel & 64) != 0);
    return 0;
}
