/* POSIX interfaces added for the 1.1 ports (LLVM, libc++, GNU make): resource
 * limits, statvfs, the dynamic-loader and BSD-socket entry points (which
 * fail: static programs only, Aurora's own network API), sysexits. */
#include "sys.h"
#include <dlfcn.h>
#include <stdbool.h>
#include <stdio.h>
#include <fenv.h>
#include <pthread.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

/* ---- resource limits ---------------------------------------------------------- */

static int aurora_resource(int r)
{
    switch (r) {
    case RLIMIT_AS: return AURORA_RLIMIT_AS;
    case RLIMIT_DATA: return AURORA_RLIMIT_AS;
    case RLIMIT_NOFILE: return AURORA_RLIMIT_NOFILE;
    case RLIMIT_NPROC: return AURORA_RLIMIT_NPROC;
    default: return -1;
    }
}

static rlim_t from_kernel(uint64_t v) { return v == AURORA_RLIM_INFINITY ? RLIM_INFINITY : (rlim_t)v; }
static uint64_t to_kernel(rlim_t v) { return v == RLIM_INFINITY ? AURORA_RLIM_INFINITY : (uint64_t)v; }

int getrlimit(int resource, struct rlimit *rl)
{
    if (resource < 0 || resource >= RLIM_NLIMITS) {
        errno = EINVAL;
        return -1;
    }
    int a = aurora_resource(resource);
    if (a < 0) {
        rl->rlim_cur = rl->rlim_max = RLIM_INFINITY;
        if (resource == RLIMIT_STACK)
            rl->rlim_cur = rl->rlim_max = AURORA_USER_STACK_SIZE;
        return 0;
    }
    struct aurora_rlimit k;
    long r = __ret(__sys2(SYS_GETRLIMIT, a, &k));
    if (r < 0)
        return -1;
    rl->rlim_cur = from_kernel(k.cur);
    rl->rlim_max = from_kernel(k.max);
    return 0;
}

int setrlimit(int resource, const struct rlimit *rl)
{
    if (resource < 0 || resource >= RLIM_NLIMITS || rl->rlim_cur > rl->rlim_max) {
        errno = EINVAL;
        return -1;
    }
    int a = aurora_resource(resource);
    if (a < 0)
        return 0; /* not limited on Aurora: accepted, no effect */
    struct aurora_rlimit k = { to_kernel(rl->rlim_cur), to_kernel(rl->rlim_max) };
    return (int)__ret(__sys2(SYS_SETRLIMIT, a, &k));
}

int getpriority(int which, int who)
{
    (void)which;
    (void)who;
    errno = 0;
    return 0;
}

int setpriority(int which, int who, int prio)
{
    (void)which;
    (void)who;
    (void)prio;
    return 0;
}

/* ---- statvfs -------------------------------------------------------------------- */

static int fill_vfs(struct statvfs *b)
{
    struct aurora_sysinfo si;
    if (__ret(__sys1(SYS_SYSINFO, &si)) < 0)
        return -1;
    memset(b, 0, sizeof *b);
    b->f_bsize = b->f_frsize = 4096;
    b->f_blocks = si.total_pages;
    b->f_bfree = b->f_bavail = si.free_pages;
    b->f_files = 1u << 20;
    b->f_ffree = b->f_favail = 1u << 19;
    b->f_namemax = 63;
    b->f_flags = MNT_LOCAL;
    return 0;
}

int statvfs(const char *path, struct statvfs *buf)
{
    struct stat st;
    if (stat(path, &st) < 0)
        return -1;
    return fill_vfs(buf);
}

int fstatvfs(int fd, struct statvfs *buf)
{
    struct stat st;
    if (fstat(fd, &st) < 0)
        return -1;
    return fill_vfs(buf);
}

/* ---- no dynamic loader ------------------------------------------------------------ */

static char dl_msg[] = "dynamic loading is not supported on Aurora (static programs only)";
static int dl_failed;

void *dlopen(const char *path, int mode)
{
    (void)path;
    (void)mode;
    dl_failed = 1;
    return NULL;
}

void *dlsym(void *handle, const char *name)
{
    (void)handle;
    (void)name;
    dl_failed = 1;
    return NULL;
}

int dlclose(void *handle)
{
    (void)handle;
    return 0;
}

char *dlerror(void)
{
    if (!dl_failed)
        return NULL;
    dl_failed = 0;
    return dl_msg;
}

/* There is one object, the program: dladdr() names it, from argv[0] made
 * absolute (relative to the directory at the time of the call, or found in
 * PATH like execvp would). LLVM finds its installation directory this way. */
extern char *__aurora_argv0;
static char dl_path[1024];

int dladdr(const void *addr, Dl_info *info)
{
    (void)addr;
    memset(info, 0, sizeof *info);
    const char *a = __aurora_argv0;
    if (!a || !*a)
        return 0;
    if (!strchr(a, '/')) {
        const char *path = getenv("PATH");
        char cand[1024];
        bool found = false;
        for (const char *p = path ? path : "/system/bin"; p && *p && !found;) {
            const char *e = strchr(p, ':');
            size_t n = e ? (size_t)(e - p) : strlen(p);
            snprintf(cand, sizeof cand, "%.*s/%s", (int)n, p, a);
            if (access(cand, X_OK) == 0)
                found = true;
            p = e ? e + 1 : NULL;
        }
        if (!found)
            return 0;
        if (!realpath(cand, dl_path))
            return 0;
    } else if (!realpath(a, dl_path)) {
        return 0;
    }
    info->dli_fname = dl_path;
    return 1;
}

/* ---- BSD sockets: not provided -------------------------------------------------------- */

#define NOSYS(...) \
    do { \
        (void)0; \
        errno = ENOSYS; \
        return -1; \
    } while (0)

int socket(int domain, int type, int protocol) { (void)domain; (void)type; (void)protocol; NOSYS(); }
int bind(int fd, const struct sockaddr *addr, socklen_t len) { (void)fd; (void)addr; (void)len; NOSYS(); }
int listen(int fd, int backlog) { (void)fd; (void)backlog; NOSYS(); }
int accept(int fd, struct sockaddr *addr, socklen_t *len) { (void)fd; (void)addr; (void)len; NOSYS(); }
int connect(int fd, const struct sockaddr *addr, socklen_t len) { (void)fd; (void)addr; (void)len; NOSYS(); }
int setsockopt(int fd, int level, int name, const void *val, socklen_t len)
{
    (void)fd; (void)level; (void)name; (void)val; (void)len;
    NOSYS();
}
int getsockopt(int fd, int level, int name, void *val, socklen_t *len)
{
    (void)fd; (void)level; (void)name; (void)val; (void)len;
    NOSYS();
}
int shutdown(int fd, int how) { (void)fd; (void)how; NOSYS(); }
ssize_t send(int fd, const void *buf, size_t n, int flags) { (void)flags; return write(fd, buf, n); }
ssize_t recv(int fd, void *buf, size_t n, int flags) { (void)flags; return read(fd, buf, n); }

/* ---- wait3/wait4 ---------------------------------------------------------------------- */

pid_t wait4(pid_t pid, int *status, int options, struct rusage *ru)
{
    pid_t r = waitpid(pid, status, options);
    if (r > 0 && ru)
        memset(ru, 0, sizeof *ru);
    return r;
}

pid_t wait3(int *status, int options, struct rusage *ru) { return wait4(-1, status, options, ru); }

/* ---- reentrant user lookups (on getpwuid/getpwnam, src/misc.c) ---------------------- */

static int copy_passwd(const struct passwd *src, struct passwd *dst, char *buf, size_t len, struct passwd **res)
{
    *res = NULL;
    if (!src)
        return 0; /* not found: 0 with *res == NULL */
    const char *f[] = { src->pw_name, src->pw_passwd, src->pw_gecos, src->pw_dir, src->pw_shell, src->pw_comment };
    size_t need = 0;
    for (size_t i = 0; i < 6; i++)
        need += (f[i] ? strlen(f[i]) : 0) + 1;
    if (need > len)
        return ERANGE;
    *dst = *src;
    char *p = buf;
    char **slots[] = { &dst->pw_name, &dst->pw_passwd, &dst->pw_gecos, &dst->pw_dir, &dst->pw_shell, &dst->pw_comment };
    for (size_t i = 0; i < 6; i++) {
        size_t n = f[i] ? strlen(f[i]) : 0;
        memcpy(p, f[i] ? f[i] : "", n + 1);
        *slots[i] = p;
        p += n + 1;
    }
    *res = dst;
    return 0;
}

int getpwuid_r(uid_t uid, struct passwd *pw, char *buf, size_t len, struct passwd **res)
{
    return copy_passwd(getpwuid(uid), pw, buf, len, res);
}

int getpwnam_r(const char *name, struct passwd *pw, char *buf, size_t len, struct passwd **res)
{
    return copy_passwd(getpwnam(name), pw, buf, len, res);
}

/* Ownership by descriptor: Aurora's chown works on paths only. Keeping the
 * current owner succeeds; anything else is EPERM. */
int fchown(int fd, uid_t uid, gid_t gid)
{
    struct stat st;
    if (fstat(fd, &st) < 0)
        return -1;
    if ((uid == (uid_t)-1 || uid == st.st_uid) && (gid == (gid_t)-1 || gid == st.st_gid))
        return 0;
    errno = EPERM;
    return -1;
}

/* ---- C++ thread_local destructors ---------------------------------------------------- */

/* The compiler registers destructors of thread_local objects here (libc++abi
 * provides this only on Linux and Fuchsia). They run when the thread exits
 * through a pthread key destructor; the main thread's run at exit(). */
struct tl_dtor {
    void (*fn)(void *);
    void *obj;
    struct tl_dtor *next;
};
static __thread struct tl_dtor *tl_dtors;
static pthread_key_t tl_key;
static pthread_once_t tl_once = PTHREAD_ONCE_INIT;

static void tl_run(void *unused)
{
    (void)unused;
    while (tl_dtors) {
        struct tl_dtor *d = tl_dtors;
        tl_dtors = d->next;
        d->fn(d->obj);
        free(d);
    }
}

static void tl_main_exit(void) { tl_run(NULL); }

static void tl_init(void)
{
    pthread_key_create(&tl_key, tl_run);
    atexit(tl_main_exit);
}

int __cxa_thread_atexit(void (*fn)(void *), void *obj, void *dso)
{
    (void)dso;
    pthread_once(&tl_once, tl_init);
    struct tl_dtor *d = malloc(sizeof *d);
    if (!d)
        return -1;
    d->fn = fn;
    d->obj = obj;
    d->next = tl_dtors;
    tl_dtors = d;
    pthread_setspecific(tl_key, (void *)1);
    return 0;
}

/* ---- the default floating-point environment ------------------------------------------ */

/* newlib's x86 fenv code (libm/machine/shared_x86/fenv.c, from Cygwin)
 * expects the C runtime to provide these. The default is the state every
 * Aurora thread starts with: x87 control word 0x037f (all exceptions
 * masked, 64-bit precision, round to nearest), MXCSR 0x1f80. */
fenv_t __fe_dfl_env = { { 0x037f, 0, 0xffff, 0, 0, 0, 0 }, 0x1f80 };
const fenv_t *_fe_dfl_env = &__fe_dfl_env;

/* ---- mmap advice ------------------------------------------------------------------- */

int msync(void *addr, size_t len, int flags)
{
    (void)addr;
    (void)len;
    (void)flags;
    return 0;
}

int madvise(void *addr, size_t len, int advice)
{
    (void)addr;
    (void)len;
    (void)advice;
    return 0;
}

int posix_madvise(void *addr, size_t len, int advice) { return madvise(addr, len, advice); }

/* ---- confstr ---------------------------------------------------------------------------- */

size_t confstr(int name, char *buf, size_t len)
{
    const char *v = name == _CS_PATH ? "/system/bin" : NULL;
    if (!v) {
        errno = EINVAL;
        return 0;
    }
    size_t n = strlen(v) + 1;
    if (buf && len) {
        size_t k = n < len ? n : len;
        memcpy(buf, v, k - 1);
        buf[k - 1] = 0;
    }
    return n;
}
