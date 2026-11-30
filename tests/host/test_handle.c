/* 2.0b capability handles: the portable handle table and rights tables
 * (kernel/core/handle.c). Covers value encoding, forged/stale/foreign
 * values, tag freshness on slot reuse, rights checks, dup/reduce/transfer
 * never raising rights (exhaustively over every rights/mask pair), the
 * system call and ring rights tables, and a randomized two-process model
 * (dup, reduce, close, send/receive) whose invariant is that no entry ever
 * holds a right its origin did not have. */
#include <stdlib.h>
#include "harness.h"
#undef SYS_OPEN /* mingw <stdio.h> defines it; the ABI enum has its own */
#include "core/handle.h"

const char *t_suite = "handle";

#define N 64
static struct file *obj(int i) { return (struct file *)(uintptr_t)(0x1000 + 16 * i); }

static uint64_t rng = 88172645463325252ull;
static uint32_t rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)rng;
}

TEST(values_round_trip)
{
    struct fdesc t[N];
    memset(t, 0, sizeof t);
    int s = ht_install(t, N, obj(1), 0, false, AURORA_RIGHTS_ALL, 0x12345);
    CHECK_EQ(s, 0);
    int32_t v = ht_value(t, s);
    CHECK(v > 0 && (v & AURORA_HANDLE_TAG));
    CHECK_EQ(v & 0xff, s);
    CHECK_EQ(ht_slot(t, N, v), s);
    CHECK_EQ(ht_slot(t, N, s), s); /* the descriptor number names it too */
    CHECK_EQ(ht_slot(t, N, 1), -1);
    int s2 = ht_install(t, N, obj(2), 5, true, AURORA_RIGHT_READ, 0);
    CHECK_EQ(s2, 5);
    CHECK(t[s2].tag != 0); /* rnd 0 still gives a nonzero tag */
    CHECK(t[s2].cloexec);
}

TEST(forged_values_rejected)
{
    struct fdesc t[N];
    memset(t, 0, sizeof t);
    int s = ht_install(t, N, obj(1), 3, false, AURORA_RIGHTS_ALL, 777);
    int32_t v = ht_value(t, s);
    const int64_t bad[] = { -1, -2, INT32_MIN, N, N + 1, 255, 256, AURORA_HANDLE_TAG, AURORA_HANDLE_TAG | s,
                            (v & ~0xff) | 4, (v & ~0xff) | 200, v ^ 0x100, v ^ (1 << 29), (int64_t)v + (1ll << 32),
                            (int64_t)(uint32_t)v | 0x80000000ll, -(int64_t)v };
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++)
        CHECK_EQ(ht_slot(t, N, bad[i]), -1);
    /* Every other tag for this slot fails. */
    int hits = 0;
    for (uint32_t tag = 0; tag <= HANDLE_TAG_MASK; tag += 97)
        if (tag != t[s].tag && ht_slot(t, N, AURORA_HANDLE_TAG | (tag << 8) | (uint32_t)s) >= 0)
            hits++;
    CHECK_EQ(hits, 0);
}

TEST(stale_value_after_reuse)
{
    struct fdesc t[N];
    memset(t, 0, sizeof t);
    for (int round = 0; round < 20000; round++) {
        int s = ht_install(t, N, obj(round), 0, false, AURORA_RIGHTS_ALL, rnd() & 7); /* tiny tag space */
        int32_t v = ht_value(t, s);
        CHECK_EQ(s, 0);
        CHECK(ht_take(t, s) == obj(round));
        CHECK_EQ(ht_slot(t, N, v), -1);
        int s2 = ht_install(t, N, obj(round + 1), 0, false, AURORA_RIGHTS_ALL, (v >> 8) & HANDLE_TAG_MASK);
        CHECK_EQ(s2, 0);
        CHECK(ht_value(t, s2) != v); /* even when the random source repeats the old tag */
        CHECK_EQ(ht_slot(t, N, v), -1);
        ht_take(t, s2);
    }
}

TEST(foreign_table_values)
{
    struct fdesc a[N], b[N];
    memset(a, 0, sizeof a);
    memset(b, 0, sizeof b);
    int hits = 0;
    for (int i = 0; i < 40; i++) {
        ht_install(a, N, obj(i), 0, false, AURORA_RIGHTS_ALL, rnd());
        ht_install(b, N, obj(100 + i), 0, false, AURORA_RIGHTS_ALL, rnd());
    }
    for (int i = 0; i < 40; i++)
        if (ht_slot(b, N, ht_value(a, i)) >= 0 && ht_value(a, i) != ht_value(b, i))
            hits++;
    CHECK_EQ(hits, 0);
}

TEST(check_rights)
{
    struct fdesc t[N];
    memset(t, 0, sizeof t);
    int s = ht_install(t, N, obj(1), 0, false, AURORA_RIGHT_READ | AURORA_RIGHT_DUP, 1);
    int slot = -1;
    CHECK_EQ(ht_check(t, N, s, AURORA_RIGHT_READ, &slot), 0);
    CHECK_EQ(slot, s);
    CHECK_EQ(ht_check(t, N, s, AURORA_RIGHT_WRITE, NULL), AE_ACCES);
    CHECK_EQ(ht_check(t, N, s, AURORA_RIGHT_READ | AURORA_RIGHT_WRITE, NULL), AE_ACCES);
    CHECK_EQ(ht_check(t, N, s, 0, NULL), 0);
    CHECK_EQ(ht_check(t, N, 9, 0, NULL), AE_BADF);
    CHECK_EQ(ht_check(t, N, ht_value(t, s) ^ 0x100, 0, NULL), AE_BADF);
}

TEST(dup_and_reduce_never_raise)
{
    for (uint32_t r = 0; r <= AURORA_RIGHTS_ALL; r++)
        for (uint32_t m = 0; m <= 0xff; m++) {
            struct fdesc t[4];
            memset(t, 0, sizeof t);
            ht_install(t, 4, obj(1), 0, false, r, 1);
            int d = ht_dup(t, 4, 0, m, 0, false, 2);
            if (r & AURORA_RIGHT_DUP) {
                CHECK(d == 1 && t[1].f == obj(1) && t[1].rights == (r & m));
            } else {
                CHECK_EQ(d, AE_ACCES);
                CHECK(t[1].f == NULL);
            }
            CHECK_EQ(ht_reduce(t, 4, ht_value(t, 0), m), 0);
            CHECK_EQ(t[0].rights, r & m);
            CHECK_EQ(ht_reduce(t, 4, 0, AURORA_RIGHTS_ALL | 0xffffff00u), 0);
            CHECK_EQ(t[0].rights, r & m); /* reduce with every bit raises nothing */
        }
    struct fdesc t[2];
    memset(t, 0, sizeof t);
    ht_install(t, 2, obj(1), 0, false, AURORA_RIGHTS_ALL, 1);
    ht_install(t, 2, obj(2), 0, false, AURORA_RIGHTS_ALL, 1);
    CHECK_EQ(ht_dup(t, 2, 0, AURORA_RIGHTS_ALL, 0, false, 3), AE_MFILE); /* table full */
    CHECK_EQ(ht_install(t, 2, obj(3), 0, false, 0xffffffffu, 1), AE_MFILE);
    struct fdesc u[2];
    memset(u, 0, sizeof u);
    ht_install(u, 2, obj(1), 0, false, 0xffffffffu, 1);
    CHECK_EQ(u[0].rights, AURORA_RIGHTS_ALL); /* undefined bits never stored */
}

TEST(syscall_rights_table)
{
    uint64_t args[6] = { 0 };
    int ai = -1;
    const struct { uint64_t nr; uint32_t r; } want[] = {
        { SYS_READ, AURORA_RIGHT_READ },     { SYS_WRITE, AURORA_RIGHT_WRITE },     { SYS_GETDENTS, AURORA_RIGHT_READ },
        { SYS_DUP, AURORA_RIGHT_DUP },       { SYS_DUP3, AURORA_RIGHT_DUP },        { SYS_IOCTL, AURORA_RIGHT_CONTROL },
        { SYS_FTRUNCATE, AURORA_RIGHT_WRITE }, { SYS_FCHMOD, AURORA_RIGHT_CONTROL }, { SYS_FSYNC, AURORA_RIGHT_WRITE },
        { SYS_SEND, AURORA_RIGHT_WRITE },    { SYS_RECV, AURORA_RIGHT_READ },       { SYS_SENDMSG, AURORA_RIGHT_WRITE },
        { SYS_RECVMSG, AURORA_RIGHT_READ },  { SYS_ACCEPT, AURORA_RIGHT_READ },     { SYS_ACCEPT2, AURORA_RIGHT_READ },
        { SYS_CONNECT, AURORA_RIGHT_CONTROL }, { SYS_CONNECT2, AURORA_RIGHT_CONTROL }, { SYS_LISTEN, AURORA_RIGHT_CONTROL },
        { SYS_SENDTO2, AURORA_RIGHT_WRITE }, { SYS_RECVFROM2, AURORA_RIGHT_READ },  { SYS_SOCKOPT, AURORA_RIGHT_CONTROL },
        { SYS_HANDLE_DUP, AURORA_RIGHT_DUP }, { SYS_HANDLE_SEND, AURORA_RIGHT_WRITE }, { SYS_HANDLE_RECV, AURORA_RIGHT_READ },
        { SYS_DEVICE_MMIO, AURORA_RIGHT_CONTROL }, { SYS_DEVICE_IRQ, AURORA_RIGHT_CONTROL },
        { SYS_DEVICE_DMA, AURORA_RIGHT_CONTROL }, { SYS_DEVICE_RING, AURORA_RIGHT_CONTROL }, /* 2.0c */
        { SYS_DEVICE_PIO, AURORA_RIGHT_CONTROL }, { SYS_DEVICE_CTL, AURORA_RIGHT_CONTROL },
        /* no right needed: lseek, fstat, close, poll, handle info/reduce/close, ring stats */
        { SYS_LSEEK, 0 }, { SYS_FSTAT, 0 }, { SYS_CLOSE, 0 }, { SYS_POLL, 0 }, { SYS_HANDLE_INFO, 0 },
        { SYS_HANDLE_REDUCE, 0 }, { SYS_HANDLE_CLOSE, 0 }, { SYS_AIO_STATS, 0 }, { SYS_OPEN, 0 }, { SYS_GETPID, 0 },
        { SYS_DEVICE_INFO, 0 }, { SYS_DRV_SUPERVISE, 0 },
    };
    for (unsigned i = 0; i < sizeof want / sizeof want[0]; i++) {
        CHECK_EQ(handle_sys_rights(want[i].nr, args, &ai), want[i].r);
        if (want[i].r)
            CHECK_EQ(ai, 0);
    }
    args[1] = AURORA_F_DUPFD;
    CHECK_EQ(handle_sys_rights(SYS_FCNTL, args, &ai), AURORA_RIGHT_DUP);
    args[1] = AURORA_F_DUPFD_CLOEXEC;
    CHECK_EQ(handle_sys_rights(SYS_FCNTL, args, &ai), AURORA_RIGHT_DUP);
    args[1] = AURORA_F_SETFL;
    CHECK_EQ(handle_sys_rights(SYS_FCNTL, args, &ai), AURORA_RIGHT_CONTROL);
    args[1] = AURORA_F_GETFD;
    CHECK_EQ(handle_sys_rights(SYS_FCNTL, args, &ai), 0);
    /* mmap(addr, len, prot, flags, fd, off): the handle is argument 4 */
    uint64_t m[6] = { 0, 4096, AURORA_PROT_READ, AURORA_MAP_SHARED, 7, 0 };
    CHECK_EQ(handle_sys_rights(SYS_MMAP, m, &ai), AURORA_RIGHT_MAP | AURORA_RIGHT_READ);
    CHECK_EQ(ai, 4);
    m[2] = AURORA_PROT_READ | AURORA_PROT_WRITE;
    CHECK_EQ(handle_sys_rights(SYS_MMAP, m, &ai), AURORA_RIGHT_MAP | AURORA_RIGHT_READ | AURORA_RIGHT_WRITE);
    m[3] = AURORA_MAP_PRIVATE; /* a private copy needs no write right */
    CHECK_EQ(handle_sys_rights(SYS_MMAP, m, &ai), AURORA_RIGHT_MAP | AURORA_RIGHT_READ);
    m[3] = AURORA_MAP_SHARED | AURORA_MAP_ANONYMOUS;
    CHECK_EQ(handle_sys_rights(SYS_MMAP, m, &ai), 0);
}

TEST(ring_rights_table)
{
    CHECK_EQ(handle_aio_rights(AURORA_AIO_OP_READ), AURORA_RIGHT_READ);
    CHECK_EQ(handle_aio_rights(AURORA_AIO_OP_RECV), AURORA_RIGHT_READ);
    CHECK_EQ(handle_aio_rights(AURORA_AIO_OP_ACCEPT), AURORA_RIGHT_READ);
    CHECK_EQ(handle_aio_rights(AURORA_AIO_OP_WRITE), AURORA_RIGHT_WRITE);
    CHECK_EQ(handle_aio_rights(AURORA_AIO_OP_SEND), AURORA_RIGHT_WRITE);
    CHECK_EQ(handle_aio_rights(AURORA_AIO_OP_FSYNC), AURORA_RIGHT_WRITE);
    CHECK_EQ(handle_aio_rights(AURORA_AIO_OP_CONNECT), AURORA_RIGHT_CONTROL);
    CHECK_EQ(handle_aio_rights(AURORA_AIO_OP_POLL), 0);
    CHECK_EQ(handle_aio_rights(AURORA_AIO_OP_NOP), 0);
    /* the ring never needs less than the matching system call */
    uint64_t a[6] = { 0 };
    int ai;
    CHECK_EQ(handle_aio_rights(AURORA_AIO_OP_READ), handle_sys_rights(SYS_READ, a, &ai));
    CHECK_EQ(handle_aio_rights(AURORA_AIO_OP_WRITE), handle_sys_rights(SYS_WRITE, a, &ai));
    CHECK_EQ(handle_aio_rights(AURORA_AIO_OP_FSYNC), handle_sys_rights(SYS_FSYNC, a, &ai));
    CHECK_EQ(handle_aio_rights(AURORA_AIO_OP_SEND), handle_sys_rights(SYS_SEND, a, &ai));
    CHECK_EQ(handle_aio_rights(AURORA_AIO_OP_RECV), handle_sys_rights(SYS_RECV, a, &ai));
    CHECK_EQ(handle_aio_rights(AURORA_AIO_OP_ACCEPT), handle_sys_rights(SYS_ACCEPT, a, &ai));
    CHECK_EQ(handle_aio_rights(AURORA_AIO_OP_CONNECT), handle_sys_rights(SYS_CONNECT, a, &ai));
}

TEST(default_rights)
{
    uint32_t base = AURORA_RIGHT_CONTROL | AURORA_RIGHT_DUP | AURORA_RIGHT_TRANSFER;
    CHECK_EQ(handle_default_rights(AURORA_O_RDONLY, false), base | AURORA_RIGHT_READ);
    CHECK_EQ(handle_default_rights(AURORA_O_WRONLY, false), base | AURORA_RIGHT_WRITE);
    CHECK_EQ(handle_default_rights(AURORA_O_RDWR | AURORA_O_NONBLOCK, true), AURORA_RIGHTS_ALL);
}

/* Two processes, a socket between them modeled as a queue of (object,
 * rights); origin[] is the rights each object was minted with. */
TEST(randomized_model)
{
    struct fdesc t[2][N];
    memset(t, 0, sizeof t);
    uint32_t origin[200];
    struct { struct file *f; uint32_t r; } q[64];
    int qn = 0, nobj = 0, viol = 0, collisions = 0;
    for (int it = 0; it < 300000; it++) {
        int p = rnd() & 1, s = (int)(rnd() % N);
        uint32_t m = rnd();
        struct fdesc *tb = t[p];
        int64_t v = (rnd() & 1) ? s : (tb[s].f ? ht_value(tb, s) : (int64_t)rnd());
        switch (rnd() % 7) {
        case 0:
            if (nobj < 200) {
                origin[nobj] = rnd() & AURORA_RIGHTS_ALL;
                if (ht_install(tb, N, obj(nobj), 0, false, origin[nobj], rnd()) >= 0)
                    nobj++;
            }
            break;
        case 1: ht_dup(tb, N, v, m, 0, false, rnd()); break;
        case 2: ht_reduce(tb, N, v, m); break;
        case 3: {
            int k = ht_slot(tb, N, v);
            if (k >= 0)
                ht_take(tb, k);
            break;
        }
        case 4: { /* send: needs TRANSFER; rights & mask */
            int k;
            if (qn < 64 && ht_check(tb, N, v, AURORA_RIGHT_TRANSFER, &k) == 0) {
                q[qn].f = tb[k].f;
                q[qn].r = tb[k].rights & m;
                qn++;
            }
            break;
        }
        case 5: /* receive into the other table */
            if (qn) {
                qn--;
                ht_install(t[!p], N, q[qn].f, 0, true, q[qn].r, rnd());
            }
            break;
        default: { /* a value from the other table must not name the same entry here */
            int k = (int)(rnd() % N);
            if (t[!p][k].f) {
                int64_t fv = ht_value(t[!p], k);
                int here = ht_slot(tb, N, fv);
                if (here >= 0 && tb[here].f != t[!p][k].f)
                    collisions++; /* same slot and same random tag: about 1 in 4 million */
            }
            break;
        }
        }
        for (int pp = 0; pp < 2; pp++)
            for (int k = 0; k < N; k++)
                if (t[pp][k].f) {
                    int o = (int)(((uintptr_t)t[pp][k].f - 0x1000) / 16);
                    if (t[pp][k].rights & ~origin[o])
                        viol++;
                    if (!t[pp][k].tag)
                        viol++;
                }
    }
    CHECK_EQ(viol, 0);
    CHECK(collisions <= 2);
}

void run_tests(void)
{
    RUN(values_round_trip);
    RUN(forged_values_rejected);
    RUN(stale_value_after_reuse);
    RUN(foreign_table_values);
    RUN(check_rights);
    RUN(dup_and_reduce_never_raise);
    RUN(syscall_rights_table);
    RUN(ring_rights_table);
    RUN(default_rights);
    RUN(randomized_model);
}
