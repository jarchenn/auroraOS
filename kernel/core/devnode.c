/* Registered device nodes (0.8); see core/devnode.h. */
#include "core/devnode.h"
#include "core/file.h"
#include "core/process.h"
#include "memory/heap.h"
#include "fs/vfs.h"
#include "lib.h"

#define DEV8_MAX 48
#define CHUNK 65536

static struct dev8_node { /* named: see D-1.1-12 */
    char path[48];
    const struct dev8_ops *ops;
    void *ctx;
    uint32_t flags;
} nodes[DEV8_MAX];
static int nnodes;

bool dev8_register(const char *path, const struct dev8_ops *ops, void *ctx, uint32_t flags)
{
    if (nnodes >= DEV8_MAX || strlen(path) >= sizeof nodes[0].path || dev8_find(path) >= 0)
        return false;
    str_copy(nodes[nnodes].path, path, sizeof nodes[0].path);
    nodes[nnodes].ops = ops;
    nodes[nnodes].ctx = ctx;
    nodes[nnodes].flags = flags;
    nnodes++;
    return true;
}

int dev8_find(const char *path)
{
    for (int i = 0; i < nnodes; i++)
        if (!strcmp(nodes[i].path, path))
            return i;
    return -1;
}

const char *dev8_path(int i) { return i >= 0 && i < nnodes ? nodes[i].path : NULL; }

struct file *dev8_open(struct process *p, int idx, uint32_t flags, int *err)
{
    if (idx < 0 || idx >= nnodes) {
        *err = VFS_ENOENT;
        return NULL;
    }
    if ((nodes[idx].flags & DEV8_ROOT_ONLY) && p->uid != 0) {
        *err = AE_ACCES;
        return NULL;
    }
    struct file *f = file_new(FK_DEV8, flags);
    if (!f) {
        *err = AE_NOMEM;
        return NULL;
    }
    f->dev8 = idx;
    f->pos = 0;
    f->ino = 100 + (uint64_t)idx;
    f->flags = (f->flags & ~AURORA_O_ACCMODE) | (flags & (AURORA_O_ACCMODE | AURORA_O_NONBLOCK));
    if (nodes[idx].ops->open) {
        int r = nodes[idx].ops->open(nodes[idx].ctx, f);
        if (r) {
            f->kind = FK_NONE; /* no close callback */
            file_put(f);
            *err = r;
            return NULL;
        }
    }
    return f;
}

static bool readable(const struct file *f) { return (f->flags & AURORA_O_ACCMODE) != AURORA_O_WRONLY; }
static bool writable(const struct file *f) { return (f->flags & AURORA_O_ACCMODE) != AURORA_O_RDONLY; }

long dev8_read(struct process *p, struct file *f, uint64_t ubuf, uint64_t len)
{
    const struct dev8_ops *o = nodes[f->dev8].ops;
    if (!o->read || !readable(f))
        return AE_BADF;
    if (!len)
        return 0;
    if (!user_range_ok(p, ubuf, len, true))
        return AE_FAULT;
    size_t cap = (size_t)MIN(len, (uint64_t)CHUNK);
    uint8_t *tmp = kmalloc(cap);
    if (!tmp)
        return AE_NOMEM;
    uint64_t done = 0;
    long r = 0;
    while (done < len) {
        size_t n = (size_t)MIN(len - done, (uint64_t)cap);
        r = o->read(nodes[f->dev8].ctx, f, f->pos, tmp, n);
        if (r <= 0)
            break;
        /* The buffer may have been unmapped while a driver slept. */
        if (copy_to_user(p, ubuf + done, tmp, (uint64_t)r)) {
            r = AE_FAULT;
            break;
        }
        if (!(nodes[f->dev8].flags & DEV8_STREAM))
            f->pos += (uint64_t)r;
        done += (uint64_t)r;
        if ((size_t)r < n || (nodes[f->dev8].flags & DEV8_STREAM))
            break;
    }
    kfree(tmp);
    return done ? (long)done : r;
}

long dev8_write(struct process *p, struct file *f, uint64_t ubuf, uint64_t len)
{
    const struct dev8_ops *o = nodes[f->dev8].ops;
    if (!o->write || !writable(f))
        return AE_BADF;
    if (!len)
        return 0;
    size_t cap = (size_t)MIN(len, (uint64_t)CHUNK);
    uint8_t *tmp = kmalloc(cap);
    if (!tmp)
        return AE_NOMEM;
    uint64_t done = 0;
    long r = 0;
    while (done < len) {
        size_t n = (size_t)MIN(len - done, (uint64_t)cap);
        if (copy_from_user(p, tmp, ubuf + done, n)) {
            r = AE_FAULT;
            break;
        }
        r = o->write(nodes[f->dev8].ctx, f, f->pos, tmp, n);
        if (r <= 0)
            break;
        if (!(nodes[f->dev8].flags & DEV8_STREAM))
            f->pos += (uint64_t)r;
        done += (uint64_t)r;
        if ((size_t)r < n)
            break;
    }
    kfree(tmp);
    return done ? (long)done : r;
}

long dev8_lseek(struct file *f, int64_t off, int whence)
{
    if (nodes[f->dev8].flags & DEV8_STREAM)
        return AE_SPIPE;
    const struct dev8_ops *o = nodes[f->dev8].ops;
    int64_t base;
    if (whence == AURORA_SEEK_SET)
        base = 0;
    else if (whence == AURORA_SEEK_CUR)
        base = (int64_t)f->pos;
    else if (whence == AURORA_SEEK_END)
        base = o->size ? (int64_t)o->size(nodes[f->dev8].ctx) : 0;
    else
        return AE_INVAL;
    int64_t pos = base + off;
    if (pos < 0)
        return AE_INVAL;
    f->pos = (uint64_t)pos;
    return pos;
}

long dev8_ioctl(struct process *p, struct file *f, uint64_t req, uint64_t arg)
{
    const struct dev8_ops *o = nodes[f->dev8].ops;
    return o->ioctl ? o->ioctl(nodes[f->dev8].ctx, f, p, req, arg) : AE_NOTTY;
}

int dev8_poll(struct file *f, int events)
{
    const struct dev8_ops *o = nodes[f->dev8].ops;
    if (o->poll)
        return o->poll(nodes[f->dev8].ctx, f, events);
    return events & (AURORA_POLLIN | AURORA_POLLOUT);
}

void dev8_close(struct file *f)
{
    const struct dev8_ops *o = nodes[f->dev8].ops;
    if (o->close)
        o->close(nodes[f->dev8].ctx, f);
}

void dev8_stat(int idx, struct file *f, void *out)
{
    struct aurora_stat *st = out;
    memset(st, 0, sizeof *st);
    st->dev = 2;
    st->ino = 100 + (uint64_t)idx;
    st->mode = ((nodes[idx].flags & DEV8_BLOCK) ? AURORA_S_IFBLK : AURORA_S_IFCHR) |
               ((nodes[idx].flags & DEV8_ROOT_ONLY) ? 0600 : 0666);
    st->nlink = 1;
    st->rdev = st->ino;
    st->blksize = 4096;
    st->size = nodes[idx].ops->size ? nodes[idx].ops->size(nodes[idx].ctx) : 0;
    (void)f;
}
