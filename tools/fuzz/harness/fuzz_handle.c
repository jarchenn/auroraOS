/* Fuzz the 2.0b handle tables and handle passing (kernel/core/handle.c).
 * The input is a program over two processes' tables and a socket queue
 * between them: install, dup, reduce, close, send (needs TRANSFER, rights &
 * mask), receive, and lookups with forged, stale and foreign values, plus
 * the system call and ring rights tables with arbitrary arguments. Aborts
 * when an entry holds a right its object was not minted with, a lookup
 * resolves a value that does not name a live entry of that table, a closed
 * value resolves again, a dup/reduce raises rights, or a tag is zero.
 *
 * Each step is 8 bytes: op, table, slot, mask, 4 bytes of value/random. */
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "core/handle.h"

#define N 64
#define NOBJ 256

static struct file *obj(int i) { return (struct file *)(uintptr_t)(0x10000 + 16 * i); }
static int obj_index(const struct file *f) { return (int)(((uintptr_t)f - 0x10000) / 16); }

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct fdesc t[2][N];
    uint32_t origin[NOBJ];
    int32_t closed[2][32];
    int nclosed[2] = { 0, 0 };
    struct { struct file *f; uint32_t r; } q[16];
    int qn = 0, nobj = 0;
    memset(t, 0, sizeof t);
    for (size_t pos = 0; pos + 8 <= size; pos += 8) {
        const uint8_t *s = data + pos;
        int p = s[1] & 1, slot = s[2] % N;
        uint32_t mask = s[3] | ((uint32_t)(s[1] >> 1) << 8);
        uint32_t w = (uint32_t)s[4] | (uint32_t)s[5] << 8 | (uint32_t)s[6] << 16 | (uint32_t)s[7] << 24;
        struct fdesc *tb = t[p];
        int64_t v = (s[0] & 0x80) ? (int64_t)(int32_t)w : (tb[slot].f ? ht_value(tb, slot) : slot);
        switch (s[0] & 0x7) {
        case 0:
            if (nobj < NOBJ) {
                origin[nobj] = mask & AURORA_RIGHTS_ALL;
                if (ht_install(tb, N, obj(nobj), slot, s[1] & 2, mask, w) >= 0)
                    nobj++;
            }
            break;
        case 1: {
            int k = ht_slot(tb, N, v);
            uint32_t before = k >= 0 ? tb[k].rights : 0;
            int d = ht_dup(tb, N, v, mask, 0, false, w);
            if (d >= 0 && ((tb[d].rights & ~before) || !(before & AURORA_RIGHT_DUP) || tb[d].f != tb[k].f))
                abort();
            break;
        }
        case 2: {
            int k = ht_slot(tb, N, v);
            uint32_t before = k >= 0 ? tb[k].rights : 0;
            if (ht_reduce(tb, N, v, mask) == 0 && (k < 0 || tb[k].rights != (before & mask)))
                abort();
            break;
        }
        case 3: {
            int k = ht_slot(tb, N, v);
            if (k >= 0) {
                int32_t val = ht_value(tb, k);
                ht_take(tb, k);
                if (ht_slot(tb, N, val) >= 0)
                    abort(); /* closed value still resolves */
                closed[p][nclosed[p]++ % 32] = val;
            }
            break;
        }
        case 4: {
            int k;
            if (qn < 16 && ht_check(tb, N, v, AURORA_RIGHT_TRANSFER, &k) == 0) {
                q[qn].f = tb[k].f;
                q[qn].r = tb[k].rights & mask;
                qn++;
            }
            break;
        }
        case 5:
            if (qn) {
                qn--;
                ht_install(t[!p], N, q[qn].f, slot, true, q[qn].r, w);
            }
            break;
        case 6: { /* lookups of stale and foreign values */
            for (int i = 0; i < nclosed[p] && i < 32; i++) {
                int k = ht_slot(tb, N, closed[p][i]);
                if (k >= 0 && ht_value(tb, k) != closed[p][i])
                    abort();
            }
            int k = ht_slot(tb, N, (int64_t)(int32_t)w);
            if (k >= 0 && (!tb[k].f || ((int32_t)w >= N && ht_value(tb, k) != (int32_t)w)))
                abort();
            break;
        }
        default: { /* the rights tables take any arguments */
            uint64_t args[6] = { w, mask, s[2], s[3], w ^ mask, 0 };
            int ai = -1;
            uint32_t r = handle_sys_rights(((uint64_t)s[2] << 1) | (s[1] & 1), args, &ai);
            if ((r & ~AURORA_RIGHTS_ALL) || (r && (ai < 0 || ai > 5)))
                abort();
            if (handle_aio_rights(s[3]) & ~AURORA_RIGHTS_ALL)
                abort();
            break;
        }
        }
        for (int pp = 0; pp < 2; pp++)
            for (int k = 0; k < N; k++)
                if (t[pp][k].f) {
                    int o = obj_index(t[pp][k].f);
                    if (o < 0 || o >= nobj || (t[pp][k].rights & ~origin[o]) || !t[pp][k].tag ||
                        ht_slot(t[pp], N, ht_value(t[pp], k)) != k)
                        abort();
                }
    }
    return 0;
}
