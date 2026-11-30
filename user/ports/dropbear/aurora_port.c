/* SSH server and scp: what Dropbear needs from the system and Aurora
 * provides differently or not at all (D-SSH-3, D-SSH-5). */
#include <aurora.h>
#include <errno.h>
#include <grp.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

/* scp -p: Aurora has no call to set a file's times. */
int utimes(const char *path, const struct timeval tv[2])
{
    (void)path;
    (void)tv;
    errno = ENOSYS;
    return -1;
}

/* Called where Dropbear would call crypt(password, hash) (the patch in
 * tools/patches/dropbear-2026.94.py). The kernel checks the password
 * (SYS_AUTH login: root only, Argon2id, constant-time compare, rate limit
 * per account, audit log); hashes never leave the kernel. Returns `match`
 * on success, so Dropbear's comparison succeeds, otherwise "*", which never
 * equals the "x" getpwnam() reports. A password with an embedded NUL is
 * refused rather than checked shortened. */
char *aurora_ssh_check_password(const char *user, const char *password, unsigned int len, const char *match)
{
    struct aurora_account a;
    if (len == 0 || strlen(password) != len || aurora_auth(AURORA_AUTH_LOGIN, user, password, &a) != 0)
        return "*";
    return (char *)match;
}

/* Every account has only its private group (1.3), which setgid() set. */
int initgroups(const char *user, gid_t gid)
{
    (void)user;
    (void)gid;
    return 0;
}

/* Only used for a "utmp" group, which Aurora does not have. */
int setresgid(gid_t r, gid_t e, gid_t s)
{
    (void)r;
    (void)e;
    (void)s;
    errno = ENOSYS;
    return -1;
}
