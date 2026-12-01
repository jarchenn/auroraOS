/* 2.0b: acceptance tests for capability handles (driven by
 * tools/caps_test.py). Every scenario prints
 *   @@CAP_RESULT test=<name> ok=<0|1> checks=<n> failed=<n> <details>
 * and each failed check as @@CAP_FAIL test=<name> line=<n> what=<...>.
 *
 * Usage: captest forge | rights | ipc | ring | device | sandbox | garbage [ITERS]
 *        | probe H...      (helper: exit status = number of H that resolve)
 *        | sbchild FD      (helper run inside `sandbox`: what it holds)
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdbool.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/random.h>
#include <sys/wait.h>
#include <aurora.h>
#include <aurora_aio.h>

extern char **environ;
int pipe2(int fds[2], int flags);

static const char *g_test = "?";
static int g_checks, g_failed;

#define EXPECT(cond, ...)                                                      \
    do {                                                                       \
        g_checks++;                                                            \
        if (!(cond)) {                                                         \
            g_failed++;                                                        \
            char _b[200];                                                      \
            snprintf(_b, sizeof _b, __VA_ARGS__);                              \
            aurora_test_event("CAP_FAIL test=%s line=%d what=%s", g_test, __LINE__, _b); \
        }                                                                      \
    } while (0)

static void begin(const char *name)
{
    g_test = name;
    g_checks = g_failed = 0;
}

static int finish(const char *extra)
{
    aurora_test_event("CAP_RESULT test=%s ok=%d checks=%d failed=%d %s", g_test, g_failed == 0, g_checks, g_failed,
                      extra ? extra : "");
    return g_failed ? 1 : 0;
}

/* 0 or -errno of a call that returns -1 and sets errno */
#define ERR(call) ((call) < 0 ? -errno : 0)

#define ALL AURORA_RIGHTS_ALL
#define RD AURORA_RIGHT_READ
#define WR AURORA_RIGHT_WRITE
#define MAPR AURORA_RIGHT_MAP
#define CTL AURORA_RIGHT_CONTROL
#define DUPR AURORA_RIGHT_DUP
#define XFER AURORA_RIGHT_TRANSFER

static uint32_t rights_of(int h)
{
    struct aurora_handle_info in;
    return aurora_handle_info(h, &in) == 0 ? in.rights : 0xdead;
}

static int value_of(int h)
{
    struct aurora_handle_info in;
    return aurora_handle_info(h, &in) == 0 ? in.handle : -1;
}

static int scratch_file(const char *path)
{
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0)
        write(fd, "0123456789abcdef", 16);
    return fd;
}

static uint32_t rnd32(void)
{
    uint32_t v = 0;
    getrandom(&v, sizeof v, 0);
    return v;
}

/* Sends handles over a local socket with masks; returns the result. */
static long hsend(int sock, const int *hs, const uint32_t *masks, unsigned n)
{
    struct aurora_hmsg m;
    memset(&m, 0, sizeof m);
    m.buf = (uint64_t)(uintptr_t)"h";
    m.len = 1;
    m.handles = (uint64_t)(uintptr_t)hs;
    m.rights = (uint64_t)(uintptr_t)masks;
    m.nhandles = n;
    return aurora_handle_send(sock, &m);
}

static long hrecv(int sock, int *hs, uint32_t *rights, unsigned *n)
{
    char b[8];
    struct aurora_hmsg m;
    memset(&m, 0, sizeof m);
    m.buf = (uint64_t)(uintptr_t)b;
    m.len = sizeof b;
    m.handles = (uint64_t)(uintptr_t)hs;
    m.rights = (uint64_t)(uintptr_t)rights;
    m.nhandles = *n;
    long r = aurora_handle_recv(sock, &m);
    *n = m.nhandles;
    return r;
}

/* Runs `captest probe <values>`; returns how many resolve in the child. */
static int spawn_probe(const int *vals, int n)
{
    char buf[12][16];
    char *argv[16] = { "captest", "probe" };
    for (int i = 0; i < n && i < 12; i++) {
        snprintf(buf[i], sizeof buf[i], "%d", vals[i]);
        argv[2 + i] = buf[i];
    }
    argv[2 + n] = NULL;
    pid_t pid;
    if (posix_spawn(&pid, "/system/bin/captest", NULL, NULL, argv, environ))
        return -1;
    int st;
    if (waitpid(pid, &st, 0) != pid || !WIFEXITED(st))
        return -1;
    return WEXITSTATUS(st);
}

static int wait_status(pid_t pid)
{
    int st;
    if (waitpid(pid, &st, 0) != pid || !WIFEXITED(st))
        return -1;
    return WEXITSTATUS(st);
}

/* ---- forge: values that were never given do not resolve ----------------------- */

static int t_forge(void)
{
    begin("forge");
    int fd = scratch_file("/tmp/cap_forge.dat");
    EXPECT(fd >= 0, "open errno=%d", errno);
    int h = aurora_handle_dup(fd, ALL, 0);
    EXPECT(h >= 0 && (h & AURORA_HANDLE_TAG), "dup -> %d errno=%d", h, errno);
    struct aurora_handle_info in, fi;
    memset(&in, 0, sizeof in);
    EXPECT(aurora_handle_info(h, &in) == 0 && in.handle == h && in.kind == AURORA_HK_FILE && in.rights == ALL &&
               in.fd != fd,
           "info handle=%d kind=%u rights=%x fd=%d", in.handle, in.kind, in.rights, in.fd);
    EXPECT(aurora_handle_info(fd, &fi) == 0 && fi.object == in.object && fi.handle != h, "dup shares the object");
    char c = 0;
    EXPECT(pread(h, &c, 1, 3) == 1 && c == '3', "pread through the handle value");

    /* Guessed values: random tags for this very slot, random values, odd ones. */
    int slot = in.fd, hits = 0, tries = 0;
    for (int i = 0; i < 4000; i++) {
        int v = (int)(AURORA_HANDLE_TAG | ((rnd32() & 0x3fffff) << 8) | (uint32_t)slot);
        if (v == h)
            continue;
        tries++;
        if (read(v, &c, 1) >= 0 || errno != EBADF)
            hits++;
    }
    for (int i = 0; i < 4000; i++) {
        int v = (int)((rnd32() | AURORA_HANDLE_TAG) & 0x7fffffff);
        struct aurora_handle_info x;
        if (v == h || v == fi.handle)
            continue;
        tries++;
        if (aurora_handle_info(v, &x) == 0)
            hits++; /* chance: about 1 in 4 million per try */
    }
    const int odd[] = { -1, -2, INT32_MIN, 64, 65, 255, 256, 1000, AURORA_HANDLE_TAG, AURORA_HANDLE_TAG | slot,
                        (h & ~0xff) | 63, h ^ 0x100, h ^ (1 << 29), (int)((unsigned)h | 0x80000000u) };
    for (unsigned i = 0; i < sizeof odd / sizeof odd[0]; i++) {
        tries++;
        if (write(odd[i], "x", 1) >= 0 || errno != EBADF)
            hits++;
    }
    EXPECT(hits == 0, "%d of %d forged values resolved", hits, tries);

    /* A closed handle reused: the slot is filled again, the old value is dead. */
    EXPECT(aurora_handle_close(h) == 0, "close");
    EXPECT(ERR(read(h, &c, 1)) == -EBADF, "read after close errno=%d", errno);
    int again = aurora_handle_dup(fd, ALL, 0);
    struct aurora_handle_info ai;
    memset(&ai, 0, sizeof ai);
    EXPECT(again >= 0 && aurora_handle_info(again, &ai) == 0 && ai.fd == slot, "slot reused: %d", ai.fd);
    EXPECT(again != h, "new value differs from the closed one");
    EXPECT(ERR(read(h, &c, 1)) == -EBADF && ERR(aurora_handle_info(h, &ai)) == -EBADF, "old value dead after reuse");
    EXPECT(ERR(aurora_handle_close(h)) == -EBADF, "close of a stale value");
    EXPECT(aurora_handle_info(again, &ai) == 0, "the new handle survived the stale close");
    /* dup2 over a slot kills the value of what was there. */
    int nfd = dup(fd);
    int oldval = value_of(nfd);
    EXPECT(dup2(fd, nfd) == nfd, "dup2");
    EXPECT(oldval > 0 && value_of(nfd) != oldval && ERR(aurora_handle_info(oldval, &ai)) == -EBADF,
           "dup2 over a slot kills its old handle value");
    close(nfd);

    /* Another process's handles: a child's values are dead here; ours are
     * dead in a spawned child even in the slot it inherited. */
    /* two pipes: with one, the child could read back its own value (-smp 4) */
    int pfd[2], gfd[2];
    EXPECT(pipe(pfd) == 0 && pipe(gfd) == 0, "pipe");
    pid_t pid = fork();
    if (pid == 0) {
        int cf = scratch_file("/tmp/cap_forge_child.dat");
        int ch = aurora_handle_dup(cf, ALL, 0);
        write(pfd[1], &ch, sizeof ch);
        char w;
        read(gfd[0], &w, 1); /* stay alive while the parent tries */
        _exit(0);
    }
    int ch = -1;
    EXPECT(read(pfd[0], &ch, sizeof ch) == sizeof ch && ch > 0, "child value");
    EXPECT(ERR(read(ch, &c, 1)) == -EBADF && ERR(aurora_handle_info(ch, &ai)) == -EBADF,
           "a child's handle value resolves in the parent");
    write(gfd[1], "x", 1);
    waitpid(pid, NULL, 0);
    close(pfd[0]);
    close(pfd[1]);
    close(gfd[0]);
    close(gfd[1]);
    int vals[2] = { value_of(fd), fd };
    int resolved = spawn_probe(vals, 2);
    EXPECT(resolved == 1, "spawned child: %d of {our value, inherited fd number} resolve (want only the number)",
           resolved);
    aurora_handle_close(again);
    close(fd);
    unlink("/tmp/cap_forge.dat");
    unlink("/tmp/cap_forge_child.dat");
    char extra[64];
    snprintf(extra, sizeof extra, "forged=%d", tries);
    return finish(extra);
}

/* ---- rights: dup, reduce, calls, mappings, spawn -------------------------------- */

static int t_rights(void)
{
    begin("rights");
    char c;
    int fd = scratch_file("/tmp/cap_rights.dat");
    int ro = aurora_handle_dup(fd, RD | DUPR | XFER, 0);
    EXPECT(rights_of(ro) == (RD | DUPR | XFER), "dup with a mask: %x", rights_of(ro));
    EXPECT(pread(ro, &c, 1, 0) == 1, "read with READ");
    EXPECT(ERR(write(ro, "x", 1)) == -EACCES, "write without WRITE errno=%d", errno);
    EXPECT(ERR(ftruncate(ro, 0)) == -EACCES, "ftruncate without WRITE errno=%d", errno);
    EXPECT(ERR(fsync(ro)) == -EACCES, "fsync without WRITE errno=%d", errno);
    EXPECT(ERR(fcntl(ro, F_SETFL, O_NONBLOCK)) == -EACCES, "F_SETFL without CONTROL errno=%d", errno);
    EXPECT(ERR(fchmod(ro, 0644)) == -EACCES, "fchmod without CONTROL errno=%d", errno);
    /* Raising: dup, dup/dup3/F_DUPFD, reduce with all bits. */
    int up = aurora_handle_dup(ro, ALL, 0);
    EXPECT(up >= 0 && rights_of(up) == (RD | DUPR | XFER), "dup(ALL) of a reduced handle: %x", rights_of(up));
    int pd = dup(ro);
    EXPECT(pd >= 0 && rights_of(pd) == rights_of(ro), "POSIX dup keeps the rights: %x", rights_of(pd));
    int pd3 = fcntl(ro, F_DUPFD, 20);
    EXPECT(pd3 >= 20 && rights_of(pd3) == rights_of(ro), "F_DUPFD keeps the rights: %x", rights_of(pd3));
    EXPECT(dup2(ro, 30) == 30 && rights_of(30) == rights_of(ro), "dup2 keeps the rights: %x", rights_of(30));
    EXPECT(ERR(write(30, "x", 1)) == -EACCES, "write through dup2 copy");
    EXPECT(aurora_handle_reduce(ro, ALL) == 0 && rights_of(ro) == (RD | DUPR | XFER), "reduce(ALL) raised");
    EXPECT(aurora_handle_reduce(ro, RD | XFER) == 0 && rights_of(ro) == (RD | XFER), "reduce drops DUP");
    EXPECT(ERR(aurora_handle_dup(ro, ALL, 0)) == -EACCES, "dup without DUP");
    EXPECT(ERR(dup(ro)) == -EACCES, "POSIX dup without DUP errno=%d", errno);
    EXPECT(ERR(fcntl(ro, F_DUPFD, 0)) == -EACCES, "F_DUPFD without DUP");
    EXPECT(ERR(dup2(ro, 31)) == -EACCES, "dup2 without DUP");
    EXPECT(rights_of(up) == (RD | DUPR | XFER), "reducing one entry leaves the copy alone");
    EXPECT(aurora_handle_reduce(ro, 0) == 0 && rights_of(ro) == 0, "reduce to nothing");
    EXPECT(ERR(read(ro, &c, 1)) == -EACCES && ERR(aurora_handle_reduce(ro, ALL)) == 0 && rights_of(ro) == 0,
           "a handle with no rights stays without");
    EXPECT(aurora_handle_close(ro) == 0, "close needs no right");
    /* A write-only open file is still EBADF for read (POSIX). */
    int wo = open("/tmp/cap_rights.dat", O_WRONLY);
    EXPECT(ERR(read(wo, &c, 1)) == -EBADF, "read on O_WRONLY stays EBADF: %d", errno);
    close(wo);

    /* Mappings: no MAP, read-only memory stays read-only. */
    int shm = aurora_shm_create(8192, 0);
    int shr = aurora_handle_dup(shm, RD | MAPR, 0);
    void *p = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, shr, 0);
    EXPECT(p == MAP_FAILED && errno == EACCES, "PROT_WRITE mapping without WRITE errno=%d", errno);
    p = mmap(NULL, 8192, PROT_READ, MAP_SHARED, shr, 0);
    EXPECT(p != MAP_FAILED, "read-only mapping errno=%d", errno);
    if (p != MAP_FAILED) {
        EXPECT(ERR(mprotect(p, 8192, PROT_READ | PROT_WRITE)) == -EACCES, "mprotect up to write errno=%d", errno);
        munmap(p, 8192);
    }
    int nomap = aurora_handle_dup(shm, RD | WR, 0);
    p = mmap(NULL, 8192, PROT_READ, MAP_SHARED, nomap, 0);
    EXPECT(p == MAP_FAILED && errno == EACCES, "mapping without MAP errno=%d", errno);
    p = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, shm, 0);
    EXPECT(p != MAP_FAILED, "full handle maps read/write");
    if (p != MAP_FAILED) {
        EXPECT(mprotect(p, 8192, PROT_READ) == 0 && mprotect(p, 8192, PROT_READ | PROT_WRITE) == 0,
               "mprotect on a full mapping still works");
        munmap(p, 8192);
    }
    aurora_handle_close(shr);
    aurora_handle_close(nomap);
    close(shm);

    /* ioctl needs CONTROL. */
    int nc = aurora_handle_dup(0, RD | WR, 0);
    int n;
    EXPECT(ERR(ioctl(nc, FIONREAD, &n)) == -EACCES, "ioctl without CONTROL errno=%d", errno);
    aurora_handle_close(nc);

    /* spawn: only handles with TRANSFER go to the child, with their rights. */
    int keep = dup(fd), drop = dup(fd);
    aurora_handle_reduce(keep, RD | XFER);
    aurora_handle_reduce(drop, RD | WR | DUPR);
    int vals[2] = { keep, drop };
    EXPECT(spawn_probe(vals, 2) == 1, "spawn inherits only transferable handles");
    /* the child sees keep with RD|XFER only: probe writes rights as status bits */
    char kbuf[16];
    snprintf(kbuf, sizeof kbuf, "%d", keep);
    char *argv[] = { "captest", "rightsof", kbuf, NULL };
    pid_t pid;
    int st = -1;
    if (!posix_spawn(&pid, "/system/bin/captest", NULL, NULL, argv, environ))
        st = wait_status(pid);
    EXPECT(st == (int)(RD | XFER), "inherited rights in the child: %d", st);
    /* fork copies the table; reductions in the child stay there */
    pid = fork();
    if (pid == 0) {
        aurora_handle_reduce(fd, 0);
        _exit(rights_of(fd) == 0 ? 0 : 1);
    }
    EXPECT(wait_status(pid) == 0 && rights_of(fd) == ALL, "fork child's reduction is its own");
    close(keep);
    close(drop);
    aurora_handle_close(up);
    close(pd);
    close(pd3);
    close(30);
    close(fd);
    unlink("/tmp/cap_rights.dat");
    return finish("");
}

/* ---- ipc: passing handles over local sockets -------------------------------------- */

static int t_ipc(void)
{
    begin("ipc");
    int sv[2];
    EXPECT(aurora_socketpair(sv, 0) == 0, "socketpair");
    int fd = scratch_file("/tmp/cap_ipc.dat");
    /* sent with a mask: the receiver gets rights & mask */
    int hs[2] = { fd, fd };
    uint32_t masks[2] = { RD | XFER, ALL };
    EXPECT(hsend(sv[0], hs, masks, 2) == 1, "send errno=%d", errno);
    int got[4] = { -1, -1, -1, -1 };
    uint32_t gr[4] = { 0 };
    unsigned n = 4;
    EXPECT(hrecv(sv[1], got, gr, &n) == 1 && n == 2, "recv n=%u errno=%d", n, errno);
    EXPECT((got[0] & AURORA_HANDLE_TAG) && gr[0] == (RD | XFER) && rights_of(got[0]) == (RD | XFER),
           "masked handle: %x", rights_of(got[0]));
    EXPECT(gr[1] == ALL && rights_of(got[1]) == ALL, "unmasked: %x", gr[1]);
    char c;
    EXPECT(ERR(write(got[0], "x", 1)) == -EACCES && pread(got[0], &c, 1, 0) == 1, "received READ-only handle");
    /* passing it on with ALL does not raise it */
    hs[0] = got[0];
    masks[0] = ALL;
    EXPECT(hsend(sv[0], hs, masks, 1) == 1, "resend");
    n = 4;
    EXPECT(hrecv(sv[1], got + 2, gr + 2, &n) == 1 && n == 1 && rights_of(got[2]) == (RD | XFER),
           "re-sent with ALL: %x", rights_of(got[2]));
    /* without TRANSFER it cannot leave */
    aurora_handle_reduce(got[2], RD);
    hs[0] = got[2];
    EXPECT(ERR(hsend(sv[0], hs, NULL, 1)) == -EACCES, "send without TRANSFER errno=%d", errno);
    int plain = got[2] & 0xff;
    EXPECT(ERR(aurora_sendmsg(sv[0], "m", 1, &plain, 1, 0)) == -EACCES, "1.x sendmsg without TRANSFER");
    /* 1.x sendmsg/recvmsg carry rights too */
    int r2 = dup(fd);
    aurora_handle_reduce(r2, RD | XFER);
    EXPECT(aurora_sendmsg(sv[0], "m", 1, &r2, 1, 0) == 1, "1.x sendmsg errno=%d", errno);
    char b[4];
    int rfd = -1;
    unsigned rn = 1, of = 0;
    EXPECT(aurora_recvmsg(sv[1], b, sizeof b, &rfd, &rn, 0, &of) == 1 && rn == 1 && rfd >= 0 && rfd < 64,
           "1.x recvmsg");
    EXPECT(rights_of(rfd) == (RD | XFER), "1.x recvmsg keeps the reduced rights: %x", rights_of(rfd));
    /* a forged value cannot be sent */
    hs[0] = (int)(AURORA_HANDLE_TAG | 0x1234500 | 5);
    EXPECT(ERR(hsend(sv[0], hs, NULL, 1)) == -EBADF, "forged value send errno=%d", errno);
    /* across processes: a child receives only what was sent */
    pid_t pid = fork();
    if (pid == 0) {
        close(sv[0]);
        int cg[2];
        uint32_t cr[2];
        unsigned cn = 2;
        if (hrecv(sv[1], cg, cr, &cn) != 1 || cn != 1)
            _exit(10);
        char x;
        if (pread(cg[0], &x, 1, 1) != 1 || x != '1')
            _exit(11);
        if (write(cg[0], "x", 1) >= 0 || errno != EACCES)
            _exit(12);
        if (aurora_handle_dup(cg[0], ALL, 0) >= 0 || errno != EACCES)
            _exit(13);
        _exit(0);
    }
    int sendme = aurora_handle_dup(fd, RD, 0); /* no DUP, no TRANSFER for the receiver... */
    aurora_handle_close(sendme);
    sendme = aurora_handle_dup(fd, RD | XFER, 0);
    hs[0] = sendme;
    EXPECT(hsend(sv[0], hs, NULL, 1) == 1, "send to child");
    int cst = wait_status(pid);
    EXPECT(cst == 0, "child with a READ-only handle: status %d", cst);
    close(sv[0]);
    close(sv[1]);
    for (int i = 0; i < 3; i++)
        aurora_handle_close(got[i]);
    close(r2);
    close(rfd);
    aurora_handle_close(sendme);
    close(fd);
    unlink("/tmp/cap_ipc.dat");
    return finish("");
}

/* ---- ring: prepare() checks the handle and its rights ------------------------------- */

static int t_ring(void)
{
    begin("ring");
    struct aring r;
    EXPECT(aring_queue_init(16, &r, 0) == 0, "ring setup errno=%d", errno);
    int fd = scratch_file("/tmp/cap_ring.dat");
    int ro = aurora_handle_dup(fd, RD, 0);
    int full = aurora_handle_dup(fd, ALL, 0);
    char buf[8] = { 0 };
    struct { int h; int op; int want; } cases[] = {
        { ro, AURORA_AIO_OP_READ, 4 },
        { ro, AURORA_AIO_OP_WRITE, -EACCES },
        { ro, AURORA_AIO_OP_FSYNC, -EACCES },
        { full, AURORA_AIO_OP_WRITE, 4 },
        { full, AURORA_AIO_OP_READ, 4 },
        { fd, AURORA_AIO_OP_READ, 4 },
        { (int)(AURORA_HANDLE_TAG | 0x2bcd00 | (unsigned)(value_of(ro) & 0xff)), AURORA_AIO_OP_READ, -EBADF },
        { 63, AURORA_AIO_OP_READ, -EBADF },
    };
    int ncase = (int)(sizeof cases / sizeof cases[0]);
    for (int i = 0; i < ncase; i++) {
        struct aurora_aio_sqe *s = aring_get_sqe(&r);
        if (cases[i].op == AURORA_AIO_OP_READ)
            aring_prep_read(s, cases[i].h, buf, 4, 0);
        else if (cases[i].op == AURORA_AIO_OP_WRITE)
            aring_prep_write(s, cases[i].h, "ABCD", 4, 4);
        else
            aring_prep_fsync(s, cases[i].h);
        aring_sqe_set_data(s, (uint64_t)i);
    }
    EXPECT(aring_submit_and_wait(&r, (unsigned)ncase) >= 0, "submit errno=%d", errno);
    int seen = 0;
    for (int k = 0; k < ncase; k++) {
        struct aurora_aio_cqe *cq;
        if (aring_wait_cqe_timeout(&r, &cq, 2000000000ll) < 0)
            break;
        int i = (int)cq->user_data;
        if (i >= 0 && i < ncase) {
            EXPECT(cq->res == cases[i].want, "case %d: res %d want %d", i, cq->res, cases[i].want);
            seen++;
        }
        aring_cqe_seen(&r, cq);
    }
    EXPECT(seen == ncase, "completions %d/%d", seen, ncase);
    char chk[8] = { 0 };
    EXPECT(pread(fd, chk, 8, 0) == 8 && !memcmp(chk + 4, "ABCD", 4), "only the full handle wrote: %.8s", chk);
    /* A ring cannot be reached through a reduced or stale value either. */
    struct aurora_aio_stats st;
    int rv = value_of(r.fd);
    EXPECT(rv > 0 && aring_sys_stats(rv, &st) == 0, "ring by handle value");
    aring_queue_exit(&r);
    EXPECT(aring_sys_stats(rv, &st) < 0, "ring by a closed value");
    aurora_handle_close(ro);
    aurora_handle_close(full);
    close(fd);
    unlink("/tmp/cap_ring.dat");
    return finish("");
}

/* ---- device: MMIO, IRQ and DMA handles on the capstub test device --------------------- */

static int t_device(void)
{
    begin("device");
    int dev = aurora_device_open("capstub", 0);
    EXPECT(dev >= 0, "device_open errno=%d", errno);
    if (dev < 0)
        return finish("no capstub");
    EXPECT(ERR(aurora_device_open("nosuch", 0)) == -ENODEV, "unknown device errno=%d", errno);
    struct aurora_handle_info in;
    EXPECT(aurora_handle_info(dev, &in) == 0 && in.kind == AURORA_HK_DEVICE && in.rights == ALL, "device info");

    /* MMIO: map the register page, the device sees our write. */
    int mm = aurora_device_mmio(dev, 0, 0);
    EXPECT(mm >= 0 && aurora_handle_info(mm, &in) == 0 && (in.flags & AURORA_HINFO_MMIO) && in.size == 4096,
           "mmio handle errno=%d", errno);
    EXPECT(ERR(aurora_device_mmio(dev, 5, 0)) == -EINVAL, "bad MMIO index");
    volatile uint32_t *reg = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, mm, 0);
    EXPECT(reg != MAP_FAILED, "map mmio errno=%d", errno);
    if (reg != MAP_FAILED) {
        reg[0] = 0x12345678u;
        EXPECT((uint32_t)ioctl(dev, AURORA_CAPSTUB_MMIO_READ, 0) == 0x12345678u, "device register");
        munmap((void *)reg, 4096);
    }

    /* IRQ: fire, read the count; nonblocking; poll; the ring waits for it. */
    int irq = aurora_device_irq(dev, 0, 0);
    EXPECT(irq >= 0, "irq handle errno=%d", errno);
    EXPECT(ioctl(dev, AURORA_CAPSTUB_FIRE, 3) == 0, "fire");
    uint64_t cnt = 0;
    EXPECT(read(irq, &cnt, 8) == 8 && cnt == 3, "irq count %llu", (unsigned long long)cnt);
    int irqnb = aurora_device_irq(dev, 0, O_NONBLOCK);
    EXPECT(ERR(read(irqnb, &cnt, 8)) == -EAGAIN, "nothing pending errno=%d", errno);
    struct pollfd pf = { irq, POLLIN, 0 };
    EXPECT(poll(&pf, 1, 0) == 0, "poll idle");
    ioctl(dev, AURORA_CAPSTUB_FIRE, 1);
    EXPECT(poll(&pf, 1, 0) == 1 && (pf.revents & POLLIN), "poll pending");
    EXPECT(write(irq, &cnt, 8) == 8, "acknowledge");
    EXPECT(read(irq, &cnt, 8) == 8 && cnt == 1, "irq count 1");
    struct aring r;
    if (aring_queue_init(4, &r, 0) == 0) {
        uint64_t rc = 0;
        struct aurora_aio_sqe *s = aring_get_sqe(&r);
        aring_prep_read(s, irq, &rc, 8, AURORA_AIO_OFF_CURRENT);
        aring_submit(&r);
        struct aurora_aio_cqe *cq;
        EXPECT(aring_wait_cqe_timeout(&r, &cq, 50000000ll) < 0, "ring read parks until the IRQ");
        ioctl(dev, AURORA_CAPSTUB_FIRE, 2);
        int w = aring_wait_cqe_timeout(&r, &cq, 2000000000ll);
        EXPECT(w == 0 && cq->res == 8 && rc == 2, "ring IRQ wait: res %d count %llu", w ? w : cq->res,
               (unsigned long long)rc);
        if (!w)
            aring_cqe_seen(&r, cq);
        aring_queue_exit(&r);
    }

    /* DMA: the device writes into our buffer through its domain, never outside. */
    int dma = aurora_device_dma(dev, 8192, 0);
    EXPECT(dma >= 0 && aurora_handle_info(dma, &in) == 0 && (in.flags & AURORA_HINFO_DMA) && in.size == 8192,
           "dma handle errno=%d", errno);
    uint64_t da = in.dma_addr;
    volatile uint32_t *buf = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, dma, 0);
    EXPECT(buf != MAP_FAILED, "map dma");
    struct aurora_capstub_dma d = { da + 4100, 0x5A5A1234u, 0 };
    EXPECT(ioctl(dev, AURORA_CAPSTUB_DMA_WRITE, &d) == 0, "device DMA into the buffer errno=%d", errno);
    if (buf != MAP_FAILED)
        EXPECT(buf[4100 / 4] == 0x5A5A1234u, "DMA data visible: %x", buf[4100 / 4]);
    d.dma_addr = da + 8192;
    EXPECT(ERR(ioctl(dev, AURORA_CAPSTUB_DMA_WRITE, &d)) == -EFAULT, "DMA past the buffer blocked");
    d.dma_addr = da - 4096;
    EXPECT(ERR(ioctl(dev, AURORA_CAPSTUB_DMA_WRITE, &d)) == -EFAULT, "DMA before the buffer blocked");
    if (buf != MAP_FAILED)
        munmap((void *)buf, 8192);
    aurora_handle_close(dma);
    d.dma_addr = da + 4;
    EXPECT(ERR(ioctl(dev, AURORA_CAPSTUB_DMA_WRITE, &d)) == -EFAULT, "DMA after the buffer was released");

    /* Derived handles never exceed the device handle. */
    int weak = aurora_handle_dup(dev, CTL | DUPR, 0);
    int wm = aurora_device_mmio(weak, 0, 0);
    EXPECT(wm >= 0 && rights_of(wm) == DUPR, "derived MMIO rights: %x", rights_of(wm));
    EXPECT(mmap(NULL, 4096, PROT_READ, MAP_SHARED, wm, 0) == MAP_FAILED && errno == EACCES, "map without MAP");
    int wi = aurora_device_irq(weak, 0, 0);
    EXPECT(ERR(read(wi, &cnt, 8)) == -EACCES, "IRQ wait without READ");
    aurora_handle_reduce(weak, DUPR);
    EXPECT(ERR(aurora_device_irq(weak, 0, 0)) == -EACCES && ERR(ioctl(weak, AURORA_CAPSTUB_FIRE, 1)) == -EACCES,
           "no CONTROL: no derived handles, no ioctl");
    EXPECT(ERR(aurora_device_mmio(irq, 0, 0)) == -EACCES, "an IRQ handle has no CONTROL");
    EXPECT(ERR(aurora_device_mmio(0, 0, 0)) == -EINVAL, "a terminal handle is not a device");

    /* Policy: minting needs root; a handed-over handle works for anyone. */
    int sv[2];
    aurora_socketpair(sv, 0);
    pid_t pid = fork();
    if (pid == 0) {
        if (setuid(1000) != 0)
            _exit(20);
        if (aurora_device_open("capstub", 0) >= 0 || errno != EPERM)
            _exit(21);
        int hs[1];
        uint32_t rr[1];
        unsigned n = 1;
        if (hrecv(sv[1], hs, rr, &n) != 1 || n != 1)
            _exit(22);
        int ci = aurora_device_irq(hs[0], 0, 0);
        if (ci < 0 || ioctl(hs[0], AURORA_CAPSTUB_FIRE, 5) != 0)
            _exit(23);
        uint64_t k = 0;
        if (read(ci, &k, 8) != 8 || k < 5)
            _exit(24);
        _exit(0);
    }
    int hs[1] = { dev };
    hsend(sv[0], hs, NULL, 1);
    EXPECT(wait_status(pid) == 0, "non-root child with a passed device handle");
    /* A sandboxed process cannot mint one, but keeps a granted one. */
    pid = fork();
    if (pid == 0) {
        struct aurora_sandbox sb;
        memset(&sb, 0, sizeof sb);
        struct aurora_handle_grant g[2] = { { dev, CTL, AURORA_HG_KEEP, 0 }, { 1, ALL, AURORA_HG_KEEP, 0 } };
        if (aurora_handle_sandbox(&sb, g, 2) != 0)
            _exit(30);
        if (aurora_device_open("capstub", 0) >= 0 || errno != EPERM)
            _exit(31);
        if (ioctl(dev, AURORA_CAPSTUB_FIRE, 1) != 0)
            _exit(32);
        if (aurora_device_mmio(dev, 0, 0) < 0)
            _exit(33);
        if (rights_of(dev) != CTL)
            _exit(34);
        _exit(0);
    }
    int sst = wait_status(pid);
    EXPECT(sst == 0, "sandboxed: cannot open, can use a granted handle: status %d", sst);
    close(sv[0]);
    close(sv[1]);
    char extra[64];
    snprintf(extra, sizeof extra, "dma_addr=0x%llx", (unsigned long long)da);
    aurora_handle_close(wm);
    aurora_handle_close(wi);
    aurora_handle_close(weak);
    aurora_handle_close(irqnb);
    aurora_handle_close(irq);
    aurora_handle_close(mm);
    aurora_handle_close(dev);
    return finish(extra);
}

/* ---- sandbox: built from handles, holds only what was granted ----------------------- */

static int t_sandbox(void)
{
    begin("sandbox");
    mkdir("/tmp/capbox", 0755);
    int secret = scratch_file("/tmp/cap_secret.dat");
    char sarg[16];
    snprintf(sarg, sizeof sarg, "%d", secret);
    /* via the `sandbox` tool: the child holds 0-2 only, then 0-2 + --keep */
    for (int k = 0; k < 2; k++) {
        char *a0[] = { "sandbox", "--rw", "/tmp/capbox", "captest", "sbchild", sarg, NULL };
        char *a1[] = { "sandbox", "--rw", "/tmp/capbox", "--keep", sarg, "captest", "sbchild", sarg, NULL };
        pid_t pid;
        int st = -1;
        if (!posix_spawn(&pid, "/system/bin/sandbox", NULL, NULL, k ? a1 : a0, environ))
            st = wait_status(pid);
        EXPECT(st == (k ? 1 : 0), "%s: sandboxed child status %d", k ? "--keep" : "default", st);
    }
    /* direct: grants beyond a directory handle's rights are refused */
    pid_t pid = fork();
    if (pid == 0) {
        int d = open("/tmp/capbox", O_RDONLY | O_DIRECTORY);
        if (d < 0 || !(rights_of(d) & WR))
            _exit(40);
        int rd = aurora_handle_dup(d, RD | XFER, 0);
        struct aurora_sandbox sb;
        memset(&sb, 0, sizeof sb);
        struct aurora_handle_grant g[2] = { { rd, RD | WR, AURORA_HG_DIR, 0 }, { 1, ALL, AURORA_HG_KEEP, 0 } };
        if (aurora_handle_sandbox(&sb, g, 2) == 0 || errno != EPERM)
            _exit(41); /* write grant from a read-only handle */
        g[0].handle = d;
        g[0].rights = RD;
        aurora_handle_reduce(d, RD | WR); /* no TRANSFER: cannot be granted */
        if (aurora_handle_sandbox(&sb, g, 2) == 0 || errno != EPERM)
            _exit(42);
        sb.ndirs = 1;
        if (aurora_handle_sandbox(&sb, g, 2) == 0 || errno != EINVAL)
            _exit(43); /* path grants only from handles */
        sb.ndirs = 0;
        g[0].handle = rd;
        g[0].rights = RD;
        g[1].rights = WR; /* keep stdout write-only */
        if (aurora_handle_sandbox(&sb, g, 2) != 0)
            _exit(44);
        if (rights_of(1) != WR || rights_of(d) != 0xdead || rights_of(rd) != 0xdead || rights_of(0) != 0xdead)
            _exit(45); /* only stdout survived, reduced */
        int f = open("/tmp/capbox/inside.txt", O_RDONLY | O_CREAT, 0600);
        if (f >= 0 || errno != EACCES)
            _exit(46); /* read-only grant: no create */
        if (open("/tmp", O_RDONLY | O_DIRECTORY) >= 0)
            _exit(47);
        int again = open("/tmp/capbox", O_RDONLY | O_DIRECTORY);
        if (again < 0 || (rights_of(again) & WR))
            _exit(48); /* inside the sandbox the policy mints READ only */
        _exit(0);
    }
    int st = wait_status(pid);
    EXPECT(st == 0, "direct SYS_HANDLE_SANDBOX checks: status %d", st);
    close(secret);
    unlink("/tmp/cap_secret.dat");
    return finish("");
}

/* Inside `sandbox`: exit 0 when it holds exactly 0-2 and not secret, 1 when
 * it also holds secret (--keep), 2 otherwise. */
static int sbchild(int secret)
{
    int extra = 0;
    for (int i = 3; i < 64; i++)
        if (i != secret && fcntl(i, F_GETFD) >= 0)
            extra++;
    bool std = fcntl(0, F_GETFD) >= 0 && fcntl(1, F_GETFD) >= 0 && fcntl(2, F_GETFD) >= 0;
    bool has = fcntl(secret, F_GETFD) >= 0;
    int f = open("/tmp/capbox/in.txt", O_RDWR | O_CREAT, 0600); /* the grant works */
    bool grant = f >= 0;
    if (f >= 0)
        close(f);
    bool denied = open("/tmp/cap_secret.dat", O_RDONLY) < 0 && errno == EACCES;
    printf("sbchild: extra=%d std=%d secret=%d grant=%d denied=%d\n", extra, std, has, grant, denied);
    if (extra || !std || !grant || !denied)
        return 2;
    return has ? 1 : 0;
}

/* ---- garbage: random handle calls checked against a model --------------------------- */

#define GMAX 48
struct gh {
    int v;          /* handle value */
    uint32_t rights;/* what it must have */
};

static int t_garbage(long iters)
{
    begin("garbage");
    struct gh hs[GMAX];
    int nh = 0;
    int sv[2];
    aurora_socketpair(sv, O_NONBLOCK);
    int base[4];
    base[0] = scratch_file("/tmp/cap_g.dat");
    base[1] = aurora_shm_create(4096, 0);
    pipe(base + 2);
    for (int i = 0; i < 4; i++) {
        hs[nh].v = value_of(base[i]);
        hs[nh].rights = rights_of(base[i]);
        nh++;
    }
    int dead[64], ndead = 0;
    long ops = 0, viol = 0, forged = 0;
    uint64_t t0 = aurora_uptime_ms();
    for (long it = 0; it < iters; it++) {
        uint32_t x = rnd32();
        int i = nh ? (int)(rnd32() % (unsigned)nh) : 0;
        uint32_t mask = rnd32() & ALL;
        ops++;
        switch (x % 8) {
        case 0: /* dup */
            if (nh < GMAX) {
                int v = aurora_handle_dup(hs[i].v, mask, O_CLOEXEC);
                if (hs[i].rights & DUPR) {
                    if (v < 0) {
                        if (errno != EMFILE)
                            viol++;
                    } else {
                        hs[nh].v = v;
                        hs[nh].rights = hs[i].rights & mask;
                        nh++;
                    }
                } else if (v >= 0 || errno != EACCES) {
                    viol++;
                }
            }
            break;
        case 1: /* reduce */
            if (aurora_handle_reduce(hs[i].v, mask) != 0)
                viol++;
            hs[i].rights &= mask;
            break;
        case 2: /* close (keep the base objects) */
            if (i >= 4) {
                if (aurora_handle_close(hs[i].v) != 0)
                    viol++;
                if (ndead < 64)
                    dead[ndead++] = hs[i].v;
                hs[i] = hs[--nh];
            }
            break;
        case 3: { /* send to ourselves and receive */
            if (nh >= GMAX)
                break;
            int h1[1] = { hs[i].v };
            uint32_t m1[1] = { mask };
            long s = hsend(sv[0], h1, m1, 1);
            if (!(hs[i].rights & XFER)) {
                if (s >= 0 || errno != EACCES)
                    viol++;
                break;
            }
            if (s != 1) {
                viol++;
                break;
            }
            int g[1];
            uint32_t gr[1];
            unsigned n = 1;
            if (hrecv(sv[1], g, gr, &n) != 1 || n != 1) {
                viol++;
                break;
            }
            hs[nh].v = g[0];
            hs[nh].rights = hs[i].rights & mask;
            if (gr[0] != hs[nh].rights)
                viol++;
            nh++;
            break;
        }
        case 4: { /* forged or stale values */
            int v = ndead && (x & 0x100) ? dead[rnd32() % (unsigned)ndead]
                                         : (int)((rnd32() | AURORA_HANDLE_TAG) & 0x7fffffff);
            bool known = false;
            for (int k = 0; k < nh; k++)
                known |= hs[k].v == v;
            if (!known) {
                forged++;
                struct aurora_handle_info in;
                char c;
                if (aurora_handle_info(v, &in) == 0 || read(v, &c, 0) >= 0 || aurora_handle_reduce(v, 0) == 0)
                    viol++;
            }
            break;
        }
        case 5: { /* a call that needs a right */
            char c = 0;
            long rr = (x & 0x200) ? read(hs[i].v, &c, 0) : write(hs[i].v, &c, 0);
            uint32_t need = (x & 0x200) ? RD : WR;
            if (!(hs[i].rights & need) && rr >= 0)
                viol++;
            break;
        }
        default: { /* the model holds */
            uint32_t r = rights_of(hs[i].v);
            if (r != hs[i].rights)
                viol++;
            break;
        }
        }
    }
    for (int i = 0; i < nh; i++)
        if (rights_of(hs[i].v) != hs[i].rights)
            viol++;
    uint64_t ms = aurora_uptime_ms() - t0;
    EXPECT(viol == 0, "%ld model violations in %ld operations", viol, ops);
    for (int i = 4; i < nh; i++)
        aurora_handle_close(hs[i].v);
    for (int i = 0; i < 4; i++)
        close(base[i]);
    close(sv[0]);
    close(sv[1]);
    unlink("/tmp/cap_g.dat");
    char extra[96];
    snprintf(extra, sizeof extra, "ops=%ld forged=%ld ms=%llu", ops, forged, (unsigned long long)ms);
    return finish(extra);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: captest forge|rights|ipc|ring|device|sandbox|garbage [N]\n");
        return 2;
    }
    const char *t = argv[1];
    if (!strcmp(t, "probe")) {
        int n = 0;
        for (int i = 2; i < argc; i++) {
            struct aurora_handle_info in;
            n += aurora_handle_info(atoi(argv[i]), &in) == 0;
        }
        return n;
    }
    if (!strcmp(t, "rightsof") && argc > 2)
        return (int)(rights_of(atoi(argv[2])) & 0xff);
    if (!strcmp(t, "sbchild") && argc > 2)
        return sbchild(atoi(argv[2]));
    if (!strcmp(t, "forge"))
        return t_forge();
    if (!strcmp(t, "rights"))
        return t_rights();
    if (!strcmp(t, "ipc"))
        return t_ipc();
    if (!strcmp(t, "ring"))
        return t_ring();
    if (!strcmp(t, "device"))
        return t_device();
    if (!strcmp(t, "sandbox"))
        return t_sandbox();
    if (!strcmp(t, "garbage"))
        return t_garbage(argc > 2 ? atol(argv[2]) : 20000);
    fprintf(stderr, "captest: unknown test %s\n", t);
    return 2;
}
