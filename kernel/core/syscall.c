/* System call dispatch (int 0x80), 0.6 ABI (abi/aurora_abi.h). Every user
 * pointer is checked against the caller's address space before use, and
 * every result leaves as a value or -errno. Permission checks (mode bits,
 * owners, root) are made here: on the target and on its parent directory
 * for operations that change a directory. */
#include "core/process.h"
#include "core/file.h"
#include "core/pty.h"
#include "core/local.h"
#include "core/power.h"
#include "drivers/acpi_aml.h"
#include "drivers/cpuidle.h"
#include "drivers/display.h"
#include "memory/heap.h"
#include "core/boot.h"
#include "core/smptest.h"
#include "arch/percpu.h"
#include "memory/uvm.h"
#include "drivers/input.h"
#include "limine.h"
#include "memory/uvm.h"
#include "core/sched.h"
#include "core/spinlock.h"
#include "core/time.h"
#include "core/log.h"
#include "arch/cpu.h"
#include "arch/percpu.h"
#include "arch/x86_64/io.h"
#include "memory/physical.h"
#include "memory/virtual.h"
#include "fs/vfs.h"
#include "net/net.h"
#include "net/net_internal.h"
#include "net/frag.h"
#include "net/pf.h"
#include "core/users.h"
#include "kalloc.h"
#include "lib.h"
#include "core/trace.h"
#include "core/prof.h"
/* 0.9 */
#include "core/harden.h"
#include "core/random.h"
#include "core/kcov.h"
#include "core/clock.h"
#include "drivers/hpet.h" /* 2.2: time_ns_fine for CLOCK_MONOTONIC_RAW */
/* 2.0d */
#include "core/sysio.h"
#include "core/hdev.h"
#include "core/udrv.h"
#include "core/aio.h"

#ifndef AURORA_VERSION
#define AURORA_VERSION "0.7.0"
#endif

long sys_media(struct process *p, uint64_t op, uint64_t arg, uint64_t buf, uint64_t len);
long sys_snapshot(struct process *p, uint64_t op, uint64_t name, uint64_t arg, uint64_t len);
long sys_quota(struct process *p, uint64_t op, uint64_t uid, uint64_t arg);

long errno_from(long e)
{
    if (e >= 0)
        return e;
    switch (e) {
    case VFS_ENOENT: return -AURORA_ENOENT;
    case VFS_EEXIST: return -AURORA_EEXIST;
    case VFS_ENOTDIR: return -AURORA_ENOTDIR;
    case VFS_EISDIR: return -AURORA_EISDIR;
    case VFS_EROFS: return -AURORA_EROFS;
    case VFS_ENOSPC: return -AURORA_ENOSPC;
    case VFS_EINVAL: return -AURORA_EINVAL;
    case VFS_EBADF: return -AURORA_EBADF;
    case VFS_ENAMETOOLONG: return -AURORA_ENAMETOOLONG;
    case VFS_EMFILE: return -AURORA_ENFILE;
    case VFS_ENOMEM: return -AURORA_ENOMEM;
    case VFS_EFBIG: return -AURORA_EFBIG;
    case VFS_EBADARCHIVE: return -AURORA_EIO;
    case VFS_EBUSY: return -AURORA_EBUSY;
    case VFS_ENOTEMPTY: return -AURORA_ENOTEMPTY;
    case VFS_EIO: return -AURORA_EIO;
    case VFS_EXDEV: return -AURORA_EXDEV;
    case VFS_EDQUOT: return -AURORA_EDQUOT;
    case VFS_ENOTSUP: return -AURORA_ENOTSUP;
    case AE_FAULT: return -AURORA_EFAULT;
    case AE_NOSYS: return -AURORA_ENOSYS;
    case AE_BADF: return -AURORA_EBADF;
    case AE_INVAL: return -AURORA_EINVAL;
    case AE_NOMEM: return -AURORA_ENOMEM;
    case AE_CHILD: return -AURORA_ECHILD;
    case AE_NOEXEC: return -AURORA_ENOEXEC;
    case AE_PROCLIM: return -AURORA_EAGAIN;
    case AE_TIMEDOUT: return -AURORA_ETIMEDOUT;
    case AE_CONNREFUSED: return -AURORA_ECONNREFUSED;
    case AE_HOSTUNREACH: return -AURORA_EHOSTUNREACH;
    case AE_NETDOWN: return -AURORA_ENETDOWN;
    case AE_NOTFOUND: return -AURORA_ENOENT;
    case AE_INTR: return -AURORA_EINTR;
    case AE_CONNRESET: return -AURORA_ECONNRESET;
    case AE_ADDRINUSE: return -AURORA_EADDRINUSE;
    case AE_PERM: return -AURORA_EPERM;
    case AE_ACCES: return -AURORA_EACCES;
    case AE_SRCH: return -AURORA_ESRCH;
    case AE_PIPE: return -AURORA_EPIPE;
    case AE_AGAIN: return -AURORA_EAGAIN;
    case AE_NOTTY: return -AURORA_ENOTTY;
    case AE_SPIPE: return -AURORA_ESPIPE;
    case AE_2BIG: return -AURORA_E2BIG;
    case AE_MFILE: return -AURORA_EMFILE;
    case AE_NOTSOCK: return -AURORA_ENOTSOCK;
    case AE_RANGE: return -AURORA_ERANGE;
    case AE_DEADLK: return -AURORA_EDEADLK;
    case AE_XDEV: return -AURORA_EXDEV;
    case AE_IO: return -AURORA_EIO;
    case AE_NOTSUP: return -AURORA_ENOTSUP;
    case AE_BUSY: return -AURORA_EBUSY;
    case AE_NODEV: return -AURORA_ENODEV;
    case AE_INPROGRESS: return -AURORA_EINPROGRESS;
    case AE_NOTCONN: return -AURORA_ENOTCONN;
    case AE_ISCONN: return -AURORA_EISCONN;
    case AE_AFNOSUPPORT: return -AURORA_EAFNOSUPPORT;
    case AE_MSGSIZE: return -AURORA_EMSGSIZE;
    case AE_ADDRNOTAVAIL: return -AURORA_EADDRNOTAVAIL;
    case AE_OPNOTSUPP: return -AURORA_EOPNOTSUPP;
    case AE_NOPROTOOPT: return -AURORA_ENOPROTOOPT;
    case AE_NETUNREACH: return -AURORA_ENETUNREACH;
    case AE_ALREADY: return -AURORA_EALREADY;
    case AE_TIME: return -AURORA_ETIME;
    case AE_CANCELED: return -AURORA_ECANCELED;
    default: return -AURORA_EIO;
    }
}

/* ---- paths and permissions ----------------------------------------------- */

static int get_path(struct process *p, uint64_t upath, char *norm)
{
    char raw[VFS_PATH_MAX + 1];
    int r = copy_string_from_user(p, upath, raw, sizeof raw);
    if (r < 0)
        return r == AE_INVAL ? VFS_ENAMETOOLONG : r;
    if (!raw[0])
        return VFS_ENOENT;
    r = vfs_normalize(p->cwd, raw, norm, VFS_PATH_MAX + 1);
    /* 1.3: search permission on every ancestor directory. */
    return r ? r : users_walk(p, norm);
}

/* want: AURORA_R_OK | W_OK | X_OK against the node's mode and owner. */
static bool may(const struct process *p, const struct vfs_stat *st, int want)
{
    if (p->uid == 0) {
        /* Root bypasses read/write bits; execute needs some x bit (files). */
        return !(want & AURORA_X_OK) || st->type == VFS_DIR || (st->mode & 0111);
    }
    unsigned bits = st->uid == p->uid ? (st->mode >> 6) & 7 : st->gid == p->gid ? (st->mode >> 3) & 7 : st->mode & 7;
    return (bits & (unsigned)want) == (unsigned)want;
}

static int parent_of(const char *norm, char *parent)
{
    char name[VFS_NAME_MAX + 1];
    return vfs_split(norm, parent, VFS_PATH_MAX + 1, name, sizeof name);
}

/* The caller may add or remove entries in the directory holding `norm`. */
static int check_dir_write(struct process *p, const char *norm)
{
    char parent[VFS_PATH_MAX + 1];
    int r = parent_of(norm, parent);
    if (r)
        return r;
    struct vfs_stat st;
    r = vfs_stat(parent, &st);
    if (r)
        return r;
    if (st.type != VFS_DIR)
        return VFS_ENOTDIR;
    return may(p, &st, AURORA_W_OK | AURORA_X_OK) ? 0 : AE_ACCES;
}

/* Removing or renaming `norm`: directory write access plus the sticky rule
 * (in a sticky directory only the owner of the entry or of the directory,
 * or root, may remove it). */
static int check_remove(struct process *p, const char *norm)
{
    int r = check_dir_write(p, norm);
    if (r)
        return r;
    char parent[VFS_PATH_MAX + 1];
    struct vfs_stat dst, st;
    if (parent_of(norm, parent) || vfs_stat(parent, &dst) || vfs_stat(norm, &st))
        return 0;
    if ((dst.mode & 01000) && p->uid != 0 && p->uid != st.uid && p->uid != dst.uid)
        return AE_PERM;
    return 0;
}

static struct vfs_cred cred_for(struct process *p, uint32_t mode)
{
    struct vfs_cred c = { p->uid, p->gid, (uint16_t)(mode & 07777 & ~p->umask) };
    return c;
}

/* ---- files ----------------------------------------------------------------- */

static long sys_open(struct process *p, uint64_t upath, uint32_t flags, uint32_t mode)
{
    char path[VFS_PATH_MAX + 1];
    int r = get_path(p, upath, path);
    if (r)
        return r;
    bool cloexec = flags & AURORA_O_CLOEXEC;
    uint32_t fflags = flags & (AURORA_O_ACCMODE | AURORA_O_APPEND | AURORA_O_NONBLOCK);
    uint32_t acc = flags & AURORA_O_ACCMODE;
    if (acc == 3)
        return AE_INVAL;
    struct file *f = NULL;
    if (str_starts_with(path, "/dev/") && file_is_device_path(path, NULL)) {
        r = users_check_device(p, path);
        if (r)
            return r;
        f = file_open_device(p, path, fflags, &r);
        if (!f)
            return r;
        int fd = proc_fd_install(p, f, 0, cloexec);
        if (fd < 0)
            file_put(f);
        return fd;
    }
    r = users_check_open(p, path, flags);
    if (r)
        return r;
    struct vfs_stat st;
    r = vfs_stat(path, &st);
    if (r == VFS_OK) {
        if ((flags & AURORA_O_CREAT) && (flags & AURORA_O_EXCL))
            return VFS_EEXIST;
        int want = (acc != AURORA_O_WRONLY ? AURORA_R_OK : 0) | (acc != AURORA_O_RDONLY ? AURORA_W_OK : 0);
        if (flags & AURORA_O_TRUNC)
            want |= AURORA_W_OK;
        if (st.type == VFS_DIR) {
            if (acc != AURORA_O_RDONLY)
                return VFS_EISDIR;
            if (!may(p, &st, AURORA_R_OK))
                return AE_ACCES;
            f = file_new(FK_DIR, fflags);
            if (!f)
                return AE_NOMEM;
            str_copy(f->path, path, sizeof f->path);
            f->ino = st.ino;
            /* 2.0b: policy at minting: a directory handle carries the write
             * right when mode bits, uid and the sandbox allow writing there
             * (it bounds what a sandbox built from it may grant). */
            uint32_t rights = file_default_rights(f);
            if (may(p, &st, AURORA_W_OK) && (!p->sb || sb_allows(p->sb, path, AURORA_SB_WRITE)))
                rights |= AURORA_RIGHT_WRITE;
            int fd = proc_fd_install_r(p, f, 0, cloexec, rights);
            if (fd < 0)
                file_put(f);
            return fd;
        }
        if (flags & AURORA_O_DIRECTORY)
            return VFS_ENOTDIR;
        if (!may(p, &st, want))
            return AE_ACCES;
    } else if (r == VFS_ENOENT && (flags & AURORA_O_CREAT)) {
        r = check_dir_write(p, path);
        if (r)
            return r;
    } else {
        return r;
    }
    unsigned vf = 0;
    if (acc != AURORA_O_WRONLY) vf |= VFS_O_READ;
    if (acc != AURORA_O_RDONLY) vf |= VFS_O_WRITE;
    if (flags & AURORA_O_CREAT) vf |= VFS_O_CREATE;
    if (flags & AURORA_O_TRUNC) vf |= VFS_O_TRUNC | VFS_O_WRITE;
    if (flags & AURORA_O_EXCL) vf |= VFS_O_EXCL;
    if (flags & AURORA_O_APPEND) vf |= VFS_O_APPEND;
    if (!(vf & VFS_O_WRITE) && (vf & VFS_O_TRUNC))
        vf |= VFS_O_WRITE;
    struct vfs_cred c = cred_for(p, mode);
    int h = vfs_open_as(path, vf, &c);
    if (h < 0)
        return h;
    f = file_new(FK_VFS, fflags);
    if (!f) {
        vfs_close(h);
        return AE_NOMEM;
    }
    f->handle = h;
    str_copy(f->path, path, sizeof f->path);
    int fd = proc_fd_install(p, f, 0, cloexec);
    if (fd < 0)
        file_put(f);
    return fd;
}

static long sys_stat(struct process *p, uint64_t upath, uint64_t ust)
{
    char path[VFS_PATH_MAX + 1];
    int r = get_path(p, upath, path);
    if (r)
        return r;
    struct aurora_stat st;
    r = str_starts_with(path, "/dev/") ? users_check_device(p, path) : users_check_path(p, "stat", path, AURORA_SB_READ);
    if (r)
        return r;
    if (!file_is_device_path(path, &st)) {
        struct vfs_stat v;
        r = vfs_stat(path, &v);
        if (r)
            return r;
        memset(&st, 0, sizeof st);
        st.dev = 1;
        st.ino = v.ino;
        st.mode = (v.type == VFS_DIR ? AURORA_S_IFDIR : AURORA_S_IFREG) | v.mode;
        st.nlink = 1;
        st.uid = v.uid;
        st.gid = v.gid;
        st.size = v.size;
        st.blksize = 4096;
        st.blocks = (v.size + 511) / 512;
        st.atime = st.mtime = st.ctime = v.mtime;
    }
    return copy_to_user(p, ust, &st, sizeof st);
}

static long sys_mkdir(struct process *p, uint64_t upath, uint32_t mode)
{
    char path[VFS_PATH_MAX + 1];
    int r = get_path(p, upath, path);
    if (r)
        return r;
    r = users_check_entry(p, "mkdir", path);
    if (r)
        return r;
    struct vfs_stat st;
    if (vfs_stat(path, &st) == VFS_OK)
        return VFS_EEXIST;
    r = check_dir_write(p, path);
    if (r)
        return r;
    struct vfs_cred c = cred_for(p, mode);
    return vfs_mkdir_as(path, &c);
}

static long sys_remove(struct process *p, uint64_t upath, bool dir)
{
    char path[VFS_PATH_MAX + 1];
    int r = get_path(p, upath, path);
    if (r)
        return r;
    r = users_check_entry(p, dir ? "rmdir" : "unlink", path);
    if (r)
        return r;
    struct vfs_stat st;
    r = vfs_stat(path, &st);
    if (r)
        return r;
    if (dir && st.type != VFS_DIR)
        return VFS_ENOTDIR;
    if (!dir && st.type == VFS_DIR)
        return VFS_EISDIR;
    if (!strcmp(path, p->cwd) && dir)
        return VFS_EBUSY;
    r = check_remove(p, path);
    return r ? r : vfs_remove(path);
}

static long sys_rename(struct process *p, uint64_t ufrom, uint64_t uto)
{
    char from[VFS_PATH_MAX + 1], to[VFS_PATH_MAX + 1];
    int r = get_path(p, ufrom, from);
    if (r)
        return r;
    r = get_path(p, uto, to);
    if (r)
        return r;
    r = users_check_entry(p, "rename", from);
    if (!r)
        r = users_check_entry(p, "rename", to);
    if (r)
        return r;
    r = check_remove(p, from);
    if (r)
        return r;
    struct vfs_stat st;
    r = vfs_stat(to, &st) == VFS_OK ? check_remove(p, to) : check_dir_write(p, to);
    return r ? r : vfs_rename(from, to);
}

static long sys_chmod(struct process *p, uint64_t upath, uint32_t mode)
{
    char path[VFS_PATH_MAX + 1];
    int r = get_path(p, upath, path);
    if (r)
        return r;
    r = users_check_modify(p, "chmod", path);
    if (r)
        return r;
    struct vfs_stat st;
    r = vfs_stat(path, &st);
    if (r)
        return r;
    if (p->uid != 0 && p->uid != st.uid)
        return AE_PERM;
    return vfs_chmod(path, (uint16_t)(mode & 07777));
}

static long sys_access(struct process *p, uint64_t upath, int mode)
{
    char path[VFS_PATH_MAX + 1];
    int r = get_path(p, upath, path);
    if (r)
        return r;
    if (file_is_device_path(path, NULL))
        return users_check_device(p, path);
    r = users_check_path(p, "access", path, (mode & AURORA_W_OK) ? AURORA_SB_READ | AURORA_SB_WRITE : AURORA_SB_READ);
    if (r)
        return r;
    struct vfs_stat st;
    r = vfs_stat(path, &st);
    if (r)
        return r;
    if ((mode & AURORA_W_OK) && st.readonly)
        return VFS_EROFS;
    return may(p, &st, mode & 7) ? 0 : AE_ACCES;
}

static long sys_truncate(struct process *p, uint64_t upath, int64_t len)
{
    char path[VFS_PATH_MAX + 1];
    int r = get_path(p, upath, path);
    if (r)
        return r;
    if (len < 0 || len > UINT32_MAX)
        return AE_INVAL;
    r = users_check_modify(p, "truncate", path);
    if (r)
        return r;
    struct vfs_stat st;
    r = vfs_stat(path, &st);
    if (r)
        return r;
    if (!may(p, &st, AURORA_W_OK))
        return AE_ACCES;
    return vfs_truncate(path, (uint32_t)len);
}

static long sys_chdir(struct process *p, uint64_t upath)
{
    char path[VFS_PATH_MAX + 1];
    int r = get_path(p, upath, path);
    if (r)
        return r;
    r = users_check_path(p, "chdir", path, AURORA_SB_READ);
    if (r)
        return r;
    struct vfs_stat st;
    r = vfs_stat(path, &st);
    if (r)
        return r;
    if (st.type != VFS_DIR)
        return VFS_ENOTDIR;
    if (!may(p, &st, AURORA_X_OK))
        return AE_ACCES;
    str_copy(p->cwd, path, sizeof p->cwd);
    return 0;
}

static long sys_getcwd(struct process *p, uint64_t ubuf, uint64_t size)
{
    size_t n = strlen(p->cwd) + 1;
    if (size < n)
        return AE_RANGE;
    int r = copy_to_user(p, ubuf, p->cwd, n);
    return r ? r : (long)n;
}

/* 2.0b: a duplicate keeps the rights of the original (never more). */
static long sys_dup3(struct process *p, int oldfd, int newfd, uint32_t flags)
{
    int s = proc_fd_slot(p, oldfd);
    if (s < 0 || newfd < 0 || newfd >= PROC_MAX_FDS)
        return AE_BADF;
    if (flags & ~(uint32_t)AURORA_O_CLOEXEC)
        return AE_INVAL; /* 1.0b: unknown flags are refused, so 1.x can define them */
    if (s == newfd)
        return flags ? AE_INVAL : newfd;
    struct file *f = p->fds[s].f;
    uint32_t rights = p->fds[s].rights;
    file_ref(f);
    if (p->fds[newfd].f)
        proc_fd_close(p, newfd);
    proc_fd_place(p, newfd, f, (flags & AURORA_O_CLOEXEC) != 0, rights);
    return newfd;
}

static long sys_fcntl(struct process *p, int fd, int cmd, uint64_t arg)
{
    int s = proc_fd_slot(p, fd);
    if (s < 0)
        return AE_BADF;
    struct file *f = p->fds[s].f;
    switch (cmd) {
    case AURORA_F_DUPFD:
    case AURORA_F_DUPFD_CLOEXEC: {
        if (arg >= PROC_MAX_FDS)
            return AE_INVAL;
        file_ref(f);
        int n = proc_fd_install_r(p, f, (int)arg, cmd == AURORA_F_DUPFD_CLOEXEC, p->fds[s].rights);
        if (n < 0)
            file_put(f);
        return n;
    }
    case AURORA_F_GETFD: return p->fds[s].cloexec ? AURORA_FD_CLOEXEC : 0;
    case AURORA_F_SETFD: p->fds[s].cloexec = (arg & AURORA_FD_CLOEXEC) != 0; return 0;
    case AURORA_F_GETFL: return f->flags;
    case AURORA_F_SETFL:
        f->flags = (f->flags & ~(uint32_t)(AURORA_O_APPEND | AURORA_O_NONBLOCK)) |
                   ((uint32_t)arg & (AURORA_O_APPEND | AURORA_O_NONBLOCK));
        return 0;
    default: return AE_INVAL;
    }
}

/* 1.0b: descriptor-creating calls refuse flags they do not know, so that
 * 1.x can define new ones (O_NONBLOCK and O_CLOEXEC are the 1.0 set). */
#define FD_FLAGS_OK(fl) (((fl) & ~(uint64_t)(AURORA_O_NONBLOCK | AURORA_O_CLOEXEC)) == 0)

static long sys_pipe2(struct process *p, uint64_t ufds, uint32_t flags)
{
    if (!FD_FLAGS_OK(flags))
        return AE_INVAL;
    if (!user_range_ok(p, ufds, 8, true))
        return AE_FAULT;
    struct file *r, *w;
    int e = file_pipe(&r, &w);
    if (e)
        return e;
    r->flags |= flags & AURORA_O_NONBLOCK;
    w->flags |= flags & AURORA_O_NONBLOCK;
    bool ce = flags & AURORA_O_CLOEXEC;
    int a = proc_fd_install(p, r, 0, ce);
    if (a < 0) {
        file_put(r);
        file_put(w);
        return a;
    }
    int b = proc_fd_install(p, w, 0, ce);
    if (b < 0) {
        proc_fd_close(p, a);
        file_put(w);
        return b;
    }
    int32_t fds[2] = { a, b };
    return copy_to_user(p, ufds, fds, sizeof fds);
}

#define POLL_MAX 64

static long sys_poll(struct process *p, uint64_t ufds, uint64_t n, int64_t timeout_ms)
{
    if (n > POLL_MAX)
        return AE_INVAL;
    struct aurora_pollfd fds[POLL_MAX];
    if (n && copy_from_user(p, fds, ufds, n * sizeof fds[0]))
        return AE_FAULT;
    uint64_t deadline = timeout_ms < 0 ? 0 : time_ms() + (uint64_t)timeout_ms;
    for (;;) {
        int ready = 0;
        bool sockets = false;
        /* 2.0c: registered before the checks, so a wake-up on another CPU
         * between a check and the block below is not lost (IRQ handles of
         * user-space drivers are raised from interrupt context). */
        sched_set_wait(&g_poll_wq);
        for (uint64_t i = 0; i < n; i++) {
            fds[i].revents = 0;
            if (fds[i].fd < 0)
                continue;
            struct file *f = proc_fd_get(p, fds[i].fd);
            if (!f) {
                fds[i].revents = AURORA_POLLNVAL;
            } else {
                sockets |= file_is_socket(f);
                fds[i].revents = (int16_t)sysio_poll(f, fds[i].events);
            }
            ready += fds[i].revents != 0;
        }
        uint64_t now = time_ms();
        if (ready || timeout_ms == 0 || (timeout_ms > 0 && now >= deadline)) {
            sched_set_wait(NULL);
            if (n && copy_to_user(p, ufds, fds, n * sizeof fds[0]))
                return AE_FAULT;
            return ready;
        }
        if (task_interrupted(sched_current())) {
            sched_set_wait(NULL);
            return AE_INTR;
        }
        /* Sockets have no poll wakeup: re-check them every 10 ms. */
        uint64_t wait = timeout_ms < 0 ? 0 : deadline - now;
        if (sockets && (wait == 0 || wait > 10))
            wait = 10;
        uint64_t fl = irq_save();
        sched_block(wait);
        irq_restore(fl);
    }
}

/* ---- memory ------------------------------------------------------------------ */

static uint8_t prot_of(uint64_t prot)
{
    return (uint8_t)(((prot & AURORA_PROT_READ) ? VMA_R : 0) | ((prot & AURORA_PROT_WRITE) ? VMA_W : 0) |
                     ((prot & AURORA_PROT_EXEC) ? VMA_X : 0));
}

/* 0.9b: randomized per exec (ASLR). */
static uint64_t mmap_base(const struct process *p) { return p->mm.mmap_base ? p->mm.mmap_base : AURORA_MMAP_BASE; }

static long place(struct process *p, uint64_t addr, uint64_t len, uint64_t flags, uint64_t *at)
{
    if (flags & AURORA_MAP_FIXED) {
        if ((addr & (PAGE_SIZE - 1)) || addr < AURORA_USER_BASE || addr + len > AURORA_USER_LIMIT)
            return AE_INVAL;
        *at = addr;
        return 0;
    }
    *at = mm_find_gap(&p->mm, addr ? ALIGN_UP(addr, PAGE_SIZE) : mmap_base(p), len);
    return *at ? 0 : AE_NOMEM;
}

/* MAP_SHARED (0.7): a shared-memory object, or a new anonymous one (shared
 * with children after fork). Files cannot be mapped shared. */
static long sys_mmap_shared(struct process *p, uint64_t addr, uint64_t len, uint64_t prot, uint64_t flags, int fd,
                            int64_t off)
{
    struct shm_obj *o;
    bool fresh = false;
    uint8_t deny = 0;
    if (flags & AURORA_MAP_ANONYMOUS) {
        o = shm_create(len);
        if (!o)
            return len > SHM_MAX ? AE_INVAL : AE_NOMEM;
        fresh = true;
        off = 0;
    } else {
        struct file *f = proc_fd_get(p, fd);
        if (!f)
            return AE_BADF;
        if (f->kind != FK_SHM)
            return AE_NOTSUP;
        o = f->shm;
        /* 2.0b: a handle without the write right maps read-only for good
         * (the dispatcher refused PROT_WRITE; mprotect may not add it). */
        if (!(p->fds[proc_fd_slot(p, fd)].rights & AURORA_RIGHT_WRITE))
            deny = VMA_W;
        if (off < 0 || (off & (PAGE_SIZE - 1)) || (uint64_t)off / PAGE_SIZE > o->npages ||
            len / PAGE_SIZE > o->npages - (uint64_t)off / PAGE_SIZE)
            return AE_INVAL;
    }
    uint64_t at;
    long r = place(p, addr, len, flags, &at);
    if (!r && mm_map_shared(&p->mm, at, len, prot_of(prot), o, (uint64_t)off / PAGE_SIZE))
        r = AE_NOMEM;
    if (!r && deny)
        mm_deny_prot(&p->mm, at, deny);
    if (fresh)
        shm_put(o); /* the region holds the object now (or nothing does) */
    return r ? r : (long)at;
}

static long sys_mmap(struct process *p, uint64_t addr, uint64_t len, uint64_t prot, uint64_t flags, int fd,
                     int64_t off)
{
    if (len == 0 || len > (1ull << 36))
        return AE_INVAL;
    if (flags & AURORA_MAP_JIT)
        return AE_NOTSUP; /* 0.9b: reserved opt-in for a future JIT, not implemented */
    if ((prot & AURORA_PROT_WRITE) && (prot & AURORA_PROT_EXEC))
        return AE_ACCES; /* W^X for user mappings too */
    if (flags & AURORA_MAP_SHARED) {
        if (flags & AURORA_MAP_PRIVATE)
            return AE_INVAL;
        return sys_mmap_shared(p, addr, ALIGN_UP(len, PAGE_SIZE), prot, flags, fd, off);
    }
    if (!(flags & AURORA_MAP_PRIVATE))
        return AE_INVAL;
    len = ALIGN_UP(len, PAGE_SIZE);
    struct file *f = NULL;
    if (!(flags & AURORA_MAP_ANONYMOUS)) {
        f = proc_fd_get(p, fd);
        if (!f)
            return AE_BADF;
        if (f->kind != FK_VFS || off < 0 || (off & (PAGE_SIZE - 1)))
            return AE_INVAL;
    }
    uint64_t at;
    if (flags & AURORA_MAP_FIXED) {
        if ((addr & (PAGE_SIZE - 1)) || addr < AURORA_USER_BASE || addr + len > AURORA_USER_LIMIT)
            return AE_INVAL;
        at = addr;
    } else {
        at = mm_find_gap(&p->mm, addr ? ALIGN_UP(addr, PAGE_SIZE) : mmap_base(p), len);
        if (!at)
            return AE_NOMEM;
    }
    if (mm_map(&p->mm, at, len, prot_of(prot), VMA_ANON))
        return AE_NOMEM;
    if (f) {
        /* Private file mapping: copy the file's bytes in now. */
        struct vfs_stat st;
        if (vfs_fstat(f->handle, &st) == VFS_OK && (uint64_t)off < st.size) {
            uint64_t n = MIN(len, st.size - (uint64_t)off);
            int save = vfs_tell(f->handle);
            char *tmp = kmalloc(4096);
            if (!tmp) {
                mm_unmap(&p->mm, at, len);
                return AE_NOMEM;
            }
            vfs_seek(f->handle, (uint32_t)off);
            for (uint64_t done = 0; done < n;) {
                int got = vfs_read(f->handle, tmp, MIN(4096u, n - done));
                if (got <= 0)
                    break;
                for (int k = 0; k < got;) {
                    uint8_t *d = mm_populate(&p->mm, at + done + (uint64_t)k);
                    size_t room = PAGE_SIZE - ((at + done + (uint64_t)k) & (PAGE_SIZE - 1));
                    size_t c = MIN(room, (size_t)(got - k));
                    if (!d)
                        break;
                    memcpy(d, tmp + k, c);
                    k += (int)c;
                }
                done += (uint64_t)got;
            }
            vfs_seek(f->handle, (uint32_t)save);
            kfree(tmp);
        }
    }
    return (long)at;
}

/* ---- signals -------------------------------------------------------------- */

#define BIT(sig) (1ull << ((sig) - 1))

static long sys_sigaction(struct process *p, int sig, uint64_t uact, uint64_t uold)
{
    if (sig < 1 || sig >= AURORA_NSIG)
        return AE_INVAL;
    struct aurora_sigaction old = { p->sig[sig].handler, p->sig[sig].restorer, p->sig[sig].mask, p->sig[sig].flags, 0 };
    if (uact) {
        if (sig == AURORA_SIGKILL || sig == AURORA_SIGSTOP)
            return AE_INVAL;
        struct aurora_sigaction a;
        int r = copy_from_user(p, &a, uact, sizeof a);
        if (r)
            return r;
        if (a.handler > AURORA_SIG_IGN && (a.handler >= 0x0000800000000000ull || !a.restorer))
            return AE_INVAL;
        p->sig[sig].handler = a.handler;
        p->sig[sig].restorer = a.restorer;
        p->sig[sig].mask = a.mask;
        p->sig[sig].flags = a.flags;
        /* Setting SIG_IGN discards a pending instance. */
        if (a.handler == AURORA_SIG_IGN) {
            __atomic_and_fetch(&p->sigpending, ~BIT(sig), __ATOMIC_SEQ_CST);
            for (int i = 0; i < p->nthreads; i++)
                __atomic_and_fetch(&p->threads[i]->sigpending, ~BIT(sig), __ATOMIC_SEQ_CST);
        }
    }
    if (uold)
        return copy_to_user(p, uold, &old, sizeof old);
    return 0;
}

static long sys_sigprocmask(struct process *p, int how, uint64_t uset, uint64_t uold)
{
    struct task *t = sched_current();
    uint64_t old = t->sigmask;
    if (uset) {
        uint64_t set;
        int r = copy_from_user(p, &set, uset, 8);
        if (r)
            return r;
        if (how == AURORA_SIG_BLOCK)
            t->sigmask |= set;
        else if (how == AURORA_SIG_UNBLOCK)
            t->sigmask &= ~set;
        else if (how == AURORA_SIG_SETMASK)
            t->sigmask = set;
        else
            return AE_INVAL;
        t->sigmask &= ~(BIT(AURORA_SIGKILL) | BIT(AURORA_SIGSTOP));
    }
    if (uold)
        return copy_to_user(p, uold, &old, 8);
    return 0;
}

static long sys_sigsuspend(struct process *p, uint64_t umask)
{
    uint64_t mask;
    int r = copy_from_user(p, &mask, umask, 8);
    if (r)
        return r;
    struct task *t = sched_current();
    t->saved_mask = t->sigmask;
    t->sigmask = mask & ~(BIT(AURORA_SIGKILL) | BIT(AURORA_SIGSTOP));
    t->in_sigsuspend = true;
    while (!task_interrupted(t)) {
        uint64_t f = irq_save();
        sched_wait_on(t, 0);
        irq_restore(f);
    }
    return AE_INTR; /* the mask is restored after the handler (signal.c) */
}

static bool may_signal(const struct process *p, const struct process *target)
{
    /* 1.3: a sandboxed process reaches only its own sandbox and the ones inside it. */
    return (p->uid == 0 || p->uid == target->uid) && users_may_signal(p, target);
}

static long sys_kill(struct process *p, int pid, int sig)
{
    if (sig < 0 || sig >= AURORA_NSIG)
        return AE_INVAL;
    if (pid > 0) {
        struct process *t = process_get(pid);
        if (!t || t->state != PROC_RUNNING)
            return AE_SRCH;
        if (!may_signal(p, t))
            return AE_PERM;
        return signal_send(t, sig);
    }
    int group = pid == 0 ? p->pgid : -pid;
    int n = 0;
    for (int i = 0; i < MAX_PROCS; i++) {
        struct process *t = process_at(i);
        if (!t || t->state != PROC_RUNNING)
            continue;
        if (pid == -1 ? (t->pid == 1 || t == p) : t->pgid != group)
            continue;
        if (!may_signal(p, t))
            continue;
        signal_send(t, sig);
        n++;
    }
    return n ? 0 : AE_SRCH;
}

static long sys_setpgid(struct process *p, int pid, int pgid)
{
    struct process *t = pid ? process_get(pid) : p;
    if (!t || (t != p && t->parent != p->pid))
        return AE_SRCH;
    if (pgid < 0)
        return AE_INVAL;
    if (t->sid != p->sid || t->pid == t->sid)
        return AE_PERM;
    t->pgid = pgid ? pgid : t->pid;
    return 0;
}

static long sys_setsid(struct process *p)
{
    if (p->pgid == p->pid)
        return AE_PERM;
    p->sid = p->pgid = p->pid;
    if (p->tty) {
        pty_put(p->tty);
        p->tty = NULL;
    }
    return p->sid;
}

static long sys_clock_gettime(struct process *p, int clock, uint64_t uts)
{
    struct aurora_timespec ts;
    uint64_t ms;
    switch (clock) {
    case AURORA_CLOCK_REALTIME: {
        int64_t w = clock_wall_ms(); /* 0.9f: separate from the monotonic clock */
        ts.sec = w / 1000;
        ts.nsec = (w % 1000) * 1000000;
        return copy_to_user(p, uts, &ts, sizeof ts);
    }
    case AURORA_CLOCK_MONOTONIC: ms = time_ms(); break;
    case AURORA_CLOCK_MONOTONIC_RAW: { /* 2.2: the hardware counter (D-2.2-11) */
        uint64_t ns = time_ns_fine();
        ts.sec = (int64_t)(ns / 1000000000ull);
        ts.nsec = (int64_t)(ns % 1000000000ull);
        return copy_to_user(p, uts, &ts, sizeof ts);
    }
    case AURORA_CLOCK_PROCESS_CPUTIME: ms = process_cpu_ticks(p) * 1000 / PIT_TARGET_HZ; break;
    case AURORA_CLOCK_THREAD_CPUTIME: ms = sched_current()->cpu_ticks * 1000 / PIT_TARGET_HZ; break;
    default: return AE_INVAL;
    }
    ts.sec = (int64_t)(ms / 1000);
    ts.nsec = (int64_t)(ms % 1000) * 1000000;
    return copy_to_user(p, uts, &ts, sizeof ts);
}

/* ---- network (descriptor based) ------------------------------------------- */

static int sock_of(struct process *p, uint64_t fd)
{
    struct file *f = proc_fd_get(p, (int)fd);
    if (!f)
        return AE_BADF;
    return f->kind == FK_SOCKET ? f->handle : AE_NOTSOCK;
}

static long sys_socket(struct process *p, uint64_t type)
{
    int s = users_check_flag(p, "socket", AURORA_SB_NET);
    if (s)
        return s;
    s = sock_open((uint32_t)type);
    if (s < 0)
        return s;
    struct file *f = file_new(FK_SOCKET, AURORA_O_RDWR);
    if (!f) {
        sock_close(s);
        return AE_NOMEM;
    }
    f->handle = s;
    int fd = proc_fd_install(p, f, 0, false);
    if (fd < 0)
        file_put(f);
    return fd;
}

static long sys_resolve(struct process *p, uint64_t uname, uint64_t uip, uint64_t timeout, uint64_t server, uint64_t port)
{
    char name[128];
    int r = users_check_flag(p, "resolve", AURORA_SB_NET);
    if (r)
        return r;
    r = copy_string_from_user(p, uname, name, sizeof name);
    if (r < 0)
        return r;
    uint32_t ip = 0;
    if (server)
        r = net_resolve_via(name, (uint32_t)server, port ? (uint16_t)port : 53, &ip, timeout ? timeout : 3000);
    else
        r = net_resolve(name, &ip, timeout ? timeout : 3000);
    if (r)
        return r;
    return copy_to_user(p, uip, &ip, 4);
}

static long net_buffer_call(struct process *p, int s, uint64_t ubuf, uint64_t len, bool in,
                            long (*fn)(int s, void *buf, uint64_t len, void *ctx), void *ctx)
{
    uint64_t n = MIN(len, 65536ull);
    char *tmp = kmalloc(n ? n : 1);
    if (!tmp)
        return AE_NOMEM;
    long r = 0;
    if (!in && n)
        r = copy_from_user(p, tmp, ubuf, n);
    if (r == 0)
        r = fn(s, tmp, n, ctx);
    if (in && r > 0 && copy_to_user(p, ubuf, tmp, (uint64_t)r))
        r = AE_FAULT;
    kfree(tmp);
    return r;
}

struct netargs { uint64_t a, b, c; };
static long do_send(int s, void *buf, uint64_t len, void *ctx) { UNUSED(ctx); return sock_send(s, buf, len); }
static long do_recv(int s, void *buf, uint64_t len, void *ctx) { return sock_recv(s, buf, len, ((struct netargs *)ctx)->a); }
static long do_sendto(int s, void *buf, uint64_t len, void *ctx)
{
    struct netargs *n = ctx;
    return sock_sendto(s, buf, len, (uint32_t)n->a, (uint16_t)n->b);
}
static long do_recvfrom(int s, void *buf, uint64_t len, void *ctx)
{
    struct netargs *n = ctx;
    uint32_t ip = 0;
    uint16_t port = 0;
    long r = sock_recvfrom(s, buf, len, &ip, &port, n->c);
    n->a = ip;
    n->b = port;
    return r;
}

/* ---- 0.7: shared memory and local sockets ------------------------------------ */

static long install_new(struct process *p, struct file *f, uint64_t flags)
{
    if (flags & AURORA_O_NONBLOCK)
        f->flags |= AURORA_O_NONBLOCK;
    int fd = proc_fd_install(p, f, 0, (flags & AURORA_O_CLOEXEC) != 0);
    if (fd < 0)
        file_put(f);
    return fd;
}

/* ---- 1.5: dual-stack sockets, listen/accept, the packet filter ------------------ */

static int sa_in(struct process *p, uint64_t u, struct netaddr *a, uint16_t *port)
{
    struct aurora_sockaddr6 sa;
    if (copy_from_user(p, &sa, u, sizeof sa))
        return AE_FAULT;
    memcpy(a->b, sa.addr, 16);
    if (sa.family == AURORA_AF_INET) {
        if (!netaddr_is_v4(a))
            return AE_INVAL;
    } else if (sa.family != AURORA_AF_INET6) {
        return AE_AFNOSUPPORT;
    }
    *port = sa.port;
    return 0;
}

static int sa_out(struct process *p, uint64_t u, const struct netaddr *a, uint16_t port)
{
    if (!u)
        return 0;
    struct aurora_sockaddr6 sa;
    memset(&sa, 0, sizeof sa);
    sa.family = netaddr_is_v4(a) ? AURORA_AF_INET : AURORA_AF_INET6;
    sa.port = port;
    sa.scope_id = ip6_is_linklocal(a) ? 1 : 0;
    memcpy(sa.addr, a->b, 16);
    return copy_to_user(p, u, &sa, sizeof sa) ? AE_FAULT : 0;
}

static int sock_flags_of(struct process *p, uint64_t fd, uint64_t msgflags)
{
    struct file *f = proc_fd_get(p, (int)fd);
    int fl = 0;
    if ((f && (f->flags & AURORA_O_NONBLOCK)) || (msgflags & AURORA_SOCK_MSG_DONTWAIT))
        fl |= SOCKF_NONBLOCK;
    if (msgflags & AURORA_SOCK_MSG_PEEK)
        fl |= SOCKF_PEEK;
    return fl;
}

static long sys_socket2(struct process *p, uint64_t family, uint64_t type, uint64_t flags)
{
    if (flags & ~(uint64_t)(AURORA_O_NONBLOCK | AURORA_O_CLOEXEC))
        return AE_INVAL;
    int s = sock_open2((int)family, (uint32_t)type);
    if (s < 0)
        return s;
    struct file *f = file_new(FK_SOCKET, AURORA_O_RDWR);
    if (!f) {
        sock_close(s);
        return AE_NOMEM;
    }
    f->handle = s;
    return install_new(p, f, flags);
}

static long sys_bind2(struct process *p, uint64_t fd, uint64_t usa)
{
    int s = sock_of(p, fd);
    if (s < 0)
        return s;
    struct netaddr a;
    uint16_t port;
    int r = sa_in(p, usa, &a, &port);
    if (r)
        return r;
    if (port && port < 1024 && p->uid != 0)
        return AE_ACCES; /* privileged ports */
    return sock_bind2(s, &a, port);
}

long sysio_accept_peer(struct process *p, struct file *lf, uint64_t flags, struct netaddr *a, uint16_t *port);
static struct file *fd_hold(struct process *p, uint64_t fd);

static long sys_accept2(struct process *p, uint64_t fd, uint64_t upeer, uint64_t flags)
{
    if (flags & ~(uint64_t)(AURORA_O_NONBLOCK | AURORA_O_CLOEXEC))
        return AE_INVAL;
    struct file *lf = fd_hold(p, fd);
    if (!lf)
        return AE_BADF;
    struct netaddr a;
    uint16_t port = 0;
    long nfd = lf->kind == FK_SOCKET ? sysio_accept_peer(p, lf, flags, &a, &port) : AE_NOTSOCK;
    file_put(lf);
    if (nfd >= 0 && sa_out(p, upeer, &a, port)) {
        proc_fd_close(p, (int)nfd);
        return AE_FAULT;
    }
    return nfd;
}

static long sys_connect2(struct process *p, uint64_t fd, uint64_t usa, uint64_t timeout)
{
    int s = sock_of(p, fd);
    if (s < 0)
        return s;
    struct netaddr a;
    uint16_t port;
    int r = sa_in(p, usa, &a, &port);
    if (r)
        return r;
    return sock_connect2(s, &a, port, timeout ? timeout : 30000, sock_flags_of(p, fd, 0));
}

#define NET_IO_MAX 65536u

static long sys_sendto2(struct process *p, uint64_t fd, uint64_t ubuf, uint64_t len, uint64_t flags, uint64_t usa)
{
    int s = sock_of(p, fd);
    if (s < 0)
        return s;
    struct netaddr a;
    uint16_t port = 0;
    if (usa) {
        int r = sa_in(p, usa, &a, &port);
        if (r)
            return r;
    }
    uint64_t n = MIN(len, (uint64_t)NET_IO_MAX);
    char *tmp = kmalloc(n ? n : 1);
    if (!tmp)
        return AE_NOMEM;
    long r = n ? copy_from_user(p, tmp, ubuf, n) : 0;
    if (r == 0)
        r = sock_sendto2(s, tmp, n, usa ? &a : NULL, port, sock_flags_of(p, fd, flags));
    kfree(tmp);
    return r;
}

static long sys_recvfrom2(struct process *p, uint64_t fd, uint64_t ubuf, uint64_t len, uint64_t flags, uint64_t usa,
                          uint64_t timeout)
{
    int s = sock_of(p, fd);
    if (s < 0)
        return s;
    uint64_t n = MIN(len, (uint64_t)NET_IO_MAX);
    char *tmp = kmalloc(n ? n : 1);
    if (!tmp)
        return AE_NOMEM;
    struct netaddr a;
    memset(&a, 0, sizeof a);
    uint16_t port = 0;
    long r = sock_recvfrom2(s, tmp, n, &a, &port, timeout, sock_flags_of(p, fd, flags));
    if (r > 0 && copy_to_user(p, ubuf, tmp, (uint64_t)r))
        r = AE_FAULT;
    kfree(tmp);
    if (r >= 0 && usa && sa_out(p, usa, &a, port))
        r = AE_FAULT;
    return r;
}

static long sys_sockname(struct process *p, uint64_t fd, uint64_t which, uint64_t usa)
{
    int s = sock_of(p, fd);
    if (s < 0)
        return s;
    struct netaddr a;
    uint16_t port = 0;
    int r = sock_name(s, which != 0, &a, &port);
    if (r)
        return r;
    if (sock_family(s) == AURORA_AF_INET6 && netaddr_is_v4(&a) && netaddr_v4(&a) == 0 && which == 0)
        a = ip6_unspecified;
    struct aurora_sockaddr6 sa;
    memset(&sa, 0, sizeof sa);
    /* A v6 socket reports v4 peers as AF_INET6 v4-mapped addresses. */
    sa.family = (sock_family(s) == AURORA_AF_INET6) ? AURORA_AF_INET6 : AURORA_AF_INET;
    sa.port = port;
    memcpy(sa.addr, a.b, 16);
    return copy_to_user(p, usa, &sa, sizeof sa) ? AE_FAULT : 0;
}

static long sys_sockopt(struct process *p, uint64_t fd, uint64_t op, uint64_t value)
{
    int s = sock_of(p, fd);
    if (s < 0)
        return s;
    if ((op & 0xFF) == AURORA_SO_TCPINFO) {
        struct aurora_tcpinfo ti;
        long r = sock_option(s, (int)op, 0, &ti);
        if (r)
            return r;
        return copy_to_user(p, value, &ti, sizeof ti) ? AE_FAULT : 0;
    }
    long r = sock_option(s, (int)op, (int64_t)value, NULL);
    if ((op & 0xFF) == AURORA_SO_ERROR && !(op & 0x100) && r < 0)
        return -errno_from(r); /* the pending error as a positive errno value */
    return r;
}

static long sys_resolve2(struct process *p, uint64_t uname, uint64_t qtype, uint64_t uout, uint64_t max, uint64_t uopt)
{
    char name[256];
    int r = copy_string_from_user(p, uname, name, sizeof name);
    if (r < 0)
        return r;
    struct aurora_resolve opt;
    memset(&opt, 0, sizeof opt);
    if (uopt && copy_from_user(p, &opt, uopt, sizeof opt))
        return AE_FAULT;
    if (!abi_spare_zero(opt.spare, sizeof opt.spare))
        return AE_INVAL; /* 1.0b */
    struct netaddr srv;
    uint16_t sport = 0;
    bool have_srv = false;
    if (opt.server.family) {
        memcpy(srv.b, opt.server.addr, 16);
        sport = opt.server.port;
        have_srv = true;
    }
    struct netaddr out[8];
    int n = net_resolve2(name, (uint16_t)qtype, have_srv ? &srv : NULL, sport, out, (int)MIN(max, 8ull),
                         opt.timeout_ms ? MIN(opt.timeout_ms, 60000ull) : 3000);
    if (n <= 0)
        return n;
    for (int i = 0; i < n; i++)
        if (sa_out(p, uout + (uint64_t)i * sizeof(struct aurora_sockaddr6), &out[i], 0))
            return AE_FAULT;
    return n;
}

static long sys_netinfo6(struct process *p, uint64_t u)
{
    struct aurora_netinfo6 ni;
    net_info6(&ni);
    const struct reasm_stats *st = &g_reasm.stats;
    ni.frags = st->fragments;
    ni.reassembled = st->reassembled;
    ni.frag_overlaps = st->overlaps;
    ni.frag_duplicates = st->duplicates;
    ni.frag_poisoned = st->poisoned_drops;
    ni.frag_too_big = st->too_big;
    ni.frag_bad = st->bad_align + st->inconsistent;
    ni.frag_timeouts = st->timeouts;
    ni.frag_evicted = st->evicted;
    ni.tcp_listen_drops = tcp_listen_drops();
    ni.tcp_syn_received = tcp_syns_received();
    return copy_to_user(p, u, &ni, sizeof ni) ? AE_FAULT : 0;
}

static long sys_ping6(struct process *p, uint64_t usa, uint64_t seq, uint64_t timeout)
{
    struct netaddr a;
    uint16_t port;
    int r = sa_in(p, usa, &a, &port);
    if (r)
        return r;
    uint64_t rtt = 0;
    r = netaddr_is_v4(&a) ? net_ping(netaddr_v4(&a), (uint16_t)seq, timeout ? MIN(timeout, 30000ull) : 2000, &rtt)
                          : net_ping6(&a, (uint16_t)seq, timeout ? MIN(timeout, 30000ull) : 2000, &rtt);
    return r ? r : (long)rtt;
}

static long sys_pf(struct process *p, uint64_t op, uint64_t arg, uint64_t n)
{
    switch (op) {
    case AURORA_PF_LOAD: {
        if (p->uid != 0)
            return AE_PERM;
        uint64_t count = n & 0xFFFFFFFFull;
        if (count > PF_MAX_RULES)
            return AE_INVAL;
        static struct aurora_pf_rule rules[PF_MAX_RULES];
        if (count && copy_from_user(p, rules, arg, count * sizeof rules[0]))
            return AE_FAULT;
        return net_pf_load(rules, (int)count, (n & AURORA_PF_DEFAULT_BLOCK) != 0);
    }
    case AURORA_PF_ENABLE:
        if (p->uid != 0)
            return AE_PERM;
        net_pf_enable(n != 0);
        return 0;
    case AURORA_PF_FLUSH:
        if (p->uid != 0)
            return AE_PERM;
        net_pf_flush();
        return 0;
    case AURORA_PF_STATUS: {
        struct aurora_pf_status st;
        net_pf_status(&st);
        return copy_to_user(p, arg, &st, sizeof st) ? AE_FAULT : 0;
    }
    case AURORA_PF_GET_RULES: {
        static struct aurora_pf_rule rules[PF_MAX_RULES];
        int c = net_pf_rules(rules, (int)MIN(n, (uint64_t)PF_MAX_RULES));
        if (c && copy_to_user(p, arg, rules, (uint64_t)c * sizeof rules[0]))
            return AE_FAULT;
        return c;
    }
    case AURORA_PF_GET_STATES: {
        static struct aurora_pf_stateinfo st[PF_MAX_STATES];
        int c = net_pf_states(st, (int)MIN(n, (uint64_t)PF_MAX_STATES));
        if (c && copy_to_user(p, arg, st, (uint64_t)c * sizeof st[0]))
            return AE_FAULT;
        return c;
    }
    default:
        return AE_INVAL;
    }
}

static long sys_shutdown(struct process *p, uint64_t fd, uint64_t how)
{
    int s = sock_of(p, fd);
    return s < 0 ? s : sock_shutdown(s, (int)how);
}

/* ---- 2.0d: descriptor operations shared by the system calls and the ring --
 * Each of these is the one implementation of an operation on an open
 * descriptor: SYS_READ/WRITE/FSYNC/SEND/RECV/ACCEPT/CONNECT/POLL call them,
 * and so do the ring's READ/WRITE/FSYNC/SEND/RECV/ACCEPT/CONNECT/POLL
 * operations (core/aio.c). A permission or sandbox check added for one of
 * these operations belongs here, so that both paths get it. The caller
 * holds a reference on `f`. In a ring operation, task->aio_nowait is set
 * and every blocking point returns AE_AGAIN instead of sleeping. */

long sysio_read(struct process *p, struct file *f, uint64_t ubuf, uint64_t len)
{
    return file_read(p, f, ubuf, len);
}

long sysio_write(struct process *p, struct file *f, uint64_t ubuf, uint64_t len)
{
    return file_write(p, f, ubuf, len);
}

long sysio_pread(struct process *p, struct file *f, uint64_t ubuf, uint64_t len, uint64_t off)
{
    return file_pread(p, f, ubuf, len, off);
}

long sysio_pwrite(struct process *p, struct file *f, uint64_t ubuf, uint64_t len, uint64_t off)
{
    return file_pwrite(p, f, ubuf, len, off);
}

/* 1.7: a file on a /media mount is written back through its backend
 * (and the medium flushed); anything else commits /home. */
long sysio_fsync(struct process *p, struct file *f)
{
    UNUSED(p);
    if (f->kind == FK_VFS)
        return vfs_fsync(f->handle);
    return vfs_sync();
}

int sysio_poll(struct file *f, int events) { return file_poll(f, events); }

long sysio_send(struct process *p, struct file *f, uint64_t ubuf, uint64_t len)
{
    if (f->kind == FK_LOCAL)
        return local_send(p, f, ubuf, len, NULL, NULL, 0, false); /* file_nonblock() covers the ring */
    if (f->kind != FK_SOCKET)
        return AE_NOTSOCK;
    if (sched_current()->aio_nowait && !(sock_poll(f->handle) & 6))
        return AE_AGAIN;
    return net_buffer_call(p, f->handle, ubuf, len, false, do_send, NULL);
}

long sysio_recv(struct process *p, struct file *f, uint64_t ubuf, uint64_t len, uint64_t timeout_ms)
{
    if (f->kind == FK_LOCAL)
        return local_recv(p, f, ubuf, len, 0, 0, false, NULL, NULL, false); /* no timeout on local sockets */
    if (f->kind != FK_SOCKET)
        return AE_NOTSOCK;
    if (sched_current()->aio_nowait && !(sock_poll(f->handle) & 5))
        return AE_AGAIN;
    struct netargs na = { timeout_ms, 0, 0 };
    return net_buffer_call(p, f->handle, ubuf, len, true, do_recv, &na);
}

/* 1.5: a listening TCP socket (SYS_LISTEN) accepts here too, for
 * SYS_ACCEPT2 and the ring's ACCEPT; it does not wait when the descriptor
 * is non-blocking or in a ring operation. */
long sysio_accept_peer(struct process *p, struct file *lf, uint64_t flags, struct netaddr *a, uint16_t *port)
{
    if (lf->kind == FK_SOCKET) {
        bool nowait = (lf->flags & AURORA_O_NONBLOCK) || sched_current()->aio_nowait;
        int ns = sock_accept(lf->handle, a, port, nowait ? SOCKF_NONBLOCK : 0);
        if (ns < 0)
            return ns;
        struct file *f = file_new(FK_SOCKET, AURORA_O_RDWR);
        if (!f) {
            sock_close(ns);
            return AE_NOMEM;
        }
        f->handle = ns;
        return install_new(p, f, flags);
    }
    struct file *f;
    int r = local_accept(lf, false, &f); /* blocks unless O_NONBLOCK (or a ring operation) */
    return r ? r : install_new(p, f, flags);
}

long sysio_accept(struct process *p, struct file *lf, uint64_t flags)
{
    struct netaddr a;
    uint16_t port = 0;
    return sysio_accept_peer(p, lf, flags, &a, &port);
}

long sysio_connect(struct process *p, struct file *f, uint32_t ip_be, uint16_t port, uint64_t timeout_ms)
{
    UNUSED(p);
    if (f->kind != FK_SOCKET)
        return AE_NOTSOCK;
    return sock_connect(f->handle, ip_be, port, timeout_ms ? timeout_ms : 5000);
}

static long sys_shm_create(struct process *p, uint64_t size, uint64_t flags)
{
    if (!FD_FLAGS_OK(flags))
        return AE_INVAL;
    int err = 0;
    struct file *f = file_shm_create(size, &err);
    return f ? install_new(p, f, flags) : err;
}

static long sys_socketpair(struct process *p, uint64_t ufds, uint64_t flags)
{
    if (!FD_FLAGS_OK(flags))
        return AE_INVAL;
    if (!user_range_ok(p, ufds, 8, true))
        return AE_FAULT;
    struct file *a, *b;
    int e = local_pair(&a, &b);
    if (e)
        return e;
    long fa = install_new(p, a, flags);
    if (fa < 0) {
        file_put(b);
        return fa;
    }
    long fb = install_new(p, b, flags);
    if (fb < 0) {
        proc_fd_close(p, (int)fa);
        return fb;
    }
    int32_t fds[2] = { (int32_t)fa, (int32_t)fb };
    return copy_to_user(p, ufds, fds, sizeof fds);
}

static long sys_local(struct process *p, uint64_t nr, uint64_t uname, uint64_t arg, uint64_t flags)
{
    char name[AURORA_LOCAL_NAME_MAX + 2];
    int r = copy_string_from_user(p, uname, name, sizeof name);
    if (r < 0)
        return r;
    if (!FD_FLAGS_OK(nr == SYS_LOCAL_LISTEN ? flags : arg))
        return AE_INVAL;
    struct file *f;
    r = users_check_flag(p, nr == SYS_LOCAL_LISTEN ? "listen" : "connect",
                         nr == SYS_LOCAL_CONNECT && !strcmp(name, "system.display") ? AURORA_SB_DISPLAY : AURORA_SB_IPC);
    if (r)
        return r;
    if (nr == SYS_LOCAL_LISTEN) {
        if (p->uid != 0 && !strncmp(name, "system.", 7))
            return AE_ACCES; /* names under "system." are for root services */
        r = local_listen(name, (int)arg, &f);
    } else {
        r = local_connect(name, &f);
        flags = arg;
    }
    return r ? r : install_new(p, f, flags);
}

static long sys_accept(struct process *p, int fd, uint64_t flags)
{
    struct file *lf = proc_fd_get(p, fd);
    if (!lf)
        return AE_BADF;
    if (!FD_FLAGS_OK(flags))
        return AE_INVAL;
    file_ref(lf); /* 0.9: survive a concurrent close during the block (see SYS_READ) */
    long r = sysio_accept(p, lf, flags);
    file_put(lf);
    return r;
}

/* 2.0d: the common shape of a descriptor system call: look the descriptor
 * up and hold a reference across the (possibly blocking) operation. */
static struct file *fd_hold(struct process *p, uint64_t fd)
{
    struct file *f = proc_fd_get(p, (int)fd);
    if (f)
        file_ref(f);
    return f;
}

static long sys_sendmsg(struct process *p, int fd, uint64_t umsg)
{
    struct file *f = proc_fd_get(p, fd);
    if (!f)
        return AE_BADF;
    struct aurora_msg m;
    if (copy_from_user(p, &m, umsg, sizeof m))
        return AE_FAULT;
    if (!abi_spare_zero(m.spare, sizeof m.spare))
        return AE_INVAL; /* 1.0b */
    int32_t fds[AURORA_MSG_FDS];
    if (m.nfds > AURORA_MSG_FDS)
        return AE_INVAL;
    if (m.nfds && copy_from_user(p, fds, m.fds, m.nfds * sizeof fds[0]))
        return AE_FAULT;
    file_ref(f); /* 0.9: survive a concurrent close during a block (see SYS_READ) */
    long r = local_send(p, f, m.buf, m.len, fds, NULL, m.nfds, (m.flags & AURORA_MSG_DONTWAIT) != 0);
    file_put(f);
    return r;
}

static long sys_recvmsg(struct process *p, int fd, uint64_t umsg)
{
    struct file *f = proc_fd_get(p, fd);
    if (!f)
        return AE_BADF;
    struct aurora_msg m;
    if (copy_from_user(p, &m, umsg, sizeof m))
        return AE_FAULT;
    if (!abi_spare_zero(m.spare, sizeof m.spare))
        return AE_INVAL; /* 1.0b */
    uint32_t nfds = MIN(m.nfds, AURORA_MSG_FDS), flags = 0;
    file_ref(f); /* 0.9: survive a concurrent close during a block (see SYS_READ) */
    long r = local_recv(p, f, m.buf, m.len, m.fds, 0, false, &nfds, &flags, (m.flags & AURORA_MSG_DONTWAIT) != 0);
    file_put(f);
    if (r < 0)
        return r;
    m.nfds = nfds;
    m.flags = flags;
    if (copy_to_user(p, umsg, &m, sizeof m))
        return AE_FAULT;
    return r;
}

static long sys_test_event(struct process *p, uint64_t utext, uint64_t len)
{
#ifdef AURORA_TEST
    char buf[300];
    if (len > sizeof buf - 1)
        len = sizeof buf - 1;
    if (copy_from_user(p, buf, utext, len))
        return AE_FAULT;
    buf[len] = 0;
    for (uint64_t i = 0; i < len; i++)
        if (buf[i] == '\n' || buf[i] == '\r')
            buf[i] = ' ';
    test_event("%s", buf);
    return 0;
#else
    (void)p;
    (void)utext;
    (void)len;
    return AE_NOSYS;
#endif
}

static long sys_cpuinfo(struct process *p, uint64_t u)
{
    static struct aurora_cpus c; /* BKL held */
    memset(&c, 0, sizeof c);
    c.n = MIN(g_ncpus, (uint32_t)AURORA_MAX_CPUS);
    c.online = g_ncpus_online;
    c.bkl_contended = bkl_contended();
    c.lockdep_classes = lockdep_classes();
    c.lockdep_violations = lockdep_violations();
    c.lockdep_long_holds = lockdep_long_holds();
    for (uint32_t i = 0; i < c.n; i++) {
        const struct cpu *k = &g_cpus[i];
        c.cpu[i].index = k->index;
        c.cpu[i].apic_id = k->apic_id;
        c.cpu[i].online = k->online;
        c.cpu[i].ticks = k->ticks;
        c.cpu[i].user_ticks = k->user_ticks;
        c.cpu[i].idle_ticks = k->idle_ticks;
        c.cpu[i].kernel_ticks = k->kernel_ticks;
        c.cpu[i].switches = k->switches;
        c.cpu[i].ipis = k->ipis;
        c.cpu[i].tlb_shootdowns = k->tlb_shootdowns;
    }
    return copy_to_user(p, u, &c, sizeof c);
}

static long sys_proclist(struct process *p, uint64_t u)
{
    static struct aurora_procs l; /* BKL held */
    memset(&l, 0, sizeof l);
    for (int i = 0; i < MAX_PROCS && l.n < AURORA_MAX_PROCS; i++) {
        struct process *q = process_at(i);
        if (!q)
            continue;
        __typeof__(&l.p[0]) e = &l.p[l.n++];
        e->pid = q->pid;
        e->ppid = q->parent;
        e->uid = q->uid;
        e->nthreads = (uint32_t)q->nthreads;
        e->state = q->state == PROC_ZOMBIE ? 2 : 1;
        e->cpu_ms = process_cpu_ticks(q) * 1000 / PIT_TARGET_HZ;
        e->mem_kib = q->state == PROC_RUNNING ? mm_resident_pages(&q->mm) * 4 : 0;
        e->syscalls = q->syscalls;
        str_copy(e->name, q->name, sizeof e->name);
        str_copy(e->args, q->args, sizeof e->args);
    }
    l.context_switches = sched_context_switches();
    str_copy(l.kernel_tasks, "kernel tasks:", sizeof l.kernel_tasks);
    for (int i = 0; i < sched_task_count(); i++) {
        struct task *t = sched_task_at(i);
        if (t && !t->proc) {
            str_append(l.kernel_tasks, " ", sizeof l.kernel_tasks);
            str_append(l.kernel_tasks, t->name, sizeof l.kernel_tasks);
        }
    }
    return copy_to_user(p, u, &l, sizeof l);
}

static long sys_testop(struct process *p, uint64_t op, uint64_t arg, uint64_t out)
{
#ifdef AURORA_TEST
    if (op == AURORA_TESTOP_TLB) {
        struct tlb_test_result tr;
        memset(&tr, 0, sizeof tr);
        int r = smp_tlb_test(arg != 0, &tr);
        int32_t v[6] = { r, tr.unmap_cpu, tr.reader_cpu, tr.first_read_ok, tr.second_read_faulted,
                         tr.second_value_stale };
        long c = copy_to_user(p, out, v, sizeof v);
        return c ? c : 0;
    }
    return AE_INVAL;
#else
    (void)p;
    (void)op;
    (void)arg;
    (void)out;
    return AE_NOSYS;
#endif
}

static long sys_uname(struct process *p, uint64_t u)
{
    struct aurora_utsname n;
    memset(&n, 0, sizeof n);
    str_copy(n.sysname, "Aurora", sizeof n.sysname);
    str_copy(n.nodename, "aurora", sizeof n.nodename);
    str_copy(n.release, AURORA_VERSION, sizeof n.release);
    str_copy(n.version, "Aurora OS " AURORA_VERSION " (SMP, POSIX-ish userland)", sizeof n.version);
    str_copy(n.machine, "x86_64", sizeof n.machine);
    return copy_to_user(p, u, &n, sizeof n);
}

static long sys_sysinfo(struct process *p, uint64_t u)
{
    struct aurora_sysinfo si;
    memset(&si, 0, sizeof si);
    si.uptime_ms = time_ms();
    si.total_pages = pmm_state()->usable_pages;
    si.free_pages = pmm_free_count();
    si.procs = (uint32_t)process_count();
    si.threads = (uint32_t)process_thread_count();
    si.cpus = g_ncpus_online;
    si.abi_version = AURORA_ABI_VERSION; /* 1.0b */
    return copy_to_user(p, u, &si, sizeof si);
}

/* ---- 0.9 system calls ------------------------------------------------------- */

static long sys_getrandom(struct process *p, uint64_t ubuf, uint64_t len, uint64_t flags)
{
    if (flags & ~(uint64_t)(AURORA_GRND_NONBLOCK | AURORA_GRND_RANDOM))
        return AE_INVAL;
    int w = random_wait_seeded((flags & AURORA_GRND_NONBLOCK) != 0);
    if (w)
        return w;
    len = MIN(len, 65536ull);
    uint8_t buf[256];
    uint64_t done = 0;
    while (done < len) {
        uint64_t n = MIN(len - done, (uint64_t)sizeof buf);
        random_bytes(buf, n);
        int r = copy_to_user(p, ubuf + done, buf, n);
        if (r) {
            memset(buf, 0, sizeof buf);
            return done ? (long)done : r;
        }
        done += n;
    }
    memset(buf, 0, sizeof buf);
    return (long)done;
}

static long sys_clock_settime(struct process *p, int clock, uint64_t uts)
{
    if (clock != AURORA_CLOCK_REALTIME)
        return AE_INVAL; /* the monotonic clock cannot be set */
    if (p->uid != 0)
        return AE_PERM;
    struct aurora_timespec ts;
    int r = copy_from_user(p, &ts, uts, sizeof ts);
    if (r)
        return r;
    if (ts.sec < 0 || ts.nsec < 0 || ts.nsec >= 1000000000 || ts.sec > (1ll << 40))
        return AE_INVAL;
    clock_set_wall_ms(ts.sec * 1000 + ts.nsec / 1000000);
    return 0;
}

/* 1.4: battery, AC, lid, backlight and sleep state for the menu bar. */
static long sys_power_status(struct process *p, uint64_t uptr)
{
    struct acpi_power_snapshot *sn = kmalloc(sizeof *sn);
    if (!sn)
        return AE_NOMEM;
    acpi_power_snapshot(sn);
    struct aurora_power_status st;
    memset(&st, 0, sizeof st);
    st.version = 1;
    st.have_battery = (uint32_t)sn->nbatteries;
    st.battery_percent = -1;
    for (int i = 0; i < sn->nbatteries; i++)
        if (sn->bat[i].present) {
            st.battery_present = 1;
            st.battery_percent = sn->bat[i].percent;
            st.battery_state = sn->bat[i].st.state;
            st.battery_rate = sn->bat[i].st.rate;
            st.battery_remaining = sn->bat[i].st.remaining;
            st.battery_voltage = sn->bat[i].st.voltage;
            st.battery_full = sn->bat[i].info.last_full_capacity;
            st.battery_design = sn->bat[i].info.design_capacity;
            st.battery_unit = sn->bat[i].info.power_unit;
            str_copy(st.battery_model, sn->bat[i].info.model, sizeof st.battery_model);
            break;
        }
    st.have_ac = sn->have_ac;
    st.ac_online = sn->ac_online;
    st.have_lid = sn->have_lid;
    st.lid_open = sn->lid_open;
    st.have_backlight = sn->have_backlight;
    st.brightness = sn->brightness;
    kfree(sn);
    st.s3_supported = suspend_supported();
    st.suspend_count = suspend_stats()->cycles;
    st.suspend_failures = suspend_stats()->failures;
    st.idle_method = (uint32_t)cpuidle_method();
    st.pstates = (uint32_t)cpufreq_pstate_count();
    st.event_seq = power_event_seq();
    return copy_to_user(p, uptr, &st, sizeof st);
}

void syscall_dispatch(struct interrupt_frame *f)
{
    struct process *p = process_current();
    if (!p) {
        f->rax = (uint64_t)(int64_t)-AURORA_ENOSYS;
        return;
    }
    p->syscalls++;
    uint64_t nr = f->rax;
    if (nr == SYS_TRACE_MARK) {
        /* 1.8: user tracepoint, no BKL (the display server marks frames) */
        TRACE(AURORA_TRC_USER, AURORA_TR_USER_MARK, f->rdi, f->rsi);
        f->rax = 0;
        return;
    }
    TRACE(AURORA_TRC_SYSCALL, AURORA_TR_SYS_ENTER, nr, 0);
    cpu_sti(); /* kernel code is not preempted, but IRQs keep flowing */
    bkl_lock(); /* system calls run under the big kernel lock (0.5) */
    kcov_syscall_enter(); /* 0.9d: coverage is recorded only inside system calls */
    struct task *t = sched_current();
    uint64_t a = f->rdi, b = f->rsi, c = f->rdx, d = f->r10, e = f->r8, g = f->r9;
    long r;
    /* 2.0b: the rights the call needs on its handle argument, checked in one
     * place (core/handle.c has the table). A handle that is not live is left
     * to the call itself (its usual EBADF/ENOTSOCK...). */
    const uint64_t args[6] = { a, b, c, d, e, g };
    int hi;
    uint32_t need = handle_sys_rights(nr, args, &hi);
    int herr = 0;
    if (need && !proc_handle_get(p, (int)args[hi], need, &herr) && proc_fd_slot(p, (int)args[hi]) >= 0)
        r = herr;
    else
    switch (nr) {
    case SYS_EXIT: proc_exit((int)((a & 0xff) << 8), "");
    case SYS_THREAD_EXIT:
        if (p->nthreads == 1)
            proc_exit((int)((a & 0xff) << 8), "");
        proc_thread_exit();
    case SYS_FORK: r = proc_fork(p, f); break;
    case SYS_EXECVE: r = proc_execve(p, f, a, b, c); break;
    case SYS_SPAWN: r = proc_spawn(p, a, b, c, d); break;
    case SYS_WAITPID: r = proc_waitpid(p, (int)a, b, (int)c); break;
    case SYS_GETPID: r = p->pid; break;
    case SYS_GETPPID: r = p->parent; break;
    case SYS_GETTID: r = t->tid; break;
    case SYS_KILL: r = sys_kill(p, (int)a, (int)b); break;
    case SYS_SIGACTION: r = sys_sigaction(p, (int)a, b, c); break;
    case SYS_SIGPROCMASK: r = sys_sigprocmask(p, (int)a, b, c); break;
    case SYS_SIGRETURN:
        signal_sigreturn(f);
        bkl_unlock();
        return; /* every register comes from the frame */
    case SYS_SIGPENDING: {
        uint64_t s = (t->sigpending | p->sigpending) & t->sigmask;
        r = copy_to_user(p, a, &s, 8);
        break;
    }
    case SYS_SIGSUSPEND: r = sys_sigsuspend(p, a); break;
    case SYS_THREAD_CREATE: r = proc_thread_create(p, a); break;
    case SYS_FUTEX: r = proc_futex(p, a, (int)b, (uint32_t)c, (int64_t)d); break;
    case SYS_SET_FSBASE:
        if (a >= 0x0000800000000000ull) {
            r = AE_INVAL;
        } else {
            t->fs_base = a;
            wrmsr(MSR_FS_BASE, a);
            r = 0;
        }
        break;
    case SYS_SETPGID: r = sys_setpgid(p, (int)a, (int)b); break;
    case SYS_GETPGID: {
        struct process *q = a ? process_get((int)a) : p;
        r = q ? q->pgid : AE_SRCH;
        break;
    }
    case SYS_SETSID: r = sys_setsid(p); break;
    case SYS_GETUID: r = p->uid; break;
    case SYS_GETGID: r = p->gid; break;
    case SYS_SETUID:
        if (p->uid == 0 || a == p->uid) {
            p->uid = (uint32_t)a;
            r = 0;
        } else {
            r = AE_PERM;
        }
        break;
    case SYS_SETGID:
        if (p->uid == 0 || a == p->gid) {
            p->gid = (uint32_t)a;
            r = 0;
        } else {
            r = AE_PERM;
        }
        break;
    case SYS_YIELD: sched_yield(); r = 0; break;
    case SYS_NANOSLEEP: {
        uint64_t ms = (a + 999999) / 1000000;
        sched_sleep_ms(MIN(ms, 3600000ull * 24));
        r = task_interrupted(t) ? AE_INTR : 0;
        break;
    }
    case SYS_CLOCK_GETTIME: r = sys_clock_gettime(p, (int)a, b); break;
    case SYS_UMASK: r = p->umask; p->umask = (uint32_t)a & 0777; break;
    case SYS_GETRANDOM: r = sys_getrandom(p, a, b, 0); break; /* 0.9f: blocks until seeded */
    case SYS_ALARM: {
        uint64_t now = time_ms();
        r = p->alarm_ms > now ? (long)((p->alarm_ms - now + 999) / 1000) : 0;
        p->alarm_ms = a ? now + a * 1000 : 0;
        break;
    }
    case SYS_BRK: r = (long)mm_brk(&p->mm, a); break;
    case SYS_MMAP: r = sys_mmap(p, a, b, c, d, (int)e, (int64_t)g); break;
    case SYS_MUNMAP:
        r = ((a & (PAGE_SIZE - 1)) || !b) ? AE_INVAL : (mm_unmap(&p->mm, a, b) ? AE_INVAL : 0);
        break;
    case SYS_MPROTECT:
        if ((c & AURORA_PROT_WRITE) && (c & AURORA_PROT_EXEC))
            r = AE_ACCES;
        else
        {
            int pe = mm_protect(&p->mm, a, b, prot_of(c));
            r = pe == -3 ? AE_ACCES : pe ? AE_NOMEM : 0; /* -3: 2.0b, beyond the handle's rights */
        }
        break;
    case SYS_OPEN: r = sys_open(p, a, (uint32_t)b, (uint32_t)c); break;
    case SYS_CLOSE: r = proc_fd_close(p, (int)a); break;
    case SYS_READ: {
        /* 0.9: hold a reference across the (possibly blocking) call so that
         * another thread closing this fd while we sleep cannot free the file
         * or its socket/pipe/pty end under us (use-after-free found by the
         * syscall fuzzer at -smp 4; the freed object's 0xDD poison turned it
         * into a clean fault). */
        struct file *fl = fd_hold(p, a);
        r = fl ? sysio_read(p, fl, b, c) : AE_BADF;
        file_put(fl);
        break;
    }
    case SYS_WRITE: {
        struct file *fl = fd_hold(p, a);
        r = fl ? sysio_write(p, fl, b, c) : AE_BADF;
        file_put(fl);
        break;
    }
    case SYS_LSEEK: {
        struct file *fl = proc_fd_get(p, (int)a);
        r = fl ? file_lseek(fl, (int64_t)b, (int)c) : AE_BADF;
        break;
    }
    case SYS_FSTAT: {
        struct file *fl = proc_fd_get(p, (int)a);
        struct aurora_stat st;
        r = fl ? file_stat(fl, &st) : AE_BADF;
        if (!r)
            r = copy_to_user(p, b, &st, sizeof st);
        break;
    }
    case SYS_STAT: r = sys_stat(p, a, b); break;
    case SYS_GETDENTS: {
        struct file *fl = proc_fd_get(p, (int)a);
        r = fl ? file_getdents(p, fl, b, c) : AE_BADF;
        break;
    }
    case SYS_DUP: {
        int s = proc_fd_slot(p, (int)a);
        if (s < 0) {
            r = AE_BADF;
        } else {
            struct file *fl = p->fds[s].f;
            file_ref(fl);
            r = proc_fd_install_r(p, fl, 0, false, p->fds[s].rights); /* 2.0b: same rights */
            if (r < 0)
                file_put(fl);
        }
        break;
    }
    case SYS_DUP3: r = sys_dup3(p, (int)a, (int)b, (uint32_t)c); break;
    case SYS_FCNTL: r = sys_fcntl(p, (int)a, (int)b, c); break;
    case SYS_PIPE2: r = sys_pipe2(p, a, (uint32_t)b); break;
    case SYS_POLL: r = sys_poll(p, a, b, (int64_t)c); break;
    case SYS_IOCTL: {
        struct file *fl = proc_fd_get(p, (int)a);
        r = fl ? file_ioctl(p, fl, b, c) : AE_BADF;
        break;
    }
    case SYS_CHDIR: r = sys_chdir(p, a); break;
    case SYS_GETCWD: r = sys_getcwd(p, a, b); break;
    case SYS_MKDIR: r = sys_mkdir(p, a, (uint32_t)b); break;
    case SYS_RMDIR: r = sys_remove(p, a, true); break;
    case SYS_UNLINK: r = sys_remove(p, a, false); break;
    case SYS_RENAME: r = sys_rename(p, a, b); break;
    case SYS_TRUNCATE: r = sys_truncate(p, a, (int64_t)b); break;
    case SYS_FTRUNCATE: {
        struct file *fl = proc_fd_get(p, (int)a);
        if (!fl)
            r = AE_BADF;
        else if (fl->kind != FK_VFS || (int64_t)b < 0 || b > UINT32_MAX)
            r = AE_INVAL;
        else if ((fl->flags & AURORA_O_ACCMODE) == AURORA_O_RDONLY)
            r = AE_BADF; /* 1.3: only a descriptor open for writing */
        else if (audit_protected(fl->path))
            r = AE_PERM;
        else
            r = vfs_ftruncate(fl->handle, (uint32_t)b);
        break;
    }
    case SYS_CHMOD: r = sys_chmod(p, a, (uint32_t)b); break;
    case SYS_FCHMOD: {
        struct file *fl = proc_fd_get(p, (int)a);
        if (!fl)
            r = AE_BADF;
        else if (fl->kind != FK_VFS && fl->kind != FK_DIR)
            r = AE_INVAL;
        else {
            struct vfs_stat st;
            r = vfs_stat(fl->path, &st);
            if (!r)
                r = audit_protected(fl->path) ? AE_PERM
                    : (p->uid == 0 || p->uid == st.uid) ? vfs_chmod(fl->path, (uint16_t)(b & 07777)) : AE_PERM;
        }
        break;
    }
    case SYS_CHOWN: {
        char path[VFS_PATH_MAX + 1];
        r = get_path(p, a, path);
        if (!r)
            r = users_check_modify(p, "chown", path);
        if (!r)
            r = p->uid == 0 ? vfs_chown(path, (uint32_t)b, (uint32_t)c) : AE_PERM;
        break;
    }
    case SYS_ACCESS: r = sys_access(p, a, (int)b); break;
    case SYS_SYNC: vfs_sync(); r = 0; break;
    case SYS_FSYNC: {
        struct file *fl = fd_hold(p, a);
        r = fl ? sysio_fsync(p, fl) : AE_BADF;
        file_put(fl);
        break;
    }
    case SYS_SOCKET: r = sys_socket(p, a); break;
    case SYS_CONNECT: {
        struct file *fl = fd_hold(p, a);
        r = fl ? sysio_connect(p, fl, (uint32_t)b, (uint16_t)c, d) : AE_BADF;
        file_put(fl);
        break;
    }
    case SYS_SEND: { /* 2.0d: also local sockets (bytes only) */
        struct file *fl = fd_hold(p, a);
        r = fl ? sysio_send(p, fl, b, c) : AE_BADF;
        file_put(fl);
        break;
    }
    case SYS_RECV: {
        struct file *fl = fd_hold(p, a);
        r = fl ? sysio_recv(p, fl, b, c, d) : AE_BADF;
        file_put(fl);
        break;
    }
    case SYS_RESOLVE: r = sys_resolve(p, a, b, c, d, e); break;
    case SYS_BIND: {
        int s = sock_of(p, a);
        r = s < 0 ? s : sock_bind(s, (uint16_t)b);
        break;
    }
    case SYS_SENDTO: {
        int s = sock_of(p, a);
        struct netargs na = { d, e, 0 };
        r = s < 0 ? s : net_buffer_call(p, s, b, c, false, do_sendto, &na);
        break;
    }
    case SYS_RECVFROM: {
        int s = sock_of(p, a);
        struct netargs na = { 0, 0, e };
        r = s < 0 ? s : net_buffer_call(p, s, b, c, true, do_recvfrom, &na);
        if (r >= 0 && d) {
            struct aurora_sockaddr from = { (uint32_t)na.a, (uint16_t)na.b, 0 };
            if (copy_to_user(p, d, &from, sizeof from))
                r = AE_FAULT;
        }
        break;
    }
    case SYS_NETINFO: {
        const struct net_config *nc = net_info();
        struct aurora_netinfo ni;
        memset(&ni, 0, sizeof ni);
        ni.up = nc->up;
        ni.configured = nc->configured;
        memcpy(ni.mac, nc->mac, 6);
        ni.ip = nc->ip;
        ni.netmask = nc->netmask;
        ni.gateway = nc->gateway;
        ni.dns = nc->dns;
        ni.rx_packets = nc->rx_packets;
        ni.tx_packets = nc->tx_packets;
        r = copy_to_user(p, a, &ni, sizeof ni);
        break;
    }
    case SYS_PING: {
        uint64_t rtt = 0;
        r = users_check_flag(p, "ping", AURORA_SB_NET);
        if (!r)
            r = net_ping((uint32_t)a, (uint16_t)b, c ? MIN(c, 30000ull) : 2000, &rtt);
        if (r == 0)
            r = (long)rtt;
        break;
    }
    case SYS_UPTIME: r = (long)time_ms(); break;
    case SYS_SYSINFO: r = sys_sysinfo(p, a); break;
    case SYS_UNAME: r = sys_uname(p, a); break;
    case SYS_SHM_CREATE: r = sys_shm_create(p, a, b); break;
    case SYS_SOCKETPAIR: r = sys_socketpair(p, a, b); break;
    case SYS_LOCAL_LISTEN:
    case SYS_LOCAL_CONNECT: r = sys_local(p, nr, a, b, c); break;
    case SYS_ACCEPT: r = sys_accept(p, (int)a, b); break;
    case SYS_SENDMSG: r = sys_sendmsg(p, (int)a, b); break;
    case SYS_RECVMSG: r = sys_recvmsg(p, (int)a, b); break;
    case SYS_TEST_EVENT: r = sys_test_event(p, a, b); break;
    case SYS_CPUINFO: r = sys_cpuinfo(p, a); break;
    case SYS_PROCLIST: r = sys_proclist(p, a); break;
    case SYS_TESTOP: r = p->uid == 0 && !p->sb ? sys_testop(p, a, b, c) : AE_PERM; break;
    case SYS_POWER:
        if (p->uid != 0 || users_check_priv(p, "power"))
            r = AE_PERM;
        else if (a != POWER_RESTART && a != POWER_OFF && a != POWER_SUSPEND)
            r = AE_INVAL;
        else if (a == POWER_SUSPEND && !suspend_supported())
            r = AE_NOTSUP;
        else {
            power_request((int)a);
            r = 0;
        }
        break;
    case SYS_POWER_STATUS: r = sys_power_status(p, a); break;
    case SYS_KLOG: {
        struct heap_stats hs;
        kheap_stats(&hs);
        struct aurora_klog k;
        memset(&k, 0, sizeof k);
        k.heap_used = hs.used_bytes;
        k.heap_allocs = hs.alloc_count;
        k.heap_mapped = hs.mapped_bytes;
        k.display_owned = display_owned();
        k.display_generation = display_generation();
        struct vfs_storage stg;
        vfs_storage(&stg);
        struct vfs_usage u;
        vfs_usage(&u);
        k.vfs_generation = vfs_generation();
        k.pfs_commits = stg.commits;
        k.pfs_blocks_written = stg.blocks_written;
        k.ram_bytes = u.ram_bytes;
        k.ram_nodes = u.ram_nodes;
        k.open_files = u.open_files;
        k.pfs_used_blocks = stg.used_blocks;
        k.pfs_total_blocks = stg.total_blocks;
        k.pfs_corrupt_files = stg.corrupt_files;
        k.pfs_last_error = stg.last_error;
        k.home_persistent = stg.persistent;
        k.heap_peak = hs.peak_used_bytes;
        k.heap_limit = hs.limit_bytes;
        k.usable_pages = pmm_state()->usable_pages;
        k.kbd_dropped = ps2_kbd_ring()->dropped;
        k.mouse_dropped = ps2_mouse_ring()->dropped;
        k.sockets = (uint32_t)sock_count();
        k.kernel_table_pages = (uint32_t)vmm_kernel_table_pages();
        k.firmware = g_boot.firmware_type == LIMINE_FIRMWARE_TYPE_X86BIOS ? 1
                     : g_boot.firmware_type == LIMINE_FIRMWARE_TYPE_EFI32  ? 3
                                                                           : 2;
        r = copy_to_user(p, a, &k, sizeof k);
        break;
    }
    case SYS_TRACE:
        r = users_check_priv(p, "trace");
        if (!r)
            r = sys_trace(p, a, b, c, d);
        break;
    case SYS_PROF:
        r = users_check_priv(p, "prof");
        if (!r)
            r = sys_prof(p, a, b, c, d);
        break;
    /* ---- 0.9 (numbers 140+) ---- */
    case SYS_GETRANDOM_EX: r = sys_getrandom(p, a, b, c); break;
    case SYS_KCOV: r = sys_kcov(p, a, b, c); break;
    case SYS_GETRLIMIT: r = sys_getrlimit(p, a, b); break;
    case SYS_SETRLIMIT:
        r = users_check_priv(p, "setrlimit");
        if (!r)
            r = sys_setrlimit(p, a, b);
        break;
    case SYS_CLOCK_SETTIME:
        r = users_check_priv(p, "clock_settime");
        if (!r)
            r = sys_clock_settime(p, (int)a, b);
        break;
    case SYS_HARDEN:
        r = a == AURORA_HARDEN_STATUS ? 0 : users_check_priv(p, "harden");
        if (!r)
            r = sys_harden(p, a, b, c);
        break;
    /* Merge of 1.3 (sandbox) with 0.9, 1.4, 1.5 and 1.8: new sockets need
     * the net grant (descriptors already held keep working); everything
     * that changes system state or reads other processes needs an
     * unsandboxed caller. */
    case SYS_SOCKET2:
        r = users_check_flag(p, "socket", AURORA_SB_NET); /* AF_INET, AF_INET6 */
        if (!r)
            r = sys_socket2(p, a, b, c);
        break;
    case SYS_BIND2: r = sys_bind2(p, a, b); break;
    case SYS_LISTEN: {
        int s = sock_of(p, a);
        r = s < 0 ? s : sock_listen(s, (int)b);
        break;
    }
    case SYS_ACCEPT2: r = sys_accept2(p, a, b, c); break;
    case SYS_CONNECT2: r = sys_connect2(p, a, b, c); break;
    case SYS_SENDTO2: r = sys_sendto2(p, a, b, c, d, e); break;
    case SYS_RECVFROM2: r = sys_recvfrom2(p, a, b, c, d, e, g); break;
    case SYS_SOCKNAME: r = sys_sockname(p, a, b, c); break;
    case SYS_SOCKOPT: r = sys_sockopt(p, a, b, c); break;
    case SYS_SHUTDOWN: r = sys_shutdown(p, a, b); break;
    case SYS_RESOLVE2:
        r = users_check_flag(p, "resolve", AURORA_SB_NET);
        if (!r)
            r = sys_resolve2(p, a, b, c, d, e);
        break;
    case SYS_NETINFO6: r = sys_netinfo6(p, a); break;
    case SYS_PING6:
        r = users_check_flag(p, "ping", AURORA_SB_NET);
        if (!r)
            r = sys_ping6(p, a, b, c);
        break;
    case SYS_PF:
        r = users_check_priv(p, "pf");
        if (!r)
            r = sys_pf(p, a, b, c);
        break;
    case SYS_MEDIA: /* 1.7 (core/sys_storage.c); 1.3: only listing inside a sandbox */
        r = a == AURORA_MEDIA_LIST ? 0 : users_check_priv(p, "media");
        if (!r)
            r = sys_media(p, a, b, c, d);
        break;
    case SYS_SNAPSHOT:
        r = a == AURORA_SNAP_LIST ? 0 : users_check_priv(p, "snapshot");
        if (!r)
            r = sys_snapshot(p, a, b, c, d);
        break;
    case SYS_QUOTA:
        r = a == AURORA_QUOTA_GET ? 0 : users_check_priv(p, "quota");
        if (!r)
            r = sys_quota(p, a, b, c);
        break;
    case SYS_AUTH: r = sys_auth(p, a, b, c, d); break; /* 1.3 (core/sys_users.c) */
    case SYS_ACCOUNT: r = sys_account(p, a, b, c, d); break;
    case SYS_SANDBOX: r = sys_sandbox(p, a, b); break;
    case SYS_AUDIT: r = sys_audit(p, a, b, c); break;
    /* ---- 2.0d (numbers 320-329): ring operations run through sysio_* ---- */
    case SYS_AIO_SETUP: r = aio_setup(p, a); break;
    case SYS_AIO_ENTER: r = aio_enter(p, (int)a, b, c, d, (int64_t)e); break;
    case SYS_AIO_STATS: r = aio_stats(p, (int)a, b); break;
    /* ---- 2.0b (numbers 300-319): capability handles ---- */
    case SYS_HANDLE_DUP: r = sys_handle_dup(p, (int)a, b, c); break;
    case SYS_HANDLE_REDUCE: r = sys_handle_reduce(p, (int)a, b); break;
    case SYS_HANDLE_INFO: r = sys_handle_info(p, (int)a, b); break;
    case SYS_HANDLE_CLOSE: r = proc_fd_close(p, (int)a); break;
    case SYS_HANDLE_SEND: r = sys_handle_send(p, (int)a, b); break;
    case SYS_HANDLE_RECV: r = sys_handle_recv(p, (int)a, b); break;
    case SYS_HANDLE_SANDBOX: r = sys_handle_sandbox(p, a, b, c); break;
    case SYS_DEVICE_OPEN: r = sys_device_open(p, a, b); break;
    case SYS_DEVICE_MMIO: r = sys_device_mmio(p, (int)a, b, c); break;
    case SYS_DEVICE_IRQ: r = sys_device_irq(p, (int)a, b, c); break;
    case SYS_DEVICE_DMA: r = sys_device_dma(p, (int)a, b, c); break;
    case SYS_DEVICE_INFO: r = sys_device_info(p, (int)a, b); break;    /* 2.0c */
    case SYS_DEVICE_RING: r = sys_device_ring(p, (int)a, b); break;
    case SYS_DEVICE_PIO: r = sys_device_pio(p, (int)a, b); break;
    case SYS_DEVICE_CTL: r = sys_device_ctl(p, (int)a, b, c); break;
    case SYS_DRV_SUPERVISE: r = sys_drv_supervise(p, a); break;
    default: r = AE_NOSYS; break;
    }
    TRACE(AURORA_TRC_SYSCALL, AURORA_TR_SYS_EXIT, nr, r);
    r = errno_from(r);
    f->rax = (uint64_t)(int64_t)r;
    t->sys_restart = r == -AURORA_EINTR ? (uint32_t)nr + 1 : 0;
    kcov_syscall_exit();
    bkl_unlock();
}
