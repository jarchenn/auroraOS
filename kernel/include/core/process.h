#ifndef AURORA_PROCESS_H
#define AURORA_PROCESS_H
#include "types.h"
#include "abi/aurora_abi.h"
#include "memory/uvm.h"
#include "fs/vfs.h"
#include "core/handle.h"

/* User processes (0.6): one address space (struct mm), up to
 * PROC_MAX_THREADS threads (tasks), a descriptor table of shared open file
 * descriptions, credentials, a working directory, signal dispositions and a
 * place in the process tree (parent, process group, session, controlling
 * terminal).
 *
 * Process tree: processes started by the kernel (the Terminal app, init)
 * have parent 0 and report their exit through `watch`. When a process
 * exits, its children are re-parented to init (pid 1); if init is not
 * running they are re-parented to the kernel and reaped on exit.
 *
 * All of this state is protected by the BKL. */

#define MAX_PROCS 64
#define PROC_MAX_FDS 64
#define PROC_MAX_THREADS 16
#define PROC_MAX_IMAGE (1024u * 1024u * 1024u) /* 1.1: was 8 MiB (heap copy) */

enum proc_state { PROC_FREE = 0, PROC_RUNNING, PROC_ZOMBIE };

/* Exit notification for processes whose parent is the kernel. */
struct proc_watch {
    void (*exited)(void *ctx, int pid, const char *name, int status, const char *reason);
    void *ctx;
};

struct file;
struct pty;
struct task;
struct interrupt_frame;

struct sigdisp {
    uint64_t handler, restorer, mask;
    uint32_t flags;
};

struct process {
    int pid;
    int state;
    char name[32];
    char args[128];      /* argv joined with spaces, for ps */
    int parent;          /* 0 = the kernel */
    int pgid, sid;
    uint32_t uid, gid, umask;
    struct mm mm;
    struct task *threads[PROC_MAX_THREADS];
    int nthreads;
    struct fdesc fds[PROC_MAX_FDS];
    char cwd[VFS_PATH_MAX + 1];
    struct sigdisp sig[AURORA_NSIG];
    uint64_t sigpending;  /* process-directed signals */
    struct pty *tty;      /* controlling terminal */
    struct proc_watch watch;
    bool exiting;         /* exit in progress: every thread leaves */
    bool drv_gate;        /* 2.0c: driver supervisor or driver: passes the BKL gate (inherited) */
    int exit_status;      /* wait status once exiting */
    int status;           /* wait status of a zombie */
    char reason[96];      /* human-readable cause of death ("" for exit()) */
    char fault[96];       /* description of the last synchronous fault */
    int fault_sig;        /* signal that fault raised */
    uint64_t start_ms;
    uint64_t syscalls;
    uint64_t dead_ticks;  /* CPU ticks of threads that already exited */
    uint64_t alarm_ms;    /* SIGALRM deadline, 0 = none */
    uint64_t user_pages_peak;
    /* 0.9h: resource limits (inherited across fork/spawn, kept by exec) */
    struct aurora_rlimit rlim[AURORA_RLIMIT_COUNT];
    /* 0.9b: load bias of the program image (PIE), for diagnostics */
    uint64_t load_bias;
    struct sandbox *sb;   /* 1.3: grants (core/users.h); NULL = not sandboxed */
};

/* 0.9h default limits for processes started by the kernel. Non-root users
 * get at most PROC_NPROC_USER processes so a fork bomb cannot use up the
 * process table that root's desktop and services need. */
#define PROC_NPROC_USER 24
uint64_t process_pie_loads(void);
long sys_getrlimit(struct process *p, uint64_t res, uint64_t out);
long sys_setrlimit(struct process *p, uint64_t res, uint64_t in);

/* Creation. argv/envp are NULL-terminated kernel arrays. A process with a
 * pty becomes a session leader with that controlling terminal and fds 0-2
 * on it. Returns the pid or a negative AE_ or VFS error. */
struct proc_start {
    const char *path;
    const char *const *argv;
    const char *const *envp;
    struct pty *tty;
    const struct proc_watch *watch;
    uint32_t uid, gid;
    const char *cwd;
};
int process_start(const struct proc_start *s);
/* Makes t the controlling terminal of p (TIOCSCTTY). */
void proc_set_ctty(struct process *p, struct pty *t);

struct process *process_current(void);
struct process *process_get(int pid);
struct process *process_at(int index); /* iteration over live slots */
phys_addr_t process_space(const struct process *p);
int process_count(void);
int process_thread_count(void);
const char *process_spawn_error(int err);
uint64_t process_cpu_ticks(const struct process *p);

/* True when the current task's blocking operation should end early: a
 * signal it will act on is pending, or its process is exiting. */
bool process_kill_pending(const struct process *p);
bool task_interrupted(struct task *t);

/* Signals */
int signal_send(struct process *p, int sig);          /* process-directed */
int signal_send_thread(struct task *t, int sig);
int signal_send_group(int pgid, int sig);
int process_kill(int pid);                            /* SIGKILL (Terminal) */
/* Runs on every return to user mode: thread exit, signal delivery. */
void signal_return_to_user(struct interrupt_frame *f);
long signal_sigreturn(struct interrupt_frame *f);
/* A CPU exception in user mode: resolves page faults, otherwise queues the
 * matching signal (SIGSEGV, SIGILL, SIGFPE, ...). */
void process_user_exception(struct interrupt_frame *f);

/* Called by the syscall layer. */
long proc_fork(struct process *p, const struct interrupt_frame *f);
long proc_execve(struct process *p, struct interrupt_frame *f, uint64_t upath, uint64_t uargv, uint64_t uenvp);
long proc_spawn(struct process *p, uint64_t upath, uint64_t uargv, uint64_t uenvp, uint64_t uattr);
long proc_waitpid(struct process *p, int pid, uint64_t ustatus, int options);
long proc_thread_create(struct process *p, uint64_t uattr);
NORETURN void proc_exit(int status, const char *reason);   /* whole process */
NORETURN void proc_thread_exit(void);                       /* calling thread */
long proc_futex(struct process *p, uint64_t uaddr, int op, uint32_t val, int64_t timeout_ns);
/* Descriptors are handle table entries (2.0b, core/handle.h): fd is a
 * descriptor number or a handle value. proc_fd_install gives the entry the
 * default rights of the object (handle_default_rights). */
int proc_fd_install(struct process *p, struct file *f, int min, bool cloexec);
int proc_fd_install_r(struct process *p, struct file *f, int min, bool cloexec, uint32_t rights);
struct file *proc_fd_get(struct process *p, int fd);
/* The entry's slot (-1: none). */
int proc_fd_slot(struct process *p, int fd);
/* proc_fd_get that also requires rights; *err is AE_BADF or AE_ACCES
 * (AE_BADF also when a missing READ/WRITE is one the open file's access
 * mode lacks too, as POSIX has it). */
struct file *proc_handle_get(struct process *p, int fd, uint32_t need, int *err);
int proc_fd_close(struct process *p, int fd);
/* Puts f into the empty slot i (dup3) with a fresh tag. */
void proc_fd_place(struct process *p, int i, struct file *f, bool cloexec, uint32_t rights);

/* User memory access through the current process's address space. */
bool user_range_ok(struct process *p, uint64_t addr, uint64_t len, bool write);
int copy_from_user(struct process *p, void *dst, uint64_t src, uint64_t len);
int copy_to_user(struct process *p, uint64_t dst, const void *src, uint64_t len);
int copy_string_from_user(struct process *p, uint64_t src, char *dst, size_t cap);
/* 0.9a raw helpers (arch/x86_64/uaccess.S, the only STAC/CLAC users); the
 * caller has validated the range with user_range_ok. */
void uaccess_copy_to(uint64_t udst, const void *src, size_t n);
void uaccess_copy_from(void *dst, uint64_t usrc, size_t n);
size_t uaccess_strnlen(uint64_t usrc, size_t max);
extern uint32_t uaccess_smap;

void syscall_dispatch(struct interrupt_frame *f);
/* Maps internal VFS/AE errors to -errno for user space. */
long errno_from(long kernel_err);

/* Boot: starts /system/bin/init (pid 1), which reaps orphans. */
void process_start_init(void);
void process_init_clock(void);   /* reads the RTC; file times use it */
void process_resync_clock(void); /* 1.4: re-reads the RTC after S3 */
uint64_t process_boot_epoch(void); /* seconds since 1970 at boot (RTC) */

#endif
