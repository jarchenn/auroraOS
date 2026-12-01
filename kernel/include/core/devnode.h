#ifndef AURORA_DEVNODE_H
#define AURORA_DEVNODE_H
#include "types.h"

/* 0.8: registered device nodes (/dev/pstore, /dev/audio, /dev/disk/<name>,
 * /dev/boot/<file>, /dev/disks). Each open gets a struct file of kind
 * FK_DEV8 with its own position; the node's operations work on byte
 * offsets. Everything runs under the BKL. */
struct file;
struct process;

struct dev8_ops {
    /* Optional: called on open; non-zero (AE_*) refuses it. */
    int (*open)(void *ctx, struct file *f);
    void (*close)(void *ctx, struct file *f);
    /* Byte-addressed I/O on kernel buffers; return bytes or AE_*. NULL =
     * not supported. */
    long (*read)(void *ctx, struct file *f, uint64_t pos, void *buf, size_t len);
    long (*write)(void *ctx, struct file *f, uint64_t pos, const void *buf, size_t len);
    long (*ioctl)(void *ctx, struct file *f, struct process *p, uint64_t req, uint64_t arg);
    int (*poll)(void *ctx, struct file *f, int events);
    uint64_t (*size)(void *ctx); /* for SEEK_END and stat; NULL = 0 */
};

#define DEV8_ROOT_ONLY 1u
#define DEV8_BLOCK 2u     /* stat reports S_IFBLK */
#define DEV8_STREAM 4u    /* no position (lseek fails) */

bool dev8_register(const char *path, const struct dev8_ops *ops, void *ctx, uint32_t flags);
/* Lookup used by file.c. */
int dev8_find(const char *path);
const char *dev8_path(int i);
struct file *dev8_open(struct process *p, int idx, uint32_t flags, int *err);
long dev8_read(struct process *p, struct file *f, uint64_t ubuf, uint64_t len);
long dev8_write(struct process *p, struct file *f, uint64_t ubuf, uint64_t len);
long dev8_lseek(struct file *f, int64_t off, int whence);
long dev8_ioctl(struct process *p, struct file *f, uint64_t req, uint64_t arg);
int dev8_poll(struct file *f, int events);
void dev8_close(struct file *f);
void dev8_stat(int idx, struct file *f, void *aurora_stat);

#endif
