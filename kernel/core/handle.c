/* 2.0b: handle tables and the rights table (portable; core/handle.h). */
#include "core/handle.h"

int32_t ht_value(const struct fdesc *t, int slot)
{
    return (int32_t)(AURORA_HANDLE_TAG | (t[slot].tag << HANDLE_SLOT_BITS) | (uint32_t)slot);
}

int ht_slot(const struct fdesc *t, int n, int64_t v)
{
    if (v >= 0 && v < n)
        return t[v].f ? (int)v : -1;
    /* A handle value: exactly the tag bit, a tag and a slot. */
    if (v < 0 || v > INT32_MAX || !(v & AURORA_HANDLE_TAG))
        return -1;
    int slot = (int)(v & ((1 << HANDLE_SLOT_BITS) - 1));
    uint32_t tag = (uint32_t)(v >> HANDLE_SLOT_BITS) & HANDLE_TAG_MASK;
    if (slot >= n || !t[slot].f || t[slot].tag != tag)
        return -1;
    return slot;
}

static uint32_t fresh_tag(uint32_t rnd, uint32_t old)
{
    uint32_t tag = rnd & HANDLE_TAG_MASK;
    if (tag == old) /* a reused slot never gets its previous value back */
        tag = (tag + 1) & HANDLE_TAG_MASK;
    return tag ? tag : 1;
}

int ht_install(struct fdesc *t, int n, struct file *f, int min, bool cloexec, uint32_t rights, uint32_t rnd)
{
    for (int i = min < 0 ? 0 : min; i < n; i++)
        if (!t[i].f) {
            t[i].f = f;
            t[i].cloexec = cloexec;
            t[i].rights = rights & AURORA_RIGHTS_ALL;
            t[i].tag = fresh_tag(rnd, t[i].tag);
            return i;
        }
    return AE_MFILE;
}

int ht_check(const struct fdesc *t, int n, int64_t v, uint32_t need, int *slot)
{
    int s = ht_slot(t, n, v);
    if (s < 0)
        return AE_BADF;
    if (need & ~t[s].rights)
        return AE_ACCES;
    if (slot)
        *slot = s;
    return 0;
}

int ht_dup(struct fdesc *t, int n, int64_t v, uint32_t mask, int min, bool cloexec, uint32_t rnd)
{
    int s;
    int r = ht_check(t, n, v, AURORA_RIGHT_DUP, &s);
    if (r)
        return r;
    return ht_install(t, n, t[s].f, min, cloexec, t[s].rights & mask, rnd);
}

int ht_reduce(struct fdesc *t, int n, int64_t v, uint32_t mask)
{
    int s = ht_slot(t, n, v);
    if (s < 0)
        return AE_BADF;
    t[s].rights &= mask;
    return 0;
}

struct file *ht_take(struct fdesc *t, int slot)
{
    struct file *f = t[slot].f;
    t[slot].f = NULL;
    t[slot].cloexec = false;
    t[slot].rights = 0; /* the tag stays, so the next fill differs from it */
    return f;
}

/* ---- rights per call ------------------------------------------------------ */

#define R AURORA_RIGHT_READ
#define W AURORA_RIGHT_WRITE
#define C AURORA_RIGHT_CONTROL
#define D AURORA_RIGHT_DUP

static const struct { uint16_t nr; uint8_t arg; uint8_t rights; } sys_table[] = {
    { SYS_READ, 0, R },        { SYS_WRITE, 0, W },      { SYS_GETDENTS, 0, R },  { SYS_DUP, 0, D },
    { SYS_DUP3, 0, D },        { SYS_IOCTL, 0, C },      { SYS_FTRUNCATE, 0, W }, { SYS_FCHMOD, 0, C },
    { SYS_FSYNC, 0, W },       { SYS_CONNECT, 0, C },    { SYS_SEND, 0, W },      { SYS_RECV, 0, R },
    { SYS_BIND, 0, C },        { SYS_SENDTO, 0, W },     { SYS_RECVFROM, 0, R },  { SYS_ACCEPT, 0, R },
    { SYS_SENDMSG, 0, W },     { SYS_RECVMSG, 0, R },    { SYS_BIND2, 0, C },     { SYS_LISTEN, 0, C },
    { SYS_ACCEPT2, 0, R },     { SYS_CONNECT2, 0, C },   { SYS_SENDTO2, 0, W },   { SYS_RECVFROM2, 0, R },
    { SYS_SOCKOPT, 0, C },     { SYS_SHUTDOWN, 0, C },   { SYS_HANDLE_DUP, 0, D },{ SYS_HANDLE_SEND, 0, W },
    { SYS_HANDLE_RECV, 0, R }, { SYS_DEVICE_MMIO, 0, C },{ SYS_DEVICE_IRQ, 0, C },{ SYS_DEVICE_DMA, 0, C },
    { SYS_DEVICE_RING, 0, C }, { SYS_DEVICE_PIO, 0, C }, { SYS_DEVICE_CTL, 0, C }, /* 2.0c; DEVICE_INFO needs none */
};

uint32_t handle_sys_rights(uint64_t nr, const uint64_t args[6], int *argi)
{
    *argi = 0;
    if (nr == SYS_FCNTL) {
        if (args[1] == AURORA_F_DUPFD || args[1] == AURORA_F_DUPFD_CLOEXEC)
            return D;
        return args[1] == AURORA_F_SETFL ? C : 0;
    }
    if (nr == SYS_MMAP) {
        if (args[3] & AURORA_MAP_ANONYMOUS)
            return 0;
        *argi = 4;
        uint32_t need = AURORA_RIGHT_MAP | R; /* a mapping can always be read */
        if ((args[3] & AURORA_MAP_SHARED) && (args[2] & AURORA_PROT_WRITE))
            need |= W;
        return need;
    }
    for (unsigned i = 0; i < sizeof sys_table / sizeof sys_table[0]; i++)
        if (sys_table[i].nr == nr) {
            *argi = sys_table[i].arg;
            return sys_table[i].rights;
        }
    return 0;
}

uint32_t handle_aio_rights(unsigned opcode)
{
    switch (opcode) {
    case AURORA_AIO_OP_READ:
    case AURORA_AIO_OP_RECV:
    case AURORA_AIO_OP_ACCEPT: return R;
    case AURORA_AIO_OP_WRITE:
    case AURORA_AIO_OP_SEND:
    case AURORA_AIO_OP_FSYNC: return W;
    case AURORA_AIO_OP_CONNECT: return C;
    default: return 0; /* NOP, POLL (readiness only), TIMEOUT, CANCEL */
    }
}

uint32_t handle_default_rights(uint32_t acc, bool map)
{
    uint32_t r = AURORA_RIGHT_CONTROL | AURORA_RIGHT_DUP | AURORA_RIGHT_TRANSFER;
    acc &= AURORA_O_ACCMODE;
    if (acc != AURORA_O_WRONLY)
        r |= R;
    if (acc != AURORA_O_RDONLY)
        r |= W;
    if (map)
        r |= AURORA_RIGHT_MAP;
    return r;
}
