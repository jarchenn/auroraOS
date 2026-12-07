/* 1.5: fuzz IP fragment reassembly (kernel/net/frag.c). The input is a
 * stream of fragment records:
 *   [flags][id][off_hi][off_lo][len_hi][len_lo]  then len bytes of data
 * flags: bit 0 M (more fragments), bit 1 IPv6, bits 2-4 the source, bit 5
 * advances the clock past the timeouts. Invariants: a completed datagram
 * is no longer than max_len and covers the completing fragment, whose
 * bytes it holds unchanged; at most REASM_SLOTS datagrams are pending and
 * all of them expire. */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include "net/frag.h"

static struct reasm_table T;

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    reasm_init(&T);
    uint64_t now = 0;
    size_t i = 0;
    while (i + 6 <= size) {
        uint8_t fl = data[i];
        uint8_t id = data[i + 1];
        uint32_t off = ((uint32_t)data[i + 2] << 8 | data[i + 3]) & ~7u;
        uint32_t len = (uint32_t)data[i + 4] << 8 | data[i + 5];
        i += 6;
        if (len > size - i)
            len = (uint32_t)(size - i);
        if (fl & 32)
            now += REASM_TIMEOUT_V6_MS + 1;
        else
            now += 1;
        struct reasm_key k;
        memset(&k, 0, sizeof k);
        k.v6 = (fl & 2) != 0;
        k.proto = k.v6 ? 0 : 17;
        k.src.b[15] = (uint8_t)((fl >> 2) & 7);
        k.dst.b[15] = 9;
        k.id = id & 7;
        const uint8_t *out = NULL;
        size_t olen = 0;
        uint8_t proto = 0;
        uint32_t max = k.v6 ? 65527 : 65515;
        int r = reasm_input(&T, &k, off, (fl & 1) != 0, 17, data + i, len, max, now, &out, &olen, &proto);
        if (r == REASM_DONE) {
            if (!out || olen > max || olen < off + len)
                __builtin_trap();
            if (len && memcmp(out + off, data + i, len) != 0)
                __builtin_trap();
        }
        if (r < REASM_E_DUPLICATE || r > REASM_DONE)
            __builtin_trap();
        if (reasm_pending(&T) > REASM_SLOTS)
            __builtin_trap();
        i += len;
    }
    reasm_expire(&T, now + REASM_TIMEOUT_V6_MS + 1);
    if (reasm_pending(&T) != 0)
        __builtin_trap();
    return 0;
}
