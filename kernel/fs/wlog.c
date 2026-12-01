/* 0.9e: block-layer write log over QEMU's debug console (fs/wlog.h). */
#include "fs/wlog.h"
#include "fs/pfs.h"
#include "core/log.h"
#include "arch/x86_64/io.h"
#include "lib.h"

#define DEBUGCON 0xE9

#ifdef AURORA_TEST
static struct pfs_blockdev *inner;
static struct pfs_blockdev wrapped;
static bool active;
static uint64_t seq;

static void out_bytes(const void *p, size_t n)
{
    __asm__ volatile("rep outsb" : "+S"(p), "+c"(n) : "d"((uint16_t)DEBUGCON) : "memory");
}

static void out_u64(uint64_t v) { out_bytes(&v, 8); }

static int w_read(void *ctx, uint64_t block, void *buf)
{
    UNUSED(ctx);
    return inner->read(inner->ctx, block, buf);
}

static int w_write(void *ctx, uint64_t block, const void *buf)
{
    UNUSED(ctx);
    int r = inner->write(inner->ctx, block, buf);
    uint8_t res = r == 0 ? 0 : 1;
    out_bytes("W", 1);
    out_u64(seq++);
    out_u64(block);
    out_bytes(&res, 1);
    out_bytes(buf, PFS_BLOCK);
    return r;
}

static int w_flush(void *ctx)
{
    UNUSED(ctx);
    int r = inner->flush(inner->ctx);
    uint8_t res = r == 0 ? 0 : 1;
    out_bytes("F", 1);
    out_u64(seq++);
    out_bytes(&res, 1);
    return r;
}

struct pfs_blockdev *wlog_wrap(struct pfs_blockdev *dev)
{
    /* QEMU's isa-debugcon reads back 0xE9; without it the port floats. */
    if (dev && inb(DEBUGCON) == 0xE9) {
        inner = dev;
        wrapped = (struct pfs_blockdev){ NULL, dev->nblocks, w_read, w_write, w_flush };
        out_bytes("AWLOG1\0\0", 8);
        active = true;
        klog("wlog: logging data-disk writes and flushes to the debug console");
        return &wrapped;
    }
    return dev;
}

bool wlog_active(void) { return active; }

bool wlog_mark(const char *text)
{
    if (!active)
        return false;
    uint16_t n = (uint16_t)MIN(strlen(text), (size_t)1024);
    out_bytes("M", 1);
    out_u64(seq++);
    out_bytes(&n, 2);
    out_bytes(text, n);
    return true;
}
#else
/* Release builds never log. */
struct pfs_blockdev *wlog_wrap(struct pfs_blockdev *dev) { return dev; }
bool wlog_active(void) { return false; }
bool wlog_mark(const char *text)
{
    UNUSED(text);
    return false;
}
#endif
