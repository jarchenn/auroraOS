/* 1.5: fuzz TCP option parsing (MSS, window scale, SACK-permitted, SACK
 * blocks, timestamps; kernel/net/tcp_opt.c) and the sequence-range lists
 * the SACK blocks feed (scoreboard and out-of-order map), checking their
 * invariants: sorted, disjoint, within the list size, byte count equal to
 * a bitmap model over a small window. */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "net/tcp_opt.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 5)
        return 0;
    struct tcp_opts o;
    size_t olen = size - 4 < 40 ? size - 4 : 40;
    int r = tcp_parse_opts(data + 4, olen, &o);
    uint32_t base = (uint32_t)data[0] << 24 | (uint32_t)data[1] << 16 | (uint32_t)data[2] << 8 | data[3];
    if (r == 0) {
        if (o.nsack > TCP_MAX_SACK || (o.has_ws && o.ws > TCP_MAX_WSCALE))
            __builtin_trap();
        /* rebuild what was parsed and parse it again */
        uint8_t b[40];
        size_t n = tcp_build_syn_opts(b, o.mss, o.has_ws ? o.ws : -1, o.sack_ok);
        struct tcp_opts o2;
        if (n > 40 || n % 4 || tcp_parse_opts(b, n, &o2) || o2.mss != o.mss)
            __builtin_trap();
        n = tcp_build_sack_opt(b, sizeof b, o.sack, o.nsack);
        if (n > 40 || (o.nsack && (tcp_parse_opts(b, n, &o2) || o2.nsack != o.nsack)))
            __builtin_trap();
    }
    /* drive a scoreboard with the rest of the input as (l, r) pairs */
    struct seqlist s;
    seqlist_clear(&s);
    static uint8_t model[1 << 12];
    memset(model, 0, sizeof model);
    bool exact = true;
    for (size_t i = 4; i + 4 <= size; i += 4) {
        uint32_t l = base + (uint32_t)(data[i] << 4 | data[i + 1] >> 4);
        uint32_t len = (uint32_t)((data[i + 1] & 15) << 8 | data[i + 2]);
        uint8_t op = data[i + 3] & 3;
        if (op == 0 || op == 1) {
            seqlist_add(&s, base, l, l + len);
            for (uint32_t x = l - base; x < (l - base) + len && x < sizeof model; x++)
                model[x] = 1;
            if ((l - base) + len > sizeof model)
                exact = false;
        } else if (op == 2) {
            seqlist_trim(&s, base + (data[i] & 0x3F));
            exact = false;
        } else {
            uint32_t h = seqlist_next_hole(&s, base, l, l + len);
            if (seq_lt(h, l) || seq_gt(h, l + len))
                __builtin_trap();
        }
        if (s.n > SEQLIST_MAX)
            __builtin_trap();
        if (s.n == SEQLIST_MAX)
            exact = false; /* a full list may drop blocks (reneging) */
        for (int k = 0; k < s.n; k++) {
            if (!seq_lt(s.r[k].l, s.r[k].r))
                __builtin_trap();
            if (k && !seq_lt(s.r[k - 1].r, s.r[k].l))
                __builtin_trap();
        }
    }
    if (exact) {
        uint32_t cnt = 0;
        for (size_t x = 0; x < sizeof model; x++)
            cnt += model[x];
        if (cnt != seqlist_bytes(&s))
            __builtin_trap();
    }
    struct sack_block out[TCP_MAX_SACK];
    if (seqlist_sack_blocks(&s, out, TCP_MAX_SACK) > TCP_MAX_SACK)
        __builtin_trap();
    return 0;
}
