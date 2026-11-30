#ifndef AURORA_ABI_H
#define AURORA_ABI_H
/* User/kernel ABI (0.6), shared by the kernel and Aurora's libc layer.
 *
 * System calls: `int $0x80` with the call number in rax and up to six
 * arguments in rdi, rsi, rdx, r10, r8, r9. The result is returned in rax;
 * values in [-4095, -1] are negated errno values (AURORA_E*, numerically the
 * same as newlib's <errno.h>). All other registers are preserved.
 *
 * The numbering is Aurora's own; the semantics follow POSIX where a call has
 * a POSIX counterpart. This is deliberately not the Linux ABI (decision
 * D-0.6-2). Only fixed-width types are used in structures.
 *
 * 1.0b: this header is the frozen 1.0 ABI (docs/abi/). Within 1.x it may
 * only grow: new call numbers, new constants, new meanings for `spare`
 * fields, new structures. Nothing listed in tests/abi/abi-1.0.h (the
 * machine-checked layout of every structure, every number and every
 * constant at the freeze) may change; host tests and the kernel build
 * fail when it does. Output structures end in `spare` words the kernel
 * zeroes; input structures' `spare` words must be zero (EINVAL). */
#include <stdint.h>

/* 1.0b: ABI version, (major << 16) | minor. The kernel reports it in
 * struct aurora_sysinfo.abi_version and in the auxiliary vector
 * (AURORA_AT_ABI_VERSION). 1.x raises the minor number when it adds;
 * the major number changes only with 2.0's compat layer. */
#define AURORA_ABI_MAJOR 1
#define AURORA_ABI_MINOR 3 /* 1.1: 2.0d rings (320-322), 2.1 usbraw/inject, OSK keys-seen; 1.2: 2.0b handles (300-310); 1.3: 2.0c drivers (311-315) */
#define AURORA_ABI_VERSION ((AURORA_ABI_MAJOR << 16) | AURORA_ABI_MINOR)

enum aurora_syscall {
    /* processes and threads */
    SYS_EXIT = 0,           /* (int status): ends every thread of the process */
    SYS_THREAD_EXIT = 1,    /* (int status): ends the calling thread */
    SYS_FORK = 2,           /* () -> child pid (parent), 0 (child) */
    SYS_EXECVE = 3,         /* (path, char *const argv[], char *const envp[]) */
    SYS_SPAWN = 4,          /* (path, argv, envp, const struct aurora_spawn *) -> pid */
    SYS_WAITPID = 5,        /* (pid, int *status, options) -> pid, 0 (WNOHANG) */
    SYS_GETPID = 6,
    SYS_GETPPID = 7,
    SYS_GETTID = 8,
    SYS_KILL = 9,           /* (pid, sig): pid > 0 process, 0 own group, < -1 group -pid */
    SYS_SIGACTION = 10,     /* (sig, const struct aurora_sigaction *, struct aurora_sigaction *) */
    SYS_SIGPROCMASK = 11,   /* (how, const uint64 *set, uint64 *old) */
    SYS_SIGRETURN = 12,     /* () only from the signal trampoline */
    SYS_SIGPENDING = 13,    /* (uint64 *set) */
    SYS_SIGSUSPEND = 14,    /* (const uint64 *mask) -> -EINTR */
    SYS_THREAD_CREATE = 15, /* (const struct aurora_thread *) -> tid */
    SYS_FUTEX = 16,         /* (uint32 *addr, op, uint32 val, int64 timeout_ns) */
    SYS_SET_FSBASE = 17,    /* (uint64 base): thread-local storage pointer */
    SYS_SETPGID = 18,       /* (pid, pgid) */
    SYS_GETPGID = 19,       /* (pid) */
    SYS_SETSID = 20,
    SYS_GETUID = 21,
    SYS_GETGID = 22,
    SYS_SETUID = 23,        /* (uid) root only, or to the current uid */
    SYS_SETGID = 24,
    SYS_YIELD = 25,
    SYS_NANOSLEEP = 26,     /* (uint64 ns) -> 0 or -EINTR */
    SYS_CLOCK_GETTIME = 27, /* (clock, struct aurora_timespec *) */
    SYS_UMASK = 28,         /* (mask) -> old mask */
    SYS_GETRANDOM = 29,     /* (void *buf, uint64 len) -> len */
    SYS_ALARM = 30,         /* (uint32 seconds) -> seconds left on the old alarm */

    /* memory */
    SYS_BRK = 32,           /* (uint64 addr) -> new break (0 queries) */
    SYS_MMAP = 33,          /* (addr, len, prot, flags, fd, offset) -> address */
    SYS_MUNMAP = 34,        /* (addr, len) */
    SYS_MPROTECT = 35,      /* (addr, len, prot) */

    /* files */
    SYS_OPEN = 40,          /* (path, flags, mode) -> fd */
    SYS_CLOSE = 41,
    SYS_READ = 42,
    SYS_WRITE = 43,
    SYS_LSEEK = 44,         /* (fd, int64 offset, whence) -> new offset */
    SYS_FSTAT = 45,         /* (fd, struct aurora_stat *) */
    SYS_STAT = 46,          /* (path, struct aurora_stat *) */
    SYS_GETDENTS = 47,      /* (fd, void *buf, uint64 len) -> bytes (0 = end) */
    SYS_DUP = 48,
    SYS_DUP3 = 49,          /* (old, new, flags): flags 0 behaves like dup2 */
    SYS_FCNTL = 50,         /* (fd, cmd, arg) */
    SYS_PIPE2 = 51,         /* (int fds[2], flags) */
    SYS_POLL = 52,          /* (struct aurora_pollfd *, n, int64 timeout_ms) */
    SYS_IOCTL = 53,         /* (fd, request, arg) */
    SYS_CHDIR = 54,
    SYS_GETCWD = 55,        /* (buf, size) -> length including NUL */
    SYS_MKDIR = 56,         /* (path, mode) */
    SYS_RMDIR = 57,
    SYS_UNLINK = 58,
    SYS_RENAME = 59,        /* (from, to): atomic, replaces a file at `to` */
    SYS_TRUNCATE = 60,      /* (path, length) */
    SYS_FTRUNCATE = 61,     /* (fd, length) */
    SYS_CHMOD = 62,         /* (path, mode) */
    SYS_FCHMOD = 63,        /* (fd, mode) */
    SYS_CHOWN = 64,         /* (path, uid, gid) root only */
    SYS_ACCESS = 65,        /* (path, R_OK|W_OK|X_OK) using the real ids */
    SYS_SYNC = 66,
    SYS_FSYNC = 67,

    /* network (0.4 calls; sockets live in the descriptor table) */
    SYS_SOCKET = 80,        /* (uint32 type) -> fd */
    SYS_CONNECT = 81,       /* (fd, uint32 ipv4_be, uint16 port, uint64 timeout_ms) */
    SYS_SEND = 82,          /* (fd, buf, len) -> bytes */
    SYS_RECV = 83,          /* (fd, buf, len, uint64 timeout_ms) -> bytes (0 = closed) */
    SYS_RESOLVE = 84,       /* (name, uint32 *ipv4_be, timeout_ms, server_be, port) */
    SYS_BIND = 85,          /* (fd, uint16 port) UDP only */
    SYS_SENDTO = 86,        /* (fd, buf, len, uint32 ip, uint16 port) */
    SYS_RECVFROM = 87,      /* (fd, buf, len, struct aurora_sockaddr *, timeout_ms) */
    SYS_NETINFO = 88,       /* (struct aurora_netinfo *) */
    SYS_PING = 89,          /* (uint32 ipv4_be, uint16 seq, timeout_ms) -> round trip ms */

    /* system */
    SYS_UPTIME = 96,        /* () -> milliseconds since boot */
    SYS_SYSINFO = 97,       /* (struct aurora_sysinfo *) */
    SYS_UNAME = 98,         /* (struct aurora_utsname *) */

    /* 0.7: shared memory, local message sockets, test markers */
    SYS_SHM_CREATE = 99,    /* (uint64 size, flags) -> fd; mmap it MAP_SHARED */
    SYS_SOCKETPAIR = 100,   /* (int fds[2], flags): connected local message sockets */
    SYS_LOCAL_LISTEN = 101, /* (const char *name, backlog, flags) -> listening fd */
    SYS_LOCAL_CONNECT = 102,/* (const char *name, flags) -> connected fd */
    SYS_ACCEPT = 103,       /* (fd, flags) -> connected fd */
    SYS_SENDMSG = 104,      /* (fd, const struct aurora_msg *) -> bytes */
    SYS_RECVMSG = 105,      /* (fd, struct aurora_msg *) -> bytes (0 = peer closed) */
    SYS_TEST_EVENT = 106,   /* (const char *text, len): "@@text" on the serial log, test builds */
    SYS_POWER = 107,        /* (how): 1 restart, 2 power off, 3 suspend (S3, 1.4); root only; syncs /home first */
    SYS_KLOG = 108,         /* (struct aurora_klog *): kernel log statistics and heap use */
    SYS_CPUINFO = 109,      /* (struct aurora_cpus *) */
    SYS_PROCLIST = 110,     /* (struct aurora_procs *) */
    SYS_TESTOP = 111,       /* (op, arg, void *out): test builds only (TLB shootdown test) */
    SYS_COUNT = 112,

    /* 0.9: hardening (numbers from 140 on; see the 0.9 section below) */
    SYS_GETRANDOM_EX = 140, /* (void *buf, uint64 len, flags AURORA_GRND_*) -> len */
    SYS_KCOV = 141,         /* (op AURORA_KCOV_*, arg, void *out): coverage of the calling thread */
    SYS_GETRLIMIT = 142,    /* (resource, struct aurora_rlimit *) */
    SYS_SETRLIMIT = 143,    /* (resource, const struct aurora_rlimit *): raising needs root */
    SYS_CLOCK_SETTIME = 144,/* (clock, const struct aurora_timespec *): REALTIME only, root */
    SYS_HARDEN = 145,       /* (op AURORA_HARDEN_*, arg, void *out) */
    SYS_COUNT_09 = 146,
    /* 1.8 observability (numbers from 180 on; see docs/observability.md) */
    SYS_TRACE = 180,        /* (op, arg, void *buf, len): AURORA_TRACE_* below; root only */
    SYS_TRACE_MARK = 181,   /* (id, arg): user tracepoint (compositor frames); no-op when disabled */
    SYS_PROF = 182,         /* (op, arg, void *buf, len): AURORA_PROF_* below; root only */
    /* 1.4 power management (numbers from 220 on, after every other release) */
    SYS_POWER_STATUS = 220, /* (struct aurora_power_status *): battery, AC, lid, backlight, sleep */
    SYS_COUNT_14 = 221,
    /* 1.5: networking expansion (numbers from 240 on). Addresses are struct aurora_sockaddr6 */
    SYS_SOCKET2 = 240,      /* (family AURORA_AF_*, type AURORA_SOCK_*, flags O_NONBLOCK|O_CLOEXEC) -> fd */
    SYS_BIND2 = 241,        /* (fd, const struct aurora_sockaddr6 *) */
    SYS_LISTEN = 242,       /* (fd, backlog): TCP */
    SYS_ACCEPT2 = 243,      /* (fd, struct aurora_sockaddr6 *peer or 0, flags O_NONBLOCK|O_CLOEXEC) -> fd */
    SYS_CONNECT2 = 244,     /* (fd, const struct aurora_sockaddr6 *, timeout_ms) -> 0, -EINPROGRESS (non-blocking) */
    SYS_SENDTO2 = 245,      /* (fd, buf, len, flags AURORA_SOCK_MSG_*, const struct aurora_sockaddr6 * or 0) -> bytes */
    SYS_RECVFROM2 = 246,    /* (fd, buf, len, flags AURORA_SOCK_MSG_*, struct aurora_sockaddr6 * or 0, timeout_ms) -> bytes */
    SYS_SOCKNAME = 247,     /* (fd, which 0 local / 1 peer, struct aurora_sockaddr6 *) */
    SYS_SOCKOPT = 248,      /* (fd, op AURORA_SO_*, int64 value) -> value: get or set an option */
    SYS_SHUTDOWN = 249,     /* (fd, how 0 read / 1 write / 2 both) */
    SYS_RESOLVE2 = 250,     /* (name, uint32 qtype 1 A / 28 AAAA, struct aurora_sockaddr6 *out, max, const struct aurora_resolve *) -> count */
    SYS_NETINFO6 = 251,     /* (struct aurora_netinfo6 *) */
    SYS_PING6 = 252,        /* (const struct aurora_sockaddr6 *, uint16 seq, timeout_ms) -> round trip ms */
    SYS_PF = 253,           /* (op AURORA_PF_*, void *arg, uint64 n): packet filter; changes need root */
    /* 1.7 storage (numbers from 200 on; docs/filesystem.md) */
    SYS_MEDIA = 200,        /* (op AURORA_MEDIA_*, arg, void *buf, len): removable media at /media */
    SYS_SNAPSHOT = 201,     /* (op AURORA_SNAP_*, const char *name, arg, len): PFS snapshots of /home; changes need root */
    SYS_QUOTA = 202,        /* (op AURORA_QUOTA_*, uid, arg): per-uid quotas on /home; setting needs root */
    /* 1.3 accounts, elevation, sandboxing, audit (numbers 260-279; docs/security.md) */
    SYS_AUTH = 260,         /* (op AURORA_AUTH_*, const char *user, const char *password, struct aurora_account *out) */
    SYS_ACCOUNT = 261,      /* (op AURORA_ACCT_*, const void *arg, void *buf, uint64 len) */
    SYS_SANDBOX = 262,      /* (op AURORA_SB_*, struct aurora_sandbox *): narrow-only grants, inherited */
    SYS_AUDIT = 263,        /* (op AURORA_AUDIT_*, const char *text or buf, uint64 len) */

    /* 2.0b: capability handles (numbers 300-319; see the 2.0b section and docs/capabilities.md) */
    SYS_HANDLE_DUP = 300,     /* (h, uint32 rights mask, flags O_CLOEXEC) -> new handle with rights & mask */
    SYS_HANDLE_REDUCE = 301,  /* (h, uint32 rights mask): rights &= mask, in place */
    SYS_HANDLE_INFO = 302,    /* (h, struct aurora_handle_info *) */
    SYS_HANDLE_CLOSE = 303,   /* (h) */
    SYS_HANDLE_SEND = 304,    /* (local socket, const struct aurora_hmsg *) -> bytes */
    SYS_HANDLE_RECV = 305,    /* (local socket, struct aurora_hmsg *) -> bytes (0 = peer closed) */
    SYS_HANDLE_SANDBOX = 306, /* (const struct aurora_sandbox *, const struct aurora_handle_grant *, n) */
    SYS_DEVICE_OPEN = 307,    /* (const char *name, flags O_CLOEXEC) -> device handle; root, not sandboxed */
    SYS_DEVICE_MMIO = 308,    /* (device h, index, flags) -> memory-region handle (mmap it MAP_SHARED) */
    SYS_DEVICE_IRQ = 309,     /* (device h, index, flags) -> IRQ handle (read waits, write acknowledges) */
    SYS_DEVICE_DMA = 310,     /* (device h, uint64 bytes, flags) -> DMA buffer handle (memory region + device address) */
    /* 2.0c: user-space drivers (see the 2.0c section and docs/drivers.md) */
    SYS_DEVICE_INFO = 311,    /* (device h, struct aurora_device_info *) */
    SYS_DEVICE_RING = 312,    /* (device h, flags O_CLOEXEC) -> memory-region handle of the request ring; binds the driver */
    SYS_DEVICE_PIO = 313,     /* (device h, struct aurora_pio *) -> value read (port I/O inside the device's I/O BAR) */
    SYS_DEVICE_CTL = 314,     /* (device h, AURORA_DCTL_* op, arg) */
    SYS_DRV_SUPERVISE = 315,  /* (flags 0): the caller and what it spawns from now on are the driver supervisor */
    SYS_HANDLE_FIRST = 300,
    SYS_HANDLE_LAST = 319,    /* 316-319 reserved */

    /* 2.0d: asynchronous I/O rings (numbers 320-329; see the 2.0d section) */
    SYS_AIO_SETUP = 320,    /* (struct aurora_aio_params *) -> ring descriptor */
    SYS_AIO_ENTER = 321,    /* (ring, to_submit, min_complete, flags, int64 timeout_ns) -> SQEs consumed */
    SYS_AIO_STATS = 322,    /* (ring, struct aurora_aio_stats *) */
    SYS_AIO_FIRST = 320,
    SYS_AIO_LAST = 329,     /* 323-329 reserved for 2.0c (registered buffers) */
};

/* errno values (negated in system call results). Identical to newlib. */
#define AURORA_EPERM 1
#define AURORA_ENOENT 2
#define AURORA_ESRCH 3
#define AURORA_EINTR 4
#define AURORA_EIO 5
#define AURORA_ENXIO 6
#define AURORA_E2BIG 7
#define AURORA_ENOEXEC 8
#define AURORA_EBADF 9
#define AURORA_ECHILD 10
#define AURORA_EAGAIN 11
#define AURORA_ENOMEM 12
#define AURORA_EACCES 13
#define AURORA_EFAULT 14
#define AURORA_EBUSY 16
#define AURORA_EEXIST 17
#define AURORA_EXDEV 18
#define AURORA_ENODEV 19
#define AURORA_ENOTDIR 20
#define AURORA_EISDIR 21
#define AURORA_EINVAL 22
#define AURORA_ENFILE 23
#define AURORA_EMFILE 24
#define AURORA_ENOTTY 25
#define AURORA_EFBIG 27
#define AURORA_ENOSPC 28
#define AURORA_ESPIPE 29
#define AURORA_EROFS 30
#define AURORA_EMLINK 31
#define AURORA_EPIPE 32
#define AURORA_ERANGE 34
#define AURORA_EDEADLK 45
#define AURORA_ETIME 62       /* 2.0d: a ring timeout expired */
#define AURORA_ECANCELED 140  /* 2.0d: a ring operation was cancelled */
#define AURORA_ENOSYS 88
#define AURORA_ENOTEMPTY 90
#define AURORA_ENAMETOOLONG 91
#define AURORA_ECONNRESET 104
#define AURORA_ENOTSOCK 108
#define AURORA_ECONNREFUSED 111
#define AURORA_EADDRINUSE 112
#define AURORA_ENETDOWN 115
#define AURORA_ETIMEDOUT 116
#define AURORA_EHOSTUNREACH 118
#define AURORA_EDQUOT 132
#define AURORA_ENOTSUP 134
/* 1.5 sockets */
#define AURORA_EOPNOTSUPP 95
#define AURORA_EAFNOSUPPORT 106
#define AURORA_ENOPROTOOPT 109
#define AURORA_ENETUNREACH 114
#define AURORA_EINPROGRESS 119
#define AURORA_EALREADY 120
#define AURORA_EMSGSIZE 122
#define AURORA_EADDRNOTAVAIL 125
#define AURORA_EISCONN 127
#define AURORA_ENOTCONN 128
/* A name that does not resolve is reported as ENOENT. */

/* open() flags: newlib's <sys/_default_fcntl.h> values */
#define AURORA_O_RDONLY 0x0
#define AURORA_O_WRONLY 0x1
#define AURORA_O_RDWR 0x2
#define AURORA_O_ACCMODE 0x3
#define AURORA_O_APPEND 0x0008
#define AURORA_O_CREAT 0x0200
#define AURORA_O_TRUNC 0x0400
#define AURORA_O_EXCL 0x0800
#define AURORA_O_NONBLOCK 0x4000
#define AURORA_O_NOCTTY 0x8000
#define AURORA_O_CLOEXEC 0x40000
#define AURORA_O_DIRECTORY 0x200000

/* fcntl */
#define AURORA_F_DUPFD 0
#define AURORA_F_GETFD 1
#define AURORA_F_SETFD 2
#define AURORA_F_GETFL 3
#define AURORA_F_SETFL 4
#define AURORA_F_DUPFD_CLOEXEC 14
#define AURORA_FD_CLOEXEC 1

/* lseek */
#define AURORA_SEEK_SET 0
#define AURORA_SEEK_CUR 1
#define AURORA_SEEK_END 2

/* File types and permission bits (st_mode), as in newlib's <sys/stat.h>. */
#define AURORA_S_IFMT 0170000
#define AURORA_S_IFDIR 0040000
#define AURORA_S_IFCHR 0020000
#define AURORA_S_IFREG 0100000
#define AURORA_S_IFIFO 0010000
#define AURORA_S_IFSOCK 0140000
#define AURORA_S_IFBLK 0060000 /* 0.8 */

#define AURORA_R_OK 4
#define AURORA_W_OK 2
#define AURORA_X_OK 1

struct aurora_stat {
    uint64_t dev, ino;
    uint32_t mode, nlink, uid, gid;
    uint64_t rdev, size, blksize, blocks;
    int64_t atime, mtime, ctime; /* seconds since the epoch */
    uint64_t spare[4]; /* 1.0b: zero; room for 1.x fields */
};

/* getdents record: reclen bytes, 8-byte aligned, NUL-terminated name. */
struct aurora_dirent {
    uint64_t ino;
    uint16_t reclen;
    uint8_t type; /* AURORA_DT_* */
    char name[];
};
#define AURORA_DT_UNKNOWN 0
#define AURORA_DT_CHR 2
#define AURORA_DT_DIR 4
#define AURORA_DT_REG 8

/* mmap */
#define AURORA_PROT_NONE 0
#define AURORA_PROT_READ 1
#define AURORA_PROT_WRITE 2
#define AURORA_PROT_EXEC 4
#define AURORA_MAP_SHARED 0x01
#define AURORA_MAP_PRIVATE 0x02
#define AURORA_MAP_FIXED 0x10
#define AURORA_MAP_ANONYMOUS 0x20

/* waitpid: status encoding matches newlib's <sys/wait.h>:
 * exited: code << 8; killed by a signal: the signal number. */
#define AURORA_WNOHANG 1

/* Signals: newlib's default numbering. */
#define AURORA_SIGHUP 1
#define AURORA_SIGINT 2
#define AURORA_SIGQUIT 3
#define AURORA_SIGILL 4
#define AURORA_SIGTRAP 5
#define AURORA_SIGABRT 6
#define AURORA_SIGFPE 8
#define AURORA_SIGKILL 9
#define AURORA_SIGBUS 10
#define AURORA_SIGSEGV 11
#define AURORA_SIGSYS 12
#define AURORA_SIGPIPE 13
#define AURORA_SIGALRM 14
#define AURORA_SIGTERM 15
#define AURORA_SIGURG 16
#define AURORA_SIGSTOP 17
#define AURORA_SIGTSTP 18
#define AURORA_SIGCONT 19
#define AURORA_SIGCHLD 20
#define AURORA_SIGTTIN 21
#define AURORA_SIGTTOU 22
#define AURORA_SIGIO 23
#define AURORA_SIGWINCH 28
#define AURORA_SIGUSR1 30
#define AURORA_SIGUSR2 31
#define AURORA_NSIG 32

#define AURORA_SIG_DFL 0ull
#define AURORA_SIG_IGN 1ull
#define AURORA_SA_RESTART 0x10000000u
#define AURORA_SA_NODEFER 0x40000000u
#define AURORA_SA_RESETHAND 0x80000000u
#define AURORA_SA_SIGINFO 0x2u
#define AURORA_SIG_BLOCK 1
#define AURORA_SIG_UNBLOCK 2
#define AURORA_SIG_SETMASK 0

struct aurora_sigaction {
    uint64_t handler;  /* SIG_DFL, SIG_IGN or a function (int sig) */
    uint64_t restorer; /* code that calls SYS_SIGRETURN; required for handlers */
    uint64_t mask;     /* bit (sig - 1) blocked while the handler runs */
    uint32_t flags;
    uint32_t reserved;
};

/* Signal frame pushed on the user stack, below the 128-byte red zone and
 * 64-byte aligned. The handler is entered with RSP pointing 8 bytes below
 * the frame, at a return address that is the action's restorer (which calls
 * SYS_SIGRETURN with RSP at the frame), as if the handler had been called.
 * rdi = signal, rsi = 0, rdx = frame. */
struct aurora_sigframe {
    uint64_t sig;
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t rip, rflags, rsp;
    uint64_t mask;     /* signal mask to restore */
    uint64_t fsbase;
    uint64_t reserved;
    uint8_t fxsave[512] __attribute__((aligned(16)));
};

/* Thread creation */
struct aurora_thread {
    uint64_t entry;     /* void entry(void *arg) - must not return */
    uint64_t stack;     /* initial RSP (16-byte aligned, minus 8 as after a call) */
    uint64_t arg;
    uint64_t fsbase;    /* TLS block of the new thread */
    uint64_t clear_tid; /* uint32 *: set to 0 and futex-woken when the thread exits */
    uint64_t spare[4]; /* 1.0b: must be zero (EINVAL otherwise); room for 1.x fields */
};

#define AURORA_FUTEX_WAIT 0
#define AURORA_FUTEX_WAKE 1

/* Native process creation (posix_spawn). fd_map[i] is the parent descriptor
 * that becomes descriptor i in the child, or -1 to leave i closed; entries
 * past nfds are closed. */
#define AURORA_SPAWN_FDS 16
#define AURORA_SPAWN_SETPGROUP 1
#define AURORA_SPAWN_SETSIGMASK 2
#define AURORA_SPAWN_SETSIGDEF 4
/* 0.7: the child leads a new session; if its descriptor 0 is a terminal
 * that becomes its controlling terminal and (unless BACKGROUND) the child's
 * group the terminal's foreground group. */
#define AURORA_SPAWN_SETSID 8
#define AURORA_SPAWN_BACKGROUND 16
struct aurora_spawn {
    uint32_t flags;
    int32_t pgroup;
    uint32_t nfds;
    int32_t fd_map[AURORA_SPAWN_FDS];
    uint32_t pad;      /* 1.0b: was implicit padding; must be zero */
    uint64_t sigmask;
    uint64_t sigdefault;
    uint64_t spare[4]; /* 1.0b: must be zero (EINVAL otherwise); room for 1.x fields */
};

struct aurora_pollfd {
    int32_t fd;
    int16_t events, revents;
};
#define AURORA_POLLIN 0x0001
#define AURORA_POLLPRI 0x0002
#define AURORA_POLLOUT 0x0004
#define AURORA_POLLERR 0x0008
#define AURORA_POLLHUP 0x0010
#define AURORA_POLLNVAL 0x0020

struct aurora_timespec {
    int64_t sec, nsec;
};
#define AURORA_CLOCK_REALTIME 1
#define AURORA_CLOCK_MONOTONIC 4
#define AURORA_CLOCK_PROCESS_CPUTIME 2
#define AURORA_CLOCK_THREAD_CPUTIME 3
/* 2.2 (D-2.2-11): the hardware counter (HPET, or the TSC when invariant),
 * nanoseconds since boot. CLOCK_MONOTONIC counts timer interrupts and loses
 * time when they are delivered late (QEMU TCG under load); this one does
 * not. Falls back to CLOCK_MONOTONIC without an HPET. */
#define AURORA_CLOCK_MONOTONIC_RAW 5

/* Terminal ioctls and termios (Aurora layout; libc's <termios.h> uses it
 * directly). */
#define AURORA_TCGETS 0x5401
#define AURORA_TCSETS 0x5402
#define AURORA_TCSETSW 0x5403
#define AURORA_TCSETSF 0x5404
#define AURORA_TIOCGPGRP 0x540F
#define AURORA_TIOCSPGRP 0x5410
#define AURORA_TIOCGWINSZ 0x5413
#define AURORA_TIOCSWINSZ 0x5414
#define AURORA_FIONREAD 0x541B
#define AURORA_TIOCSCTTY 0x540E

#define AURORA_NCCS 16
struct aurora_termios {
    uint32_t iflag, oflag, cflag, lflag;
    uint8_t cc[AURORA_NCCS];
    uint32_t ispeed, ospeed;
};
/* iflag */
#define AURORA_ICRNL 0x0100
#define AURORA_INLCR 0x0040
#define AURORA_IGNCR 0x0080
/* oflag */
#define AURORA_OPOST 0x0001
#define AURORA_ONLCR 0x0004
/* lflag */
#define AURORA_ISIG 0x0001
#define AURORA_ICANON 0x0002
#define AURORA_ECHO 0x0008
#define AURORA_ECHOE 0x0010
#define AURORA_ECHOK 0x0020
#define AURORA_ECHONL 0x0040
#define AURORA_NOFLSH 0x0080
#define AURORA_IEXTEN 0x8000
/* cc indexes */
#define AURORA_VINTR 0
#define AURORA_VQUIT 1
#define AURORA_VERASE 2
#define AURORA_VKILL 3
#define AURORA_VEOF 4
#define AURORA_VTIME 5
#define AURORA_VMIN 6
#define AURORA_VSUSP 10

struct aurora_winsize {
    uint16_t rows, cols, xpixel, ypixel;
};

#define AURORA_SOCK_TCP 1u
#define AURORA_SOCK_UDP 2u

struct aurora_sockaddr {
    uint32_t ipv4_be;
    uint16_t port;
    uint16_t reserved;
};

struct aurora_netinfo {
    uint8_t up, configured, reserved[2];
    uint8_t mac[6];
    uint16_t reserved2;
    uint32_t ip, netmask, gateway, dns; /* network byte order */
    uint32_t pad;      /* 1.0b: was implicit padding; zero */
    uint64_t rx_packets, tx_packets;
    uint64_t spare[4]; /* 1.0b: zero; room for 1.x fields */
};

/* 1.5: dual-stack sockets. One address structure for both families: for
 * AURORA_AF_INET the address is the IPv4-mapped IPv6 address
 * ::ffff:a.b.c.d. A socket opened as AURORA_AF_INET6 talks to both
 * families (v4-mapped peers) unless AURORA_SO_V6ONLY is set. */
#define AURORA_AF_INET 2
#define AURORA_AF_INET6 10
struct aurora_sockaddr6 {
    uint16_t family;   /* AURORA_AF_INET or AURORA_AF_INET6 */
    uint16_t port;     /* host byte order */
    uint32_t scope_id; /* interface for link-local addresses (1 = the NIC) */
    uint8_t addr[16];
};
#define AURORA_SOCK_MSG_PEEK 0x2
#define AURORA_SOCK_MSG_DONTWAIT 0x40 /* 1.5 socket calls (the 0.7 local-socket AURORA_MSG_DONTWAIT is a different value) */
#define AURORA_SOCK_MSG_NOSIGNAL 0x4000
/* SYS_SOCKOPT ops: AURORA_SO_GET(x) reads, AURORA_SO_SET(x) writes. */
#define AURORA_SO_GET(x) ((x) & 0xFF)
#define AURORA_SO_SET(x) (((x) & 0xFF) | 0x100)
#define AURORA_SO_ERROR 1      /* pending error (-errno or 0), cleared by reading */
#define AURORA_SO_V6ONLY 2
#define AURORA_SO_NODELAY 3    /* accepted; segments are sent as soon as the window allows */
#define AURORA_SO_RCVBUF 4
#define AURORA_SO_SNDBUF 5
#define AURORA_SO_REUSEADDR 6
#define AURORA_SO_KEEPALIVE 7  /* accepted, no keep-alive probes are sent */
#define AURORA_SO_TYPE 8
#define AURORA_SO_TCPINFO 9    /* get: the address of a struct aurora_tcpinfo (value = pointer) */
#define AURORA_SO_NREAD 10     /* bytes ready to read (FIONREAD) */

struct aurora_tcpinfo {
    uint32_t state, mss, snd_wscale, rcv_wscale;
    uint32_t sack_ok, cwnd, ssthresh, srtt_ms, rttvar_ms, rto_ms;
    uint64_t retransmits, fast_retransmits, timeouts, sacked_retransmits, ooo_segments, bytes_acked, bytes_received;
    uint32_t snd_wnd, rcv_wnd;
    uint64_t spare[4]; /* 1.0b: zero; room for 1.x fields */
};

struct aurora_resolve {
    uint64_t timeout_ms;            /* 0: 3000 */
    struct aurora_sockaddr6 server; /* family 0: the configured server */
    uint64_t spare[2];              /* 1.0b: must be zero (EINVAL otherwise) */
};

struct aurora_netinfo6 {
    uint8_t ipv6_up;          /* a link-local address passed DAD */
    uint8_t naddr;
    uint8_t has_router, ndns;
    uint32_t mtu;
    struct {
        uint8_t addr[16];
        uint8_t prefix_len, flags; /* flags: 1 link-local, 2 SLAAC (EUI-64), 4 temporary (RFC 8981), 8 tentative */
        uint16_t reserved;
        uint32_t valid_s, preferred_s;
    } addr[6];
    uint8_t router[16];
    uint8_t dns[2][16];
    uint64_t rx6, tx6, ns_sent, na_sent, ra_received, dad_failures;
    /* fragment reassembly (IPv4 and IPv6) */
    uint64_t frags, reassembled, frag_overlaps, frag_duplicates, frag_poisoned, frag_too_big, frag_bad, frag_timeouts,
        frag_evicted;
    uint64_t tcp_listen_drops, tcp_syn_received;
    uint64_t spare[4]; /* 1.0b: zero; room for 1.x fields */
};

/* SYS_PF: a stateful packet filter (pf.conf syntax in docs/networking.md). */
#define AURORA_PF_LOAD 1        /* (const struct aurora_pf_rule *rules, n | AURORA_PF_DEFAULT_BLOCK) */
#define AURORA_PF_ENABLE 2      /* (0, 1 enable / 0 disable) */
#define AURORA_PF_STATUS 3      /* (struct aurora_pf_status *) */
#define AURORA_PF_GET_RULES 4   /* (struct aurora_pf_rule *, cap) -> count */
#define AURORA_PF_GET_STATES 5  /* (struct aurora_pf_stateinfo *, cap) -> count */
#define AURORA_PF_FLUSH 6       /* flush the state table */
#define AURORA_PF_DEFAULT_BLOCK (1ull << 32)
struct aurora_pf_rule {
    uint8_t action;      /* 0 pass, 1 block */
    uint8_t dir;         /* 0 any, 1 in, 2 out */
    uint8_t af;          /* 0 any, 4, 6 */
    uint8_t proto;       /* 0 any, else the IP protocol number */
    uint8_t quick, keep_state, src_len, dst_len; /* prefix lengths in the 128-bit (mapped) space; 0 = any */
    uint8_t src[16], dst[16];
    uint16_t sport_lo, sport_hi, dport_lo, dport_hi; /* 0..0 = any */
    uint32_t spare[2]; /* 1.0b: must be zero (EINVAL otherwise) */
};
struct aurora_pf_status {
    uint8_t enabled, default_block;
    uint16_t nrules;
    uint32_t nstates;
    uint64_t passed, blocked, state_hits, states_created, implicit_passes, state_table_full;
    uint64_t spare[4]; /* 1.0b: zero; room for 1.x fields */
};
struct aurora_pf_stateinfo {
    uint8_t proto, af, dir, reserved;
    uint16_t lport, rport;
    uint8_t laddr[16], raddr[16];
    uint64_t packets;
    uint32_t expires_ms, reserved2;
};

struct aurora_sysinfo {
    uint64_t uptime_ms;
    uint64_t total_pages, free_pages;
    uint32_t procs, threads;
    uint32_t cpus;
    uint32_t abi_version; /* 1.0b: AURORA_ABI_VERSION (was reserved) */
    uint64_t spare[4]; /* 1.0b: zero; room for 1.x fields */
};

struct aurora_klog {
    uint64_t heap_used, heap_allocs, heap_mapped;
    uint64_t input_events;
    uint32_t display_owned, display_generation;
    /* storage (the 0.3 VFS counters) */
    uint64_t vfs_generation, pfs_commits, pfs_blocks_written;
    uint32_t ram_bytes, ram_nodes, open_files;
    uint32_t pfs_used_blocks, pfs_total_blocks, pfs_corrupt_files;
    int32_t pfs_last_error;
    uint8_t home_persistent;
    uint8_t firmware; /* 1 BIOS, 2 UEFI (x86-64), 3 UEFI (32-bit) */
    uint16_t reserved;
    uint64_t heap_peak, heap_limit;
    uint64_t usable_pages;
    uint32_t kbd_dropped, mouse_dropped;
    uint32_t sockets;
    uint32_t kernel_table_pages; /* page-table pages of the kernel half (was reserved) */
    uint64_t spare[4]; /* 1.0b: zero; room for 1.x fields */
};

#define AURORA_MAX_CPUS 16
struct aurora_cpus {
    uint32_t n, online;
    uint64_t bkl_contended;
    uint32_t lockdep_classes, lockdep_violations, lockdep_long_holds, reserved;
    struct {
        uint32_t index, apic_id, online, reserved;
        uint64_t ticks, user_ticks, idle_ticks, kernel_ticks, switches, ipis, tlb_shootdowns;
    } cpu[AURORA_MAX_CPUS];
    uint64_t spare[4]; /* 1.0b: zero; room for 1.x fields */
};

#define AURORA_MAX_PROCS 64
struct aurora_procs {
    uint32_t n, reserved;
    uint64_t context_switches;
    char kernel_tasks[160];
    struct {
        int32_t pid, ppid;
        uint32_t uid, nthreads, state; /* 1 running, 2 zombie */
        uint32_t reserved;
        uint64_t cpu_ms, mem_kib, syscalls;
        char name[32];
        char args[96];
    } p[AURORA_MAX_PROCS];
    uint64_t spare[4]; /* 1.0b: zero; room for 1.x fields */
};

#define AURORA_TESTOP_TLB 1 /* arg: 1 shootdown, 0 control run; out: int32[6] */

struct aurora_utsname {
    char sysname[32], nodename[32], release[32], version[64], machine[32];
};

/* ---- 0.7: local message sockets ------------------------------------------
 * Message-preserving (SOCK_SEQPACKET-like) and connection-oriented. A
 * message carries up to AURORA_MSG_MAX bytes and up to AURORA_MSG_FDS
 * descriptors; received descriptors are installed in the receiver (fds is
 * then an array of nfds int32 that recvmsg fills). A message longer than
 * the receive buffer is truncated (flags gets AURORA_MSG_TRUNC); extra
 * descriptors are closed. Names live in a kernel namespace, not the VFS. */
#define AURORA_MSG_MAX 65536u
#define AURORA_MSG_FDS 8u
#define AURORA_LOCAL_NAME_MAX 63u
#define AURORA_MSG_TRUNC 1u
#define AURORA_MSG_DONTWAIT 2u
struct aurora_msg {
    uint64_t buf;  /* bytes */
    uint64_t len;
    uint64_t fds;  /* int32 array */
    uint32_t nfds; /* in: descriptors to send / room for received ones; out: received */
    uint32_t flags;
    uint64_t spare[2]; /* 1.0b: must be zero (EINVAL otherwise) */
};

/* ---- 0.7: devices ---------------------------------------------------------
 * /dev/display (one opener at a time): the display server attaches a
 * shared-memory XRGB8888 backbuffer and presents damaged rectangles; the
 * kernel converts to the scan-out format. Mode setting through the Bochs
 * display adapter (QEMU -vga std) when present. */
#define AURORA_DISP_INFO 0x4401        /* struct aurora_display_info * */
#define AURORA_DISP_SET_MODE 0x4402    /* struct aurora_display_mode * */
#define AURORA_DISP_ATTACH 0x4403      /* struct aurora_display_attach * */
#define AURORA_DISP_PRESENT 0x4404     /* struct aurora_display_present * */
#define AURORA_DISP_MODES 16
struct aurora_display_mode {
    uint32_t width, height;
};
struct aurora_display_info {
    uint32_t width, height;    /* current mode */
    uint32_t can_set_mode;     /* 1 when SET_MODE works */
    uint32_t nmodes;
    uint32_t generation;       /* increments on every mode change */
    uint32_t reserved;
    struct aurora_display_mode modes[AURORA_DISP_MODES];
    uint64_t spare[4]; /* 1.0b: zero; room for 1.x fields */
};
struct aurora_display_attach {
    int32_t fd;                /* shared-memory object, or -1 to detach */
    uint32_t width, height, stride; /* stride in pixels */
    uint32_t spare[4];         /* 1.0b: must be zero (EINVAL otherwise) */
};
#define AURORA_DISP_RECTS 32
struct aurora_display_rect {
    int32_t x, y, w, h;
};
struct aurora_display_present {
    uint32_t n;
    uint32_t reserved;
    struct aurora_display_rect r[AURORA_DISP_RECTS];
};

/* 1.6: multiple displays (virtio-gpu scan-outs). The screen the server
 * attaches is the bounding box of the outputs, arranged left to right;
 * PRESENT sends each damaged rectangle to every output it touches. */
#define AURORA_DISP_OUTPUTS 0x4405     /* struct aurora_display_outputs * */
#define AURORA_DISP_MAX_OUTPUTS 4
struct aurora_display_outputs {
    uint32_t n;
    uint32_t driver;           /* 0 boot framebuffer, 1 virtio-gpu */
    struct {
        int32_t x, y, w, h;    /* in screen coordinates */
        uint32_t enabled;      /* the host reports a connected display */
        uint32_t reserved;
    } out[AURORA_DISP_MAX_OUTPUTS];
    uint64_t spare[4]; /* 1.0b: zero; room for 1.x fields */
};

/* /dev/input (one opener at a time): fixed-size records. Keys carry PS/2
 * scan code set 1 values (0xE0-prefixed codes as 0x100 | code); layouts
 * live in user space (keymap files). */
#define AURORA_INPUT_KEY 1
#define AURORA_INPUT_MOUSE 2
#define AURORA_INPUT_PRESSED 1u
struct aurora_input_event {
    uint8_t type;
    uint8_t flags;      /* AURORA_INPUT_PRESSED for keys */
    uint16_t code;      /* key: scan code */
    int16_t dx, dy;     /* mouse: screen-oriented deltas */
    int8_t wheel;       /* mouse: + = away from the user (scroll up) */
    uint8_t buttons;    /* mouse: bit0 left, bit1 right, bit2 middle */
    uint16_t reserved;
    uint32_t time_ms;
};
#define AURORA_INPUT_SET_LEDS 0x4901   /* (uint32 bits): 1 scroll, 2 num, 4 caps */
#define AURORA_INPUT_HAS_WHEEL 0x4902  /* -> 0 or 1 */
/* OSK: key records from a physical keyboard (PS/2, USB HID, and the boot
 * passphrase prompt) since boot, saturated at 0x7FFFFFFF. The display
 * server shows the on-screen keyboard while this is 0. */
#define AURORA_INPUT_KEYS_SEEN 0x4903  /* -> count */

/* 2.1 (D-2.1-2): /dev/inputinject (root only). A user-space input driver
 * (the Bluetooth host stack) writes whole struct aurora_input_event
 * records; they join the USB HID records on /dev/input. read() returns one
 * byte, the keyboard LED bits (as AURORA_INPUT_SET_LEDS), whenever the
 * display server changed them since the last read (poll: POLLIN). */
#define AURORA_INJECT_STATS 0x4911     /* struct aurora_inject_stats * */
struct aurora_inject_stats {
    uint64_t events, rejected;
    uint32_t leds, writers;
};

/* 2.1a (D-2.1-1): /dev/usbraw<N> (root only, one opener): a USB interface
 * claimed by the kernel's "raw interface" driver and handed to a user-space
 * driver (the Bluetooth HCI transport). Bound today: Bluetooth HCI
 * interfaces (class E0/01/01) and the MediaTek 0e8d:0608 adapter.
 *   read():  one record per completed IN transfer: struct aurora_usbraw_rec
 *            then rec.len bytes (interrupt IN = HCI events, bulk IN = ACL
 *            data). Short transfers keep their boundaries; HCI packets are
 *            reassembled in user space by their headers.
 *   write(): one record (header + data) per call: a bulk (or interrupt)
 *            OUT transfer on endpoint rec.ep.
 *   ioctl:   INFO, CONTROL (a control transfer on endpoint 0), RESET (reset
 *            the device's port and enumerate it again), STATS.
 * After the device is unplugged or reset by someone else every call
 * returns -ENODEV until the node is opened again. 2.0c's driver framework
 * replaces this node. */
#define AURORA_USBRAW_INFO 0x5501      /* struct aurora_usbraw_info * */
#define AURORA_USBRAW_CONTROL 0x5502   /* struct aurora_usbraw_control * */
#define AURORA_USBRAW_RESET 0x5503     /* 0 */
#define AURORA_USBRAW_MAX_DATA 4096
struct aurora_usbraw_rec {
    uint8_t ep;      /* endpoint address (bit 7 = IN) */
    uint8_t status;  /* 0 = ok */
    uint16_t len;    /* bytes that follow */
};
struct aurora_usbraw_info {
    uint16_t vendor, product;
    uint8_t cls, sub, proto, iface;
    uint8_t speed;              /* 1 full, 2 low, 3 high, 4 super */
    uint8_t ep_intr_in, ep_bulk_in, ep_bulk_out;
    uint16_t mps_intr_in, mps_bulk_in, mps_bulk_out;
    uint16_t reserved;
    uint32_t generation;        /* changes on every (re)binding */
    uint64_t in_records, in_bytes, out_records, out_bytes, ctl_requests, errors, held, resets;
    char name[48];
};
struct aurora_usbraw_control {
    uint8_t reqtype, request;
    uint16_t value, index, length;
    uint32_t timeout_ms;        /* 0 = 2000 */
    uint32_t reserved0;         /* must be 0 (was implicit padding) */
    uint64_t data;              /* user buffer of `length` bytes */
    int32_t actual;             /* out: bytes transferred */
    uint32_t reserved;
};

/* /dev/ptmx: opening it creates a pseudo-terminal whose master is the
 * returned descriptor (read: program output; write: keyboard input through
 * the line discipline). */
#define AURORA_TIOCOPENSLAVE 0x5480    /* -> new descriptor for the slave side */
#define AURORA_TIOCTAKEUNREAD 0x5481   /* (struct aurora_buf *) -> bytes: unread input */
struct aurora_buf {
    uint64_t ptr, len;
};

/* Initial process stack (System V style), from low to high addresses:
 *   argc, argv[0..argc-1], NULL, envp[...], NULL, auxv pairs, AT_NULL,
 *   then the strings. RSP points at argc and is 16-byte aligned. */
#define AURORA_AT_NULL 0
#define AURORA_AT_PHDR 3
#define AURORA_AT_PHENT 4
#define AURORA_AT_PHNUM 5
#define AURORA_AT_PAGESZ 6
#define AURORA_AT_ENTRY 9
#define AURORA_AT_UID 11
#define AURORA_AT_GID 13
#define AURORA_AT_RANDOM 25
/* 1.0b: AURORA_ABI_VERSION of the running kernel (an Aurora number, not
 * one of System V's) */
#define AURORA_AT_ABI_VERSION 64

/* ---- 0.8: hardware device nodes ------------------------------------------ */
/* /dev/disk/<name> (root only): raw sectors at byte offsets that are
 * multiples of 512. */
#define AURORA_BLK_GETINFO 0x4201 /* (struct aurora_blkinfo *) */
#define AURORA_BLK_FLUSH 0x4202
#define AURORA_BLK_RESCAN 0x4203  /* re-read the partition table */
struct aurora_blkinfo {
    char name[16];
    char model[48];
    uint64_t sectors;     /* 512-byte sectors */
    uint32_t sector_size; /* always 512 */
    uint32_t flags;       /* 1 read-only, 2 removable, 4 partition, 8 boot medium */
    char parent[16];      /* partitions: the whole disk */
    uint64_t first_lba;   /* partitions: start on the parent */
    uint8_t type_guid[16];
    uint8_t part_guid[16];
    uint64_t spare[4]; /* 1.0b: zero; room for 1.x fields */
};
/* /dev/audio: signed 16-bit little-endian stereo PCM at 48 kHz. Writes
 * block while the device buffer is full. */
#define AURORA_AUDIO_GETINFO 0x4101 /* (struct aurora_audioinfo *) */
#define AURORA_AUDIO_DRAIN 0x4102   /* wait until everything written has played */
struct aurora_audioinfo {
    uint32_t rate, channels, bits;
    uint32_t buffer_bytes;
    uint64_t written, played;   /* bytes */
    uint64_t underruns, interrupts;
    char codec[48];
    uint64_t spare[4]; /* 1.0b: zero; room for 1.x fields */
};

/* 1.8 tracing. Records come from static tracepoints into one lock-free
 * ring per CPU; a full ring drops the new record and counts it. */
enum aurora_trace_type {
    AURORA_TR_SCHED_SWITCH = 1, /* a = prev tid | next tid << 32, b = next name (8 chars), pid = next pid */
    AURORA_TR_SCHED_WAKE = 2,   /* a = woken tid */
    AURORA_TR_SYS_ENTER = 3,    /* a = syscall number */
    AURORA_TR_SYS_EXIT = 4,     /* a = syscall number, b = result */
    AURORA_TR_IRQ_ENTER = 5,    /* a = vector */
    AURORA_TR_IRQ_EXIT = 6,     /* a = vector */
    AURORA_TR_PAGE_FAULT = 7,   /* a = address, b = rip */
    AURORA_TR_BLOCK_IO = 8,     /* a = lba, b = sectors | (write << 63) */
    AURORA_TR_NET_RX = 9,       /* a = frame length */
    AURORA_TR_NET_TX = 10,      /* a = frame length */
    AURORA_TR_USER_MARK = 11,   /* a = id, b = arg (SYS_TRACE_MARK) */
    AURORA_TR_BENCH = 12,       /* AURORA_TRACE_BENCH only */
};
/* Categories (bits of the enable mask) */
#define AURORA_TRC_SCHED 0x01u
#define AURORA_TRC_SYSCALL 0x02u
#define AURORA_TRC_IRQ 0x04u
#define AURORA_TRC_FAULT 0x08u
#define AURORA_TRC_BLOCK 0x10u
#define AURORA_TRC_NET 0x20u
#define AURORA_TRC_USER 0x40u
#define AURORA_TRC_TEST 0x80u
#define AURORA_TRC_ALL 0xFFu
/* Marks of the display server (SYS_TRACE_MARK ids) */
#define AURORA_MARK_FRAME_BEGIN 1
#define AURORA_MARK_FRAME_END 2

struct aurora_trace_rec {
    uint64_t tsc;   /* TSC at the event (see aurora_trace_stats.tsc_hz) */
    uint16_t type;  /* AURORA_TR_* */
    uint8_t cpu;
    uint8_t flags;
    uint32_t pid;   /* process of the current task (0 = kernel task) */
    uint64_t a, b;
};
/* SYS_TRACE ops */
#define AURORA_TRACE_START 1  /* arg = category mask; clears the rings and counters */
#define AURORA_TRACE_STOP 2
#define AURORA_TRACE_READ 3   /* arg = cpu; buf/len: records (consumed) -> bytes */
#define AURORA_TRACE_STATS 4  /* buf = struct aurora_trace_stats */
#define AURORA_TRACE_BENCH 5  /* arg = iterations; buf = struct aurora_trace_bench */
struct aurora_trace_stats {
    uint32_t enabled_mask, ncpus;
    uint32_t ring_records; /* capacity per CPU */
    uint32_t pad;
    uint64_t tsc_hz;
    uint64_t written[16], lost[16], read[16];
    uint64_t spare[4]; /* 1.0b: zero; room for 1.x fields */
};
/* Tasks without a process (kernel tasks, idle) have tid 0x10000 + task id. */
#define AURORA_TRACE_KTID 0x10000u
struct aurora_trace_bench {
    uint64_t iterations;         /* empty and disabled loops */
    uint64_t iterations_enabled; /* enabled loop (bounded by the ring size) */
    uint64_t cycles_empty;    /* loop without a tracepoint */
    uint64_t cycles_disabled; /* the same loop with a disabled tracepoint */
    uint64_t cycles_enabled;  /* the same loop with an enabled tracepoint */
    uint64_t spare[4]; /* 1.0b: zero; room for 1.x fields */
};

/* 1.8 sampling profiler (D-1.8-2): NMIs from an HPET comparator routed
 * through the IOAPIC with NMI delivery to every CPU. */
struct aurora_prof_sample {
    uint64_t rip;
    uint64_t load_bias; /* user samples: the program's load bias (0 without PIE) */
    uint32_t pid;       /* 0 = kernel task */
    uint8_t cpu, user, idle, pad;
    char comm[16];      /* process name, "" for kernel tasks */
};
#define AURORA_PROF_START 1 /* arg = rate in Hz (0 = 1000); clears the buffers */
#define AURORA_PROF_STOP 2
#define AURORA_PROF_READ 3  /* arg = cpu; buf/len: samples (consumed) -> bytes */
#define AURORA_PROF_STATS 4 /* buf = struct aurora_prof_stats */
struct aurora_prof_stats {
    uint32_t running, rate_hz;
    uint32_t source;      /* 0 none, 1 HPET comparator -> IOAPIC NMI */
    uint32_t pmu_version; /* CPUID 0xA EAX[7:0] (0 = no architectural PMU) */
    uint32_t hpet_pin, pad;
    uint64_t nmis[16], samples[16], lost[16];
    uint64_t spare[4]; /* 1.0b: zero; room for 1.x fields */
};

/* 1.4: power status (SYS_POWER_STATUS). Values a machine does not have
 * are reported with the matching have_* flag clear. */
#define AURORA_POWER_RESTART 1
#define AURORA_POWER_OFF 2
#define AURORA_POWER_SUSPEND 3
#define AURORA_BAT_CHARGING 2u
#define AURORA_BAT_DISCHARGING 1u
#define AURORA_BAT_CRITICAL 4u
struct aurora_power_status {
    uint32_t version;          /* 1 */
    uint32_t have_battery;     /* batteries found in the ACPI namespace */
    int32_t battery_percent;   /* first present battery, -1 unknown */
    uint32_t battery_state;    /* AURORA_BAT_* */
    uint32_t battery_present;
    uint32_t battery_rate, battery_remaining, battery_full, battery_design, battery_voltage;
    uint32_t battery_unit;     /* 0 mWh, 1 mAh */
    uint32_t have_ac, ac_online;
    uint32_t have_lid, lid_open;
    uint32_t have_backlight;
    int32_t brightness;        /* 0-100, -1 unknown */
    uint32_t s3_supported;     /* \_S3 present and the kernel can suspend */
    uint32_t suspend_count;    /* completed suspend/resume cycles since boot */
    uint32_t suspend_failures;
    uint32_t idle_method;      /* 0 hlt, 1 mwait */
    uint32_t pstates;          /* frequency-scaling states known (0 = none) */
    uint64_t event_seq;        /* sequence number of the last /dev/power event */
    char battery_model[24];
    uint64_t spare[4]; /* 1.0b: zero; room for 1.x fields */
};

/* User address space layout */
#define AURORA_USER_BASE 0x0000000000400000ull   /* lowest loadable address */
#define AURORA_USER_LIMIT 0x0000700000000000ull  /* exclusive upper bound for segments */
#define AURORA_MMAP_BASE 0x0000100000000000ull   /* mmap search starts here */
#define AURORA_USER_STACK_TOP 0x00007fffffff0000ull
#define AURORA_USER_STACK_SIZE (8u * 1024u * 1024u) /* reserved; pages appear on first touch */
#define AURORA_ARG_MAX (128u * 1024u)               /* argv + envp strings */

/* ---- 0.9: hardening ------------------------------------------------------- */

/* ASLR (0.9b): position-independent executables (ET_DYN, linked at 0) are
 * loaded at a random page-aligned base in [AURORA_PIE_BASE_MIN,
 * AURORA_PIE_BASE_MIN + AURORA_PIE_SPAN); AT_BASE carries the load bias.
 * The stack top, the heap start and the mmap search base are randomized
 * per exec. */
#define AURORA_AT_BASE 7
#define AURORA_PIE_BASE_MIN 0x0000001000000000ull /* 64 GiB; images and the heap stay below AURORA_MMAP_BASE */
#define AURORA_PIE_SPAN (1ull << 40)           /* 28 bits of page entropy */
#define AURORA_STACK_RAND_SPAN (1ull << 34)    /* stack top moves down by up to 16 GiB */
#define AURORA_MMAP_RAND_SPAN (1ull << 42)     /* mmap base moves up by up to 4 TiB */
#define AURORA_BRK_RAND_SPAN (1ull << 30)      /* heap starts up to 1 GiB above the image */

/* W^X (0.9b): PROT_WRITE|PROT_EXEC is refused with EACCES. MAP_JIT is the
 * reserved opt-in for a future JIT; it is not implemented and is refused
 * with ENOTSUP so programs cannot come to depend on writable code. */
#define AURORA_MAP_JIT 0x800

/* getrandom (0.9f): SYS_GETRANDOM and SYS_GETRANDOM_EX(flags = 0) block
 * until the kernel CSPRNG has been seeded with 256 bits of estimated
 * entropy, and never afterwards. */
#define AURORA_GRND_NONBLOCK 1  /* -EAGAIN instead of blocking */
#define AURORA_GRND_RANDOM 2    /* same pool; accepted for compatibility */

/* Coverage (0.9d, fuzz builds): per-thread program counters of the kernel
 * code a thread runs inside system calls. */
#define AURORA_KCOV_ENABLE 1    /* (arg = capacity in PCs, <= 65536): reset and start */
#define AURORA_KCOV_DISABLE 2
#define AURORA_KCOV_READ 3      /* (arg = max PCs, out = uint64 pcs[]) -> PCs copied */
#define AURORA_KCOV_AVAILABLE 4 /* -> 1 in coverage builds, 0 otherwise */

/* Resource limits (0.9h). AURORA_RLIM_INFINITY = no limit. */
#define AURORA_RLIMIT_AS 0      /* resident user memory of the process, bytes */
#define AURORA_RLIMIT_NOFILE 1  /* descriptors */
#define AURORA_RLIMIT_NPROC 2   /* processes of the same real uid */
#define AURORA_RLIMIT_COUNT 3
#define AURORA_RLIM_INFINITY (~0ull)
struct aurora_rlimit {
    uint64_t cur, max;
};

/* SYS_HARDEN operations. STATUS is available in every build; the self-test
 * and diagnostic operations exist in test builds only (root). */
#define AURORA_HARDEN_STATUS 0        /* (out = struct aurora_harden_status) */
#define AURORA_HARDEN_SELFTEST 1      /* (arg = AURORA_HT_*, out = struct aurora_harden_result) */
#define AURORA_HARDEN_RANDOM_UNSEED 2 /* forget the seed; hardware sources off (tests) */
#define AURORA_HARDEN_WLOG_MARK 3     /* (arg = const char *text, NUL-terminated): write-log mark */
#define AURORA_HARDEN_OOM_STATS 4     /* (out = struct aurora_oom_stats) */
#define AURORA_HARDEN_UBSAN_COUNT 5   /* -> UBSan reports since boot */

enum aurora_harden_test {
    AURORA_HT_NX_DATA = 1,      /* kernel executes a data (.data) byte */
    AURORA_HT_NX_STACK = 2,     /* kernel executes a stack byte */
    AURORA_HT_NX_HEAP = 3,      /* kernel executes a heap byte */
    AURORA_HT_TEXT_WRITE = 4,   /* kernel writes its own .text */
    AURORA_HT_RODATA_WRITE = 5, /* kernel writes its .rodata */
    AURORA_HT_SMAP_READ = 6,    /* kernel reads user memory (arg2 = user address) directly */
    AURORA_HT_SMAP_WRITE = 7,   /* kernel writes user memory directly */
    AURORA_HT_SMEP = 8,         /* kernel jumps to user code (arg2 = user address) */
    AURORA_HT_STACK_OVERFLOW = 9, /* kernel stack overflow into its guard page */
    AURORA_HT_GUARDS = 10,      /* every kernel and IST stack has an unmapped guard page */
    AURORA_HT_CANARY = 11,      /* stack buffer overflow caught by the stack protector */
    AURORA_HT_HEAP_OVERFLOW = 12, /* write past a kmalloc block (redzone) */
    AURORA_HT_HEAP_UAF = 13,    /* write to a freed block (poison check in quarantine) */
    AURORA_HT_DOUBLE_FREE = 14,
    AURORA_HT_UBSAN = 15,       /* shift out of bounds reported by the UBSan runtime */
    AURORA_HT_COUNT = 16,
};

struct aurora_harden_result {
    int32_t caught;      /* 1: the expected fault or report happened */
    int32_t kind;        /* AURORA_HF_*: what caught it */
    uint64_t vector, error_code, cr2, rip; /* CPU fault details (kind = CPU) */
    uint64_t arg2;       /* in: SMAP/SMEP user address */
    char detail[96];
    uint64_t spare[4]; /* 1.0b: zero; room for 1.x fields */
};
#define AURORA_HF_NONE 0
#define AURORA_HF_CPU 1         /* a CPU exception */
#define AURORA_HF_CANARY 2      /* __stack_chk_fail */
#define AURORA_HF_HEAP 3        /* heap debug check */
#define AURORA_HF_UBSAN 4

struct aurora_harden_status {
    uint32_t nx, smep, smap, umip, wp, stack_protector, ist_guards;
    uint32_t heap_debug, ubsan, kcov;
    uint32_t aslr, pie_programs;
    uint32_t random_seeded;
    uint32_t random_sources; /* bit 0 RDSEED, 1 RDRAND, 2 jitter, 3 interrupts, 4 virtio-rng */
    uint64_t random_seeded_ms, random_entropy_bits, random_reseeds;
    uint64_t getrandom_blocked; /* calls that had to wait for the seed */
    char meltdown[40];
    char cpu_vendor[16];
    uint64_t spare[4]; /* 1.0b: zero; room for 1.x fields */
};

struct aurora_oom_stats {
    uint64_t kills, last_pid, last_pages;
    char last_name[32];
    uint64_t spare[4]; /* 1.0b: zero; room for 1.x fields */
};


/* ---- 1.7 storage ------------------------------------------------------------------- */
/* SYS_MEDIA ops */
#define AURORA_MEDIA_LIST 0   /* buf = struct aurora_media[len] -> count */
#define AURORA_MEDIA_EJECT 1  /* arg = const char *name (as under /media) -> 0, EBUSY (a file is open) */
#define AURORA_MEDIA_MOUNT 2  /* arg = const char *device ("usb0p1"); root -> 0 */
struct aurora_media {
    char name[64];   /* mounted at /media/<name> */
    char dev[16];    /* block device */
    char type[8];    /* fat32, exfat, ext2 */
    char label[64];  /* volume label (UTF-8) */
    uint32_t flags;  /* AURORA_MEDIA_RO */
    uint32_t files, dirs, skipped; /* skipped: entries Aurora cannot show (names, limits) */
    uint64_t spare[2]; /* 1.0b: zero; room for 1.x fields */
};
#define AURORA_MEDIA_RO 1u
/* SYS_SNAPSHOT ops */
#define AURORA_SNAP_CREATE 0  /* name; root */
#define AURORA_SNAP_DELETE 1  /* name; root */
#define AURORA_SNAP_LIST 2    /* name unused, arg = struct aurora_snapshot *, len = count -> count */
#define AURORA_SNAP_MOUNT 3   /* name -> read-only at /snapshots/<name>; root */
#define AURORA_SNAP_UNMOUNT 4 /* name; root */
#define AURORA_SNAP_RESTORE 5 /* name, arg = const char *path below /home; root */
struct aurora_snapshot {
    char name[32];
    uint64_t generation;
    int64_t time;     /* seconds since 1970 */
    uint32_t files;
    uint32_t flags;   /* AURORA_SNAP_MOUNTED, AURORA_SNAP_DAMAGED */
    uint64_t spare[2]; /* 1.0b: zero; room for 1.x fields */
};
#define AURORA_SNAP_MOUNTED 1u
#define AURORA_SNAP_DAMAGED 2u
/* SYS_QUOTA ops */
#define AURORA_QUOTA_GET 0    /* uid (own, or any for root), arg = struct aurora_quota * */
#define AURORA_QUOTA_SET 1    /* uid, arg = limit in bytes (0 removes); root */
struct aurora_quota {
    uint64_t limit;   /* bytes; 0 = none */
    uint64_t used;    /* bytes of file data, in whole 4 KiB blocks */
    uint32_t has_limit;
    uint32_t pad;
    uint64_t spare[2]; /* 1.0b: zero; room for 1.x fields */
};

/* ---- 1.3 accounts, elevation, sandboxing, audit ---------------------------------- */
/* SYS_AUTH ops. Every attempt is rate limited per key (the account for
 * LOGIN, the caller's uid for SU/SUDO): after a failure the next attempt
 * is refused with EAGAIN for 1, 2, 4 ... 32 s. Every failure, refusal and
 * success is written to the audit log. Refused inside a sandbox. */
#define AURORA_AUTH_LOGIN 0   /* root only: checks user/password, fills out; credentials unchanged */
#define AURORA_AUTH_SU 1      /* the caller becomes `user` (its password; none needed for root) */
#define AURORA_AUTH_SUDO 2    /* the caller becomes root with its own password; admins only (user unused) */
struct aurora_account {
    char name[32];
    uint32_t uid, gid;
    uint32_t flags;           /* AURORA_ACCT_ADMIN, AURORA_ACCT_LOCKED */
    uint32_t reserved;
    char home[64];
    uint64_t spare[2]; /* 1.0b: zero; room for 1.x fields */
};
#define AURORA_ACCT_ADMIN 1u
#define AURORA_ACCT_LOCKED 2u /* no password set: cannot log in or be the target of su */
/* SYS_ACCOUNT ops */
#define AURORA_ACCT_LIST 0    /* buf = struct aurora_account[len] -> count (public fields only) */
#define AURORA_ACCT_ADD 1     /* arg = struct aurora_account_req; root -> uid; creates the 0700 home */
#define AURORA_ACCT_PASSWD 2  /* arg = struct aurora_account_req (name, password, old_password); own or root */
#define AURORA_ACCT_DELETE 3  /* arg = const char *name; root (the home directory is kept) */
#define AURORA_ACCT_POLICY 4  /* -> AURORA_POLICY_* bits for the login screen */
struct aurora_account_req {
    char name[32];
    char password[128];       /* NUL-terminated, 1..127 bytes */
    char old_password[128];   /* PASSWD of one's own account */
    uint32_t flags;           /* ADD: AURORA_ACCT_ADMIN */
    uint32_t reserved;
    uint64_t quota;           /* ADD: bytes on /home (0 = none; needs a data disk) */
};
#define AURORA_POLICY_AUTOLOGIN 1u /* test builds without `login` on the command line: root session */
#define AURORA_POLICY_HAVE_USERS 2u /* at least one account other than root can log in */
/* SYS_SANDBOX: a sandboxed process (and everything it starts) reaches only
 * the granted directories (and what is below them), the granted devices,
 * and the network only with AURORA_SB_NET. Descriptors it already holds
 * keep working (capabilities). APPLY on a sandboxed process may only
 * narrow: every grant must lie inside a current one. */
#define AURORA_SB_APPLY 0
#define AURORA_SB_GET 1       /* fills the struct; flags has AURORA_SB_ACTIVE when sandboxed */
#define AURORA_SB_DIRS 8
#define AURORA_SB_DEVS 8
#define AURORA_SB_NET 1u      /* TCP/UDP sockets, name resolution, ping */
#define AURORA_SB_DISPLAY 2u  /* connect to the display server (system.display) */
#define AURORA_SB_IPC 4u      /* other local sockets: listen, connect */
#define AURORA_SB_ACTIVE 0x80000000u
#define AURORA_SB_READ 1u
#define AURORA_SB_WRITE 2u
struct aurora_sandbox {
    uint32_t flags;
    uint32_t ndirs, ndevs;
    uint32_t reserved;
    struct {
        char path[120];       /* absolute, normalised */
        uint32_t access;      /* AURORA_SB_READ | AURORA_SB_WRITE */
        uint32_t reserved;
    } dirs[AURORA_SB_DIRS];
    char devs[AURORA_SB_DEVS][32]; /* device paths, e.g. "/dev/audio" */
};
/* SYS_AUDIT ops. The log is /home/.aurora/audit.log (root, 0600), written
 * only by the kernel; no process can truncate, rename or rewrite it. */
#define AURORA_AUDIT_APPEND 0 /* text, len: a "user" event tagged with the caller's uid and pid */
#define AURORA_AUDIT_STATS 1  /* buf = struct aurora_audit_stats */
struct aurora_audit_stats {
    uint64_t events;          /* written since boot */
    uint64_t failures;        /* events that could not be stored */
    uint64_t seq;             /* sequence number of the last event */
    uint32_t persistent;      /* 1 when /home is on a disk */
    uint32_t reserved;
    uint64_t spare[2];        /* 1.0b: zero; room for 1.x fields */
};

/* ---- 2.0d: asynchronous I/O rings ------------------------------------------
 * A submission queue (SQ) of fixed 64-byte entries and a completion queue
 * (CQ) of 16-byte entries in one region of kernel-owned pages that
 * SYS_AIO_SETUP maps into the calling process (read/write) and names with a
 * ring descriptor. Layout of the region (offsets in struct aurora_aio_params
 * and in the header itself):
 *
 *   0          struct aurora_aio_ring (header, one page)
 *   sqes_off   struct aurora_aio_sqe[sq_entries]
 *   cqes_off   struct aurora_aio_cqe[cq_entries]
 *
 * Ownership of the indexes (free-running 32-bit counters; slot = index &
 * mask): the program writes sq_tail and cq_head, the kernel writes sq_head
 * and cq_tail. Producer: fill the slot, then store the tail with release
 * ordering; consumer: load the tail with acquire ordering, read the slot,
 * then store the head with release ordering. The kernel never trusts a
 * value the program wrote: it keeps its own copies of sq_head, cq_tail and
 * the sizes, copies each SQE once before looking at it, rejects a sq_tail
 * more than sq_entries ahead (SYS_AIO_ENTER fails with EINVAL) and treats a
 * cq_head that makes the CQ look over-full as a full CQ.
 *
 * Every SQE produces exactly one CQE carrying its user_data. Objects are
 * named by descriptor (fd), resolved when the SQE is consumed (2.0b: or by
 * handle value, with the rights the operation needs). Operations that would wait
 * (data not there yet, a timer) are parked in the kernel and make progress
 * whenever a thread of the owning process is inside SYS_AIO_ENTER; there is
 * no kernel worker thread. CONNECT and FSYNC run to completion inside
 * SYS_AIO_ENTER (bounded by their timeout / the disk).
 *
 * Bounds: at most cq_entries operations are in flight per ring (parked plus
 * completed-but-not-yet-in-the-CQ); a CQE that finds the CQ full waits in a
 * kernel backlog of the same size (header flag AURORA_AIO_RING_CQ_OVERFLOW)
 * and is moved in, in order, on the next SYS_AIO_ENTER. With the in-flight
 * limit reached, SYS_AIO_ENTER consumes no more SQEs (EBUSY if it consumed
 * none). CQEs are never dropped.
 *
 * Rings are not inherited: fork, spawn and descriptor passing leave them
 * behind (the child has neither the descriptor nor the mapping), and exec
 * closes them. Closing the last descriptor cancels whatever is parked.
 */
#define AURORA_AIO_MAX_SQ 1024u
#define AURORA_AIO_MAX_CQ 4096u
#define AURORA_AIO_MAX_RINGS 8u      /* per process */
#define AURORA_AIO_OFF_CURRENT (~0ull) /* READ/WRITE: use (and advance) the descriptor's offset */

struct aurora_aio_params {
    uint32_t sq_entries; /* in: power of two, 1..AURORA_AIO_MAX_SQ */
    uint32_t cq_entries; /* in: 0 (= 2 * sq_entries) or a power of two >= sq_entries, <= MAX_CQ; out: actual */
    uint32_t flags;      /* in: AURORA_AIO_SETUP_* */
    uint32_t features;   /* out: AURORA_AIO_FEAT_* */
    uint64_t ring_addr;  /* out: user address of the region */
    uint64_t ring_size;  /* out: bytes */
    uint32_t sqes_off, cqes_off; /* out */
    uint32_t reserved[6];        /* must be 0 */
};
#define AURORA_AIO_SETUP_CLOEXEC 1u /* the descriptor gets FD_CLOEXEC (rings are closed by exec anyway) */
#define AURORA_AIO_FEAT_NOWAIT 1u   /* AURORA_AIO_SQE_NOWAIT is understood */
#define AURORA_AIO_FEAT_BACKLOG 2u  /* CQ overflow goes to an ordered kernel backlog, never dropped */

struct aurora_aio_ring {
    uint32_t sq_head;  /* kernel: next SQE it will consume */
    uint32_t pad0[15];
    uint32_t sq_tail;  /* program: one past the last SQE it published */
    uint32_t pad1[15];
    uint32_t cq_head;  /* program: next CQE it will read */
    uint32_t pad2[15];
    uint32_t cq_tail;  /* kernel: one past the last CQE it posted */
    uint32_t pad3[15];
    /* written by the kernel at setup (informational: the kernel uses its own copies) */
    uint32_t sq_entries, sq_mask, cq_entries, cq_mask;
    uint32_t sqes_off, cqes_off;
    uint32_t flags;       /* kernel: AURORA_AIO_RING_* */
    uint32_t cq_overflow; /* kernel: CQEs that had to wait in the backlog (since setup) */
    uint32_t sq_invalid;  /* kernel: SQEs rejected as malformed (since setup) */
    uint32_t pad4[7];
};
#define AURORA_AIO_RING_CQ_OVERFLOW 1u /* CQEs are waiting in the kernel backlog: reap, then enter */

enum aurora_aio_op {
    AURORA_AIO_OP_NOP = 0,     /* res 0 */
    AURORA_AIO_OP_READ = 1,    /* fd, addr = buffer, len, off (or OFF_CURRENT) -> bytes */
    AURORA_AIO_OP_WRITE = 2,   /* fd, addr, len, off -> bytes */
    AURORA_AIO_OP_FSYNC = 3,   /* fd -> 0 */
    AURORA_AIO_OP_POLL = 4,    /* fd, op_flags = AURORA_POLL* events -> revents (one-shot) */
    AURORA_AIO_OP_SEND = 5,    /* fd (TCP/UDP or local socket), addr, len -> bytes */
    AURORA_AIO_OP_RECV = 6,    /* fd, addr, len -> bytes (0 = peer closed) */
    AURORA_AIO_OP_ACCEPT = 7,  /* fd (listening local socket), op_flags = O_CLOEXEC|O_NONBLOCK -> new fd */
    AURORA_AIO_OP_CONNECT = 8, /* fd (TCP/UDP socket), addr = struct aurora_sockaddr *, off = timeout ms (0 = 5000) */
    AURORA_AIO_OP_TIMEOUT = 9, /* addr = struct aurora_timespec * (relative), off = completion count -> -ETIME or 0 */
    AURORA_AIO_OP_CANCEL = 10, /* addr = user_data of the target, op_flags = CANCEL_ALL -> 0 / count, -ENOENT */
    AURORA_AIO_OP_COUNT = 11,
};
#define AURORA_AIO_SQE_NOWAIT 1u     /* complete with -EAGAIN instead of parking */
#define AURORA_AIO_CANCEL_ALL 1u     /* cancel every parked operation with that user_data; res = count */

struct aurora_aio_sqe {
    uint8_t opcode;      /* AURORA_AIO_OP_* */
    uint8_t flags;       /* AURORA_AIO_SQE_* */
    uint16_t reserved0;  /* must be 0 */
    int32_t fd;          /* descriptor the operation names (2.0b: or a handle) */
    uint64_t off;
    uint64_t addr;
    uint32_t len;
    uint32_t op_flags;
    uint64_t user_data;  /* copied into the CQE */
    uint64_t reserved[3];/* must be 0 */
};

struct aurora_aio_cqe {
    uint64_t user_data;
    int32_t res;         /* result, or -errno */
    uint32_t flags;      /* 0 */
};

/* SYS_AIO_ENTER: consumes up to to_submit published SQEs, makes progress on
 * parked operations, then (if min_complete > 0 and timeout_ns != 0) waits
 * until the CQ holds at least min_complete CQEs, the timeout passes
 * (timeout_ns < 0: none), or a signal arrives. Returns the number of SQEs
 * consumed; if it consumed none: -EINTR (signal), -ETIME (timeout), -EBUSY
 * (in-flight limit reached), or 0. flags must be 0. */

struct aurora_aio_stats {
    uint64_t submitted, completed, cancelled, invalid;
    uint64_t parked_total, retries, overflowed, enters, waits;
    uint32_t parked_now, backlog_now, sq_entries, cq_entries;
    uint32_t rings_open;       /* rings open in the whole system */
    uint32_t ops_parked;       /* operations parked in the whole system */
};

/* ---- 2.0b: capability handles ---------------------------------------------
 * Every kernel object a process reaches (file, directory, pipe, socket,
 * shared-memory or device-memory region, DMA buffer, IRQ, device, ring) is
 * named by an entry of its handle table: the object plus rights bits. The
 * entry has two names: its descriptor number (0..63, POSIX, what 1.x
 * programs use) and a handle value (AURORA_HANDLE_TAG set, a random 22-bit
 * tag that changes every time the slot is reused, then the slot), which
 * every call taking a descriptor accepts. A guessed value, one from another
 * process or one whose slot was closed and reused fails with EBADF.
 *
 * Rights only ever shrink: dup and send take `rights & mask`, reduce clears
 * bits in place, derived handles (device -> MMIO/IRQ/DMA) never get a bit
 * the parent lacks. A call that needs a right the entry lacks fails with
 * EACCES (EBADF where POSIX says so: reading a handle that was opened
 * write-only). uid and mode bits are the policy that decides which rights a
 * new handle starts with (open, accept, device open); after that only
 * rights are checked. */
#define AURORA_HANDLE_TAG 0x40000000
#define AURORA_RIGHT_READ 0x01u      /* read, recv, accept, getdents, IRQ wait */
#define AURORA_RIGHT_WRITE 0x02u     /* write, send, ftruncate, fsync, IRQ acknowledge; PROT_WRITE mappings */
#define AURORA_RIGHT_MAP 0x04u       /* mmap (files, shared memory, device memory, DMA buffers) */
#define AURORA_RIGHT_CONTROL 0x08u   /* ioctl, fcntl(F_SETFL), fchmod, socket options/bind/listen/connect/shutdown, device MMIO/IRQ/DMA */
#define AURORA_RIGHT_DUP 0x10u       /* dup, dup3, fcntl(F_DUPFD), SYS_HANDLE_DUP */
#define AURORA_RIGHT_TRANSFER 0x20u  /* sending over a local socket, inheritance by a spawned child, sandbox grants */
#define AURORA_RIGHTS_ALL 0x3fu

/* SYS_HANDLE_INFO */
#define AURORA_HK_FILE 1
#define AURORA_HK_DIR 2
#define AURORA_HK_PIPE 3
#define AURORA_HK_SOCKET 4     /* TCP/UDP */
#define AURORA_HK_LOCAL 5      /* local message socket (connected or listening) */
#define AURORA_HK_MEMORY 6     /* shared memory, device memory or DMA buffer */
#define AURORA_HK_DEVICE 7
#define AURORA_HK_IRQ 8
#define AURORA_HK_TERMINAL 9   /* pty either side, console */
#define AURORA_HK_DEVNODE 10   /* other /dev nodes */
#define AURORA_HK_RING 11      /* 2.0d I/O ring */
#define AURORA_HINFO_DMA 1u    /* the memory region is a DMA buffer: dma_addr is valid */
#define AURORA_HINFO_MMIO 2u   /* the memory region is device memory */
struct aurora_handle_info {
    int32_t handle;       /* the entry's handle value (canonical name) */
    int32_t fd;           /* its descriptor number */
    uint32_t kind;        /* AURORA_HK_* */
    uint32_t rights;      /* AURORA_RIGHT_* */
    uint32_t flags;       /* AURORA_HINFO_* */
    uint32_t spare0;
    uint64_t size;        /* memory regions: bytes; IRQ: interrupts counted so far */
    uint64_t dma_addr;    /* DMA buffers: the device address */
    uint64_t object;      /* an identifier of the object, equal for every handle to it (system-wide, not an address) */
    uint64_t spare[2];
};

/* SYS_HANDLE_SEND/RECV over a connected local socket (the display-server
 * protocol rides on these). Each sent handle needs AURORA_RIGHT_TRANSFER
 * and travels with rights & rights[i] (no array: unchanged). Received
 * handles are installed close-on-exec with exactly those rights; handles[]
 * gets their handle values and rights[] (if given) their rights. */
#define AURORA_HMSG_MAX 8
struct aurora_hmsg {
    uint64_t buf, len;     /* bytes */
    uint64_t handles;      /* int32 array */
    uint64_t rights;       /* uint32 array or 0 */
    uint32_t nhandles;     /* in: sent / room; out: received */
    uint32_t flags;        /* send: O_NONBLOCK; recv: O_NONBLOCK */
    uint64_t spare[2];     /* must be zero */
};

/* SYS_HANDLE_SANDBOX: applies a sandbox built from handles and leaves the
 * process holding only the granted ones. `sb` gives the flags and device
 * paths (ndirs must be 0); every directory grant is a directory handle
 * (AURORA_HG_DIR) whose rights bound the access (AURORA_RIGHT_READ ->
 * read, AURORA_RIGHT_WRITE -> write). Every other handle is closed unless
 * AURORA_HG_KEEP names it (it keeps its slot, with rights & mask). Narrow
 * only, like AURORA_SB_APPLY (EPERM, audited). */
#define AURORA_HG_KEEP 1u
#define AURORA_HG_DIR 2u
#define AURORA_HG_MAX 32
struct aurora_handle_grant {
    int32_t handle;
    uint32_t rights;       /* mask */
    uint32_t flags;        /* AURORA_HG_* */
    uint32_t reserved;     /* must be zero */
};

/* Device handles (2.0b, for 2.0c user-space drivers). SYS_DEVICE_OPEN
 * names a device the kernel offers for user-space driving ("capstub" is a
 * software test device). Its handle's ioctls (AURORA_RIGHT_CONTROL) are
 * device specific; for capstub: */
#define AURORA_CAPSTUB_FIRE 0x4301      /* raise IRQ 0 `arg` times */
#define AURORA_CAPSTUB_DMA_WRITE 0x4302 /* arg = struct aurora_capstub_dma *: the "device" writes `value` at dma_addr through its DMA domain */
#define AURORA_CAPSTUB_MMIO_READ 0x4303 /* -> the 32-bit register 0 of MMIO region 0 as the device sees it */
struct aurora_capstub_dma {
    uint64_t dma_addr;
    uint32_t value;
    uint32_t spare;
};

/* ---- 2.0c: user-space drivers --------------------------------------------
 * A driver process holds a device handle (SYS_DEVICE_OPEN by root, or
 * passed by the supervisor) and derives MMIO (uncached device memory), IRQ
 * and DMA-buffer handles from it. Deriving any of them, the request ring or
 * port I/O *binds* the device to the calling process: the in-kernel driver
 * stops using it, the device gets a new DMA domain of its own (with the
 * IOMMU on it reaches only that process's DMA buffers and ring), and when
 * the process dies the device is quiesced (bus mastering off), the domain
 * goes and requests in flight wait for the next driver, which they are
 * replayed to where that is safe (block I/O, receive buffers; never a
 * transmitted frame). Devices: "nvme0" (block), "vnet0" (virtio-net), and
 * in test builds "edu0" (QEMU's edu device: raw, no kernel client).
 *
 * IRQ handles: indexes 0..nirq-1 are the device's MSI-X/MSI vectors (an
 * MSI-X vector is masked when it fires until the handle is written: the
 * acknowledge); index nirq is the ring doorbell, raised by the kernel when
 * it posts requests. */
#define AURORA_DRV_RAW 0        /* no kernel client (test devices) */
#define AURORA_DRV_BLK 1        /* block device: READ, WRITE, FLUSH */
#define AURORA_DRV_NET 2        /* network card: SEND, RECV */
#define AURORA_DSTATE_KERNEL 1  /* the in-kernel driver runs it */
#define AURORA_DSTATE_USER 2    /* bound to a driver process */
#define AURORA_DSTATE_WAITING 3 /* its driver died; requests wait for the next one */
#define AURORA_DSTATE_IDLE 4    /* no driver (raw device not bound) */
struct aurora_device_info {
    char name[16];
    uint16_t vendor, device;
    uint8_t bus, dev, fn, class_code;
    uint32_t kind;          /* AURORA_DRV_* */
    uint32_t state;         /* AURORA_DSTATE_* */
    int32_t owner_pid;      /* bound driver, or 0 */
    uint32_t nmmio, nirq;   /* MMIO regions; hardware IRQ vectors (index nirq = doorbell) */
    uint32_t pio_size;      /* bytes of the I/O BAR (0: none) */
    uint32_t irq_mode;      /* 1 MSI-X, 2 MSI, 3 INTx (not forwarded: nirq = 0), 0 none */
    uint32_t remapping;     /* 1: the IOMMU confines this device's DMA */
    uint32_t spare0, spare1; /* spare1: no implicit hole before mmio_size (abi_freeze --holes) */
    uint64_t mmio_size[2];
    uint64_t binds, crashes, replayed, dropped, fallbacks, faults, irqs, requests;
    uint64_t spare[4];
};
struct aurora_pio {
    uint32_t offset;        /* inside the I/O BAR */
    uint32_t width;         /* 1, 2 or 4 */
    uint32_t write;         /* 1: write value */
    uint32_t value;
};
#define AURORA_DCTL_KICK 1        /* completions are posted: the kernel reaps them */
#define AURORA_DCTL_FALLBACK 2    /* (no driver bound) give the device back to the in-kernel driver */
#define AURORA_DCTL_TEST_CRASH 3  /* test builds: arg = n; the ring header asks the driver to crash on its n-th request */
#define AURORA_DCTL_TEST_VICTIM 4 /* test builds, edu0: arg = struct aurora_drv_victim *: a page never granted */

/* The request ring (SYS_DEVICE_RING): one physically contiguous region,
 * mapped into the device's DMA domain, so a driver points the device at a
 * request's data directly (data_dma + off). The kernel produces requests
 * and consumes completions; the driver the other way round (the 2.0d ring
 * design with the roles swapped; completions are struct aurora_aio_cqe:
 * user_data = the request's id, res = 0 / -errno, flags = bytes received).
 * The kernel trusts nothing in the region: it keeps its own indexes and
 * request copies, checks every completion's id and length, and a cpl_tail
 * more than `entries` ahead revokes the driver. */
#define AURORA_DRV_RING_MAGIC 0x31525644u /* "DVR1" */
#define AURORA_DRV_OP_READ 1    /* device -> data[off, off + len): count sectors at lba */
#define AURORA_DRV_OP_WRITE 2   /* data -> device */
#define AURORA_DRV_OP_FLUSH 3
#define AURORA_DRV_OP_SEND 4    /* transmit the frame data[off, off + len) */
#define AURORA_DRV_OP_RECV 5    /* receive buffer data[off, off + len); the completion's flags = frame length */
struct aurora_drv_req {
    uint64_t id;
    uint16_t op;
    uint16_t flags;         /* 0 */
    uint32_t len;
    uint32_t off;           /* in the data area */
    uint32_t count;         /* sectors (512 bytes) */
    uint64_t lba;
};
struct aurora_drv_ring {
    uint32_t magic, version, kind, entries; /* entries: requests = completions = data slots (power of two) */
    uint32_t req_off, cpl_off, data_off, slot_size;
    uint64_t data_dma;      /* device address of byte data_off */
    uint64_t size;          /* bytes of the region */
    uint32_t req_tail;      /* kernel: requests published */
    uint32_t req_head;      /* driver: requests taken (informational) */
    uint32_t cpl_tail;      /* driver: completions published */
    uint32_t cpl_head;      /* kernel: completions consumed */
    uint64_t sectors;       /* blk */
    uint32_t max_sectors;   /* blk: per request */
    uint32_t mtu;           /* net */
    uint8_t mac[6];         /* net */
    uint8_t pad[2];
    uint32_t test_crash;    /* test builds: crash on this request number (1-based), 0 = never */
    uint32_t spare0;        /* no implicit hole before generation */
    uint64_t generation;    /* bindings of this device so far */
    uint64_t spare[8];
};
struct aurora_drv_victim {
    uint64_t phys;          /* out: its physical address */
    uint32_t fill;          /* in: byte it is filled with */
    uint32_t check;         /* in 1: only report the first byte in `value` (phys in) */
    uint32_t value;         /* out */
    uint32_t spare;
};

#endif
