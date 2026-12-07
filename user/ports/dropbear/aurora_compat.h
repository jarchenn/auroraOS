/* 1.5: included first by every Dropbear source (-include). Only what the
 * port needs and Aurora's libc does not declare:
 *   - getrlimit/setrlimit(RLIMIT_CORE) for disallow_core(): Aurora writes
 *     no core files, so the limit is accepted and has no effect. (0.9 adds
 *     resource limits to the kernel; this shim can then use them.) */
#ifndef AURORA_DROPBEAR_COMPAT_H
#define AURORA_DROPBEAR_COMPAT_H
#include <sys/resource.h>

#ifndef RLIMIT_CORE
#define RLIMIT_CORE 4
typedef unsigned long rlim_t;
struct rlimit {
    rlim_t rlim_cur, rlim_max;
};
static inline int getrlimit(int res, struct rlimit *l)
{
    (void)res;
    l->rlim_cur = l->rlim_max = 0;
    return 0;
}
static inline int setrlimit(int res, const struct rlimit *l)
{
    (void)res;
    (void)l;
    return 0;
}
#endif

/* Aurora's file systems have no hard links and its link() reports EMLINK
 * (D-0.6); Dropbear writes key files with link() and falls back to a plain
 * write only for EPERM/EACCES/ENOSYS, so give it ENOSYS. */
#include <errno.h>
#include <unistd.h>
static inline int aurora_dropbear_link(const char *a, const char *b)
{
    (void)a;
    (void)b;
    errno = ENOSYS;
    return -1;
}
#define link aurora_dropbear_link

/* SSH server (aurora_port.c): the password check through SYS_AUTH. */
char *aurora_ssh_check_password(const char *user, const char *password, unsigned int len, const char *match);
int setresgid(gid_t r, gid_t e, gid_t s);

/* Aurora has no effective uid separate from the real one (seteuid() is
 * setuid()), so Dropbear's temporary switch to the user while it reads
 * ~/.ssh/authorized_keys could not be undone ("Failed to revert euid").
 * The pre-authentication process reads the file as root instead; with no
 * symbolic or hard links on Aurora the path stays inside the user's home,
 * and Dropbear still checks the owners and modes of the file and its
 * directories (D-SSH-5). Only svr-authpubkey.c (and the disabled agent
 * forwarding) call these. */
static inline int aurora_dropbear_seteid(unsigned id)
{
    (void)id;
    return 0;
}
#define seteuid aurora_dropbear_seteid
#define setegid aurora_dropbear_seteid

#endif
