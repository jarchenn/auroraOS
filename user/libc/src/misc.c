/* Users and groups (1.3): accounts come from the kernel's account file
 * (SYS_ACCOUNT list, public fields only). A uid without an account (or an
 * older kernel) falls back to a fixed table: root and an unprivileged
 * "user" (1000, as in 0.6). Each user has a group of the same name and
 * number. Also the login name, password input and setjmp aliases. */
#include "sys.h"
#include <aurora.h>
#include <fcntl.h>
#include <pwd.h>
#include <grp.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <stdlib.h>

static struct passwd fixed[] = {
    { .pw_name = "root", .pw_passwd = "x", .pw_uid = 0, .pw_gid = 0, .pw_comment = "",
      .pw_gecos = "System Administrator", .pw_dir = "/home", .pw_shell = "/system/bin/sh" },
    { .pw_name = "user", .pw_passwd = "x", .pw_uid = 1000, .pw_gid = 1000, .pw_comment = "",
      .pw_gecos = "Aurora User", .pw_dir = "/home", .pw_shell = "/system/bin/sh" },
};

static struct aurora_account accts[32];
static int naccts;
static struct passwd pw_out;
static char pw_name[32], pw_dir[64];
static int pw_index;

static bool loaded;
static void load_accounts(void)
{
    int n = aurora_account_list(accts, 32);
    naccts = n < 0 ? 0 : n > 32 ? 32 : n;
    loaded = true;
}

/* getpw* read the list once per process (ls asks for every file). */
static int find(const char *name, uint32_t uid, struct aurora_account *out, bool refresh)
{
    if (refresh || !loaded)
        load_accounts();
    for (int i = 0; i < naccts; i++)
        if (name ? !strcmp(accts[i].name, name) : accts[i].uid == uid) {
            *out = accts[i];
            return 0;
        }
    errno = ENOENT;
    return -1;
}

int aurora_account_find(const char *name, uint32_t uid, struct aurora_account *out)
{
    return find(name, uid, out, true);
}

static struct passwd *from_account(const struct aurora_account *a)
{
    memset(&pw_out, 0, sizeof pw_out);
    memset(pw_name, 0, sizeof pw_name);
    memset(pw_dir, 0, sizeof pw_dir);
    strncpy(pw_name, a->name, sizeof pw_name - 1);
    strncpy(pw_dir, a->home, sizeof pw_dir - 1);
    pw_out.pw_name = pw_name;
    pw_out.pw_passwd = "x";
    pw_out.pw_uid = (uid_t)a->uid;
    pw_out.pw_gid = (gid_t)a->gid;
    pw_out.pw_comment = "";
    pw_out.pw_gecos = (a->flags & AURORA_ACCT_ADMIN) ? "Administrator" : "";
    pw_out.pw_dir = pw_dir;
    pw_out.pw_shell = "/system/bin/sh";
    return &pw_out;
}

struct passwd *getpwuid(uid_t uid)
{
    struct aurora_account a;
    if (find(NULL, (uint32_t)uid, &a, false) == 0)
        return from_account(&a);
    for (size_t i = 0; i < sizeof fixed / sizeof fixed[0]; i++)
        if (fixed[i].pw_uid == uid)
            return &fixed[i];
    return NULL;
}

struct passwd *getpwnam(const char *name)
{
    struct aurora_account a;
    if (find(name, 0, &a, false) == 0)
        return from_account(&a);
    for (size_t i = 0; i < sizeof fixed / sizeof fixed[0]; i++)
        if (!strcmp(fixed[i].pw_name, name))
            return &fixed[i];
    return NULL;
}

struct passwd *getpwent(void)
{
    if (pw_index == 0)
        load_accounts();
    if (naccts)
        return pw_index < naccts ? from_account(&accts[pw_index++]) : NULL;
    return pw_index < 2 ? &fixed[pw_index++] : NULL;
}
void setpwent(void) { pw_index = 0; }
void endpwent(void) { pw_index = 0; }

static struct group gr_out;
static char gr_name[32];
static char *gr_members[2];

struct group *getgrgid(gid_t gid)
{
    struct passwd *p = getpwuid((uid_t)gid);
    if (!p || p->pw_gid != gid)
        return NULL;
    memset(gr_name, 0, sizeof gr_name);
    strncpy(gr_name, p->pw_name, sizeof gr_name - 1);
    gr_members[0] = gr_name;
    gr_members[1] = NULL;
    gr_out.gr_name = gr_name;
    gr_out.gr_passwd = "x";
    gr_out.gr_gid = gid;
    gr_out.gr_mem = gr_members;
    return &gr_out;
}

struct group *getgrnam(const char *name)
{
    struct passwd *p = getpwnam(name);
    return p ? getgrgid(p->pw_gid) : NULL;
}

char *getlogin(void)
{
    struct passwd *p = getpwuid(getuid());
    return p ? p->pw_name : NULL;
}

int aurora_read_password(const char *prompt, char *buf, size_t cap, bool from_stdin)
{
    if (cap == 0)
        return -1;
    int fd = from_stdin ? 0 : open("/dev/tty", O_RDWR);
    if (fd < 0)
        return -1;
    struct termios old, quiet;
    bool tty = !from_stdin && tcgetattr(fd, &old) == 0;
    if (tty) {
        quiet = old;
        quiet.c_lflag &= ~(tcflag_t)(ECHO | ECHOE | ECHOK);
        quiet.c_lflag |= ECHONL;
        tcsetattr(fd, TCSAFLUSH, &quiet);
    }
    if (!from_stdin && prompt)
        write(fd, prompt, strlen(prompt));
    aurora_test_event("PASSWORD_PROMPT pid=%d tty=%d", (int)getpid(), tty ? 1 : 0); /* test builds */
    size_t n = 0;
    bool bad = false;
    for (;;) {
        char c;
        ssize_t r = read(fd, &c, 1);
        if (r <= 0) {
            bad = n == 0; /* EOF before anything */
            break;
        }
        if (c == '\n' || c == '\r')
            break;
        if (n + 1 < cap)
            buf[n++] = c;
        else
            bad = true;
    }
    buf[n] = 0;
    if (tty)
        tcsetattr(fd, TCSAFLUSH, &old);
    if (!from_stdin)
        close(fd);
    if (bad) {
        memset(buf, 0, cap);
        return -1;
    }
    return (int)n;
}

/* POSIX 2008 names for newlib's __getline/__getdelim. */
#include <stdio.h>
#ifdef AURORA_LIBC_TEST_BUG
/* 1.2: a deliberate, known bug, compiled only into libc-bug.so (test
 * images) for the libc-update acceptance test: the last character before
 * each line's delimiter is lost. libc.so and libc.a never contain it. */
ssize_t getdelim(char **p, size_t *n, int d, FILE *f)
{
    ssize_t r = __getdelim(p, n, d, f);
    if (r >= 2 && (*p)[r - 1] == d) { /* "abc\n" -> "ab\n" */
        (*p)[r - 2] = (char)d;
        (*p)[--r] = 0;
    }
    return r;
}
ssize_t getline(char **p, size_t *n, FILE *f) { return getdelim(p, n, '\n', f); }
#else
ssize_t getdelim(char **p, size_t *n, int d, FILE *f) { return __getdelim(p, n, d, f); }
ssize_t getline(char **p, size_t *n, FILE *f) { return __getline(p, n, f); }
#endif

/* errno lives in newlib's thread-local _tls_errno (_REENT_THREAD_LOCAL);
 * <errno.h> still reaches it through __errno(). */
extern _Thread_local int _tls_errno;
int *__errno(void) { return &_tls_errno; }

/* No set-user-ID programs exist on Aurora. */
int issetugid(void) { return 0; }

/* POSIX stdio locking on newlib's per-FILE recursive locks. */
#include <sys/lock.h>
void flockfile(FILE *f) { _flockfile(f); }
void funlockfile(FILE *f) { _funlockfile(f); }
int ftrylockfile(FILE *f)
{
    if (f->_flags & __SSTR)
        return 0;
    return __lock_try_acquire_recursive(f->_lock) ? 0 : -1;
}
