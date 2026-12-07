#ifndef AURORA_FILE_H
#define AURORA_FILE_H
#include "types.h"
#include "abi/aurora_abi.h"
#include "fs/vfs.h"

/* Open file descriptions (0.6). A process's descriptor table points at
 * reference-counted `struct file`s; dup, fork and descriptor passing to a
 * spawned child share one description (and so one offset). The last
 * reference closes the underlying object.
 *
 * All operations run under the BKL. Blocking operations drop it while they
 * sleep (the scheduler does that) and re-check everything afterwards,
 * including that the user buffer is still mapped. */

#define PIPE_SIZE 4096u /* also PIPE_BUF: writes up to this size are atomic */

enum file_kind {
    FK_NONE = 0,
    FK_VFS,     /* regular file (VFS handle) */
    FK_DIR,     /* directory opened for getdents */
    FK_PIPE_R,
    FK_PIPE_W,
    FK_SOCKET,
    FK_NULL,    /* /dev/null */
    FK_ZERO,    /* /dev/zero */
    FK_RANDOM,  /* /dev/urandom */
    FK_TTY,     /* pseudo-terminal slave */
    FK_SHM,     /* shared-memory object (0.7) */
    FK_LOCAL,   /* connected local message socket (0.7) */
    FK_LISTEN,  /* listening local socket (0.7) */
    FK_DISPLAY, /* /dev/display (0.7) */
    FK_INPUT,   /* /dev/input (0.7) */
    FK_PTM,     /* pseudo-terminal master from /dev/ptmx (0.7) */
    FK_CONSOLE, /* /dev/console: writes go to the kernel log (0.7) */
    FK_DEV8,    /* registered device node (0.8, core/devnode.h) */
    FK_AIO,     /* asynchronous I/O ring (2.0d, core/aio.h) */
    FK_DEVICE,  /* device handle (2.0b, core/hdev.h) */
    FK_IRQ,     /* interrupt handle (2.0b, core/hdev.h) */
};

struct pipe {
    uint8_t buf[PIPE_SIZE];
    uint32_t r, w; /* free-running indexes */
    int readers, writers;
};

struct pty;
struct process;
struct shm_obj;
struct local_end;
struct local_listener;
struct aio_ring;
struct hdev;
struct hirq;

struct file {
    int refs;
    uint8_t kind;
    uint32_t flags; /* AURORA_O_ACCMODE | O_APPEND | O_NONBLOCK */
    int handle;     /* VFS handle or socket */
    struct pipe *pipe;
    struct pty *pty;               /* FK_TTY, FK_PTM */
    struct shm_obj *shm;           /* FK_SHM */
    struct local_end *lend;        /* FK_LOCAL */
    struct local_listener *llisten;/* FK_LISTEN */
    uint32_t dir_index;
    int dev8;     /* FK_DEV8: node index */
    uint64_t pos; /* FK_DEV8: byte position */
    void *dev8_priv; /* FK_DEV8: per-open state of the driver */
    struct aio_ring *aio; /* FK_AIO (2.0d) */
    struct hdev *hdev;    /* FK_DEVICE (2.0b) */
    struct hirq *hirq;    /* FK_IRQ (2.0b) */
    bool bound;           /* 2.0c: derived from a device bound to this process: never leaves it */
    uint64_t ino;
    char path[VFS_PATH_MAX + 1]; /* directory path (FK_DIR) / file path */
};

struct file *file_new(uint8_t kind, uint32_t flags);
void file_ref(struct file *f);
void file_put(struct file *f);
int file_pipe(struct file **rd, struct file **wr);
/* Opens a device node under /dev; returns NULL (and *err) if `path` is not
 * a device. */
struct file *file_open_device(struct process *p, const char *path, uint32_t flags, int *err);
bool file_is_device_path(const char *path, struct aurora_stat *st);

long file_read(struct process *p, struct file *f, uint64_t ubuf, uint64_t len);
long file_write(struct process *p, struct file *f, uint64_t ubuf, uint64_t len);
/* 2.0d: positional read/write at `off` without moving the descriptor's
 * offset (regular files only; AE_SPIPE otherwise). */
long file_pread(struct process *p, struct file *f, uint64_t ubuf, uint64_t len, uint64_t off);
long file_pwrite(struct process *p, struct file *f, uint64_t ubuf, uint64_t len, uint64_t off);
/* 2.0d: a blocking point must not sleep: the description is O_NONBLOCK, or
 * the current task runs a ring operation (task->aio_nowait), which parks
 * instead of sleeping. Every "would block" check uses this. */
bool file_nonblock(const struct file *f);
/* 2.0d: whether a descriptor may leave the process (fork, spawn,
 * descriptor passing): rings may not. */
bool file_inheritable(const struct file *f);
long file_lseek(struct file *f, int64_t off, int whence);
int file_stat(struct file *f, struct aurora_stat *st);
long file_getdents(struct process *p, struct file *f, uint64_t ubuf, uint64_t len);
long file_ioctl(struct process *p, struct file *f, uint64_t req, uint64_t arg);
/* Readiness without blocking: returns AURORA_POLL* bits from `events`
 * (plus HUP/ERR, which are always reported). */
int file_poll(struct file *f, int events);
bool file_is_socket(const struct file *f);
struct file *file_shm_create(uint64_t bytes, int *err);

/* Woken whenever a pipe, pty or descriptor changes state (poll/select). */
extern int g_poll_wq;
void file_poll_wake(void);

uint64_t file_random64(void);
/* 2.0b: the rights a new handle to f starts with (core/handle.h). */
uint32_t file_default_rights(const struct file *f);
/* 2.0b: AURORA_HK_* for SYS_HANDLE_INFO, and an object identifier. */
uint32_t file_handle_kind(const struct file *f);

#endif
