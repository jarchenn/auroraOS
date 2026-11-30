/* 1.3 multi-user and sandboxing: system calls SYS_AUTH, SYS_ACCOUNT,
 * SYS_SANDBOX and SYS_AUDIT (numbers 260-263) and the checks the rest of
 * the system call layer makes (core/users.h, docs/security.md, D-1.3-*).
 *
 * Accounts live in /home/.aurora/accounts, read on every use (it is at
 * most 16 KiB) and replaced atomically on change. Passwords are checked
 * with Argon2id; the derivation runs with the big kernel lock released
 * (it takes hundreds of milliseconds and touches only its own memory), and
 * the account file is read again afterwards. Authentication attempts are
 * rate limited per key, and every attempt, denial and change is written to
 * the audit log (core/audit.c). */
#include "core/process.h"
#include "core/users.h"
#include "core/file.h"
#include "core/log.h"
#include "core/time.h"
#include "core/boot.h"
#include "core/spinlock.h"
#include "fs/crypt.h"
#include "lib/aes.h"
#include "kalloc.h"
#include "lib.h"

/* ---- account file ------------------------------------------------------------- */

static struct acct_db *db_load(void)
{
    struct acct_db *db = kmalloc(sizeof *db);
    char *buf = kmalloc(ACCT_FILE_MAX);
    if (!db || !buf) {
        kfree(db);
        kfree(buf);
        return NULL;
    }
    size_t len = 0;
    int r = vfs_read_file(ACCT_FILE, buf, ACCT_FILE_MAX, &len);
    if (r != VFS_OK)
        len = 0; /* no file yet (or unreadable): root only */
    acct_parse(buf, len, db);
    if (db->bad_lines)
        klog("users: %s: %u malformed lines ignored", ACCT_FILE, db->bad_lines);
    kfree(buf);
    return db;
}

static int ensure_dir(void)
{
    struct vfs_stat st;
    if (vfs_stat(ACCT_DIR, &st) == VFS_OK)
        return st.type == VFS_DIR ? VFS_OK : VFS_ENOTDIR;
    struct vfs_cred c = { 0, 0, 0700 };
    return vfs_mkdir_as(ACCT_DIR, &c);
}

static int db_save(const struct acct_db *db)
{
    int r = ensure_dir();
    if (r)
        return r;
    char *buf = kmalloc(ACCT_FILE_MAX);
    if (!buf)
        return AE_NOMEM;
    size_t len = acct_format(db, buf, ACCT_FILE_MAX);
    if (!len) {
        kfree(buf);
        return VFS_EFBIG;
    }
    struct vfs_stat st;
    if (vfs_stat(ACCT_FILE, &st) != VFS_OK) {
        struct vfs_cred c = { 0, 0, 0600 };
        int fd = vfs_open_as(ACCT_FILE, VFS_O_WRITE | VFS_O_CREATE, &c);
        if (fd >= 0)
            vfs_close(fd);
    }
    r = vfs_write_file(ACCT_FILE, buf, len);
    if (r == VFS_OK)
        r = vfs_chmod(ACCT_FILE, 0600);
    secure_zero(buf, ACCT_FILE_MAX);
    kfree(buf);
    return r;
}

/* ---- Argon2 with the big kernel lock released ---------------------------------- */

static const struct acct_hash dummy_hash = { true, ACCT_T_COST, ACCT_M_KIB, ACCT_LANES, { 0 }, { 0 } };

/* 1 match, 0 no match, negative error. h may be NULL (unknown account):
 * the same work is done against a hash that never matches. */
static int verify(const struct acct_hash *h, const char *pw, size_t len)
{
    struct acct_hash copy = h && h->set ? *h : dummy_hash;
    struct argon2_mem am;
    void *mem = crypt_kdf_mem_alloc(copy.m_kib, &am);
    if (!mem)
        return AE_NOMEM;
    int depth = bkl_release_all();
    bool ok = acct_verify(&copy, pw, len, &am);
    bkl_reacquire(depth);
    crypt_kdf_mem_free(mem);
    secure_zero(&copy, sizeof copy);
    return ok && h && h->set ? 1 : 0;
}

static int make_hash(struct acct_hash *h, const char *pw, size_t len)
{
    memset(h, 0, sizeof *h);
    h->t_cost = ACCT_T_COST;
    h->m_kib = ACCT_M_KIB;
    h->lanes = ACCT_LANES;
    crypt_random(h->salt, sizeof h->salt);
    struct argon2_mem am;
    void *mem = crypt_kdf_mem_alloc(h->m_kib, &am);
    if (!mem)
        return AE_NOMEM;
    int depth = bkl_release_all();
    bool ok = acct_hash_compute(h, pw, len, &am);
    bkl_reacquire(depth);
    crypt_kdf_mem_free(mem);
    return ok ? 0 : AE_INVAL;
}

/* ---- rate limiting ------------------------------------------------------------------ */

#define RL_SLOTS 32
#define RL_MAX_SHIFT 5 /* 1, 2, 4, 8, 16, 32 s */
static struct rl {
    char key[48];
    uint32_t fails;
    uint64_t until, used;
} rl[RL_SLOTS];

static struct rl *rl_get(const char *key)
{
    struct rl *free_slot = NULL, *oldest = NULL;
    uint64_t now = time_ms();
    for (int i = 0; i < RL_SLOTS; i++) {
        if (rl[i].key[0] && !strcmp(rl[i].key, key))
            return &rl[i];
        if (!rl[i].key[0] && !free_slot)
            free_slot = &rl[i];
        /* Reuse slots whose wait is over first. */
        if (rl[i].key[0] && rl[i].until <= now && (!oldest || rl[i].used < oldest->used))
            oldest = &rl[i];
    }
    struct rl *s = free_slot ? free_slot : oldest;
    if (!s) {
        s = &rl[0];
        for (int i = 1; i < RL_SLOTS; i++)
            if (rl[i].used < s->used)
                s = &rl[i];
    }
    memset(s, 0, sizeof *s);
    str_copy(s->key, key, sizeof s->key);
    return s;
}

/* Milliseconds until the key may try again (0 = now). */
static uint64_t rl_wait(const char *key)
{
    struct rl *s = rl_get(key);
    uint64_t now = time_ms();
    s->used = now;
    return s->until > now ? s->until - now : 0;
}

static void rl_fail(const char *key)
{
    struct rl *s = rl_get(key);
    s->fails++;
    uint32_t shift = s->fails - 1 > RL_MAX_SHIFT ? RL_MAX_SHIFT : s->fails - 1;
    s->until = time_ms() + (1000ull << shift);
    s->used = time_ms();
}

static void rl_ok(const char *key)
{
    struct rl *s = rl_get(key);
    s->fails = 0;
    s->until = 0;
}

/* ---- helpers --------------------------------------------------------------------- */

static const char *uname_of(struct acct_db *db, uint32_t uid, char *buf, size_t cap)
{
    struct account *a = db ? acct_find_uid(db, uid) : NULL;
    if (a)
        return a->name;
    k_snprintf(buf, cap, "uid%u", uid);
    return buf;
}

static int copy_secret(struct process *p, uint64_t u, char *out, size_t cap, size_t *len)
{
    int r = copy_string_from_user(p, u, out, cap);
    if (r < 0)
        return r == AE_INVAL ? AE_INVAL : r;
    *len = strlen(out);
    return *len == 0 || *len > ACCT_PASS_MAX ? AE_INVAL : 0;
}

static void set_creds(struct process *p, const struct account *a)
{
    p->uid = a->uid;
    p->gid = a->gid;
}

/* ---- SYS_AUTH ----------------------------------------------------------------------- */

long sys_auth(struct process *p, uint64_t op, uint64_t uuser, uint64_t upass, uint64_t uout)
{
    static const char *const what[] = { "login", "su", "sudo" };
    if (op > AURORA_AUTH_SUDO)
        return AE_INVAL;
    char caller[24];
    if (p->sb) {
        audit_event("%s fail reason=sandbox uid=%u pid=%d prog=%s", op == AURORA_AUTH_LOGIN ? "login" : "elevate",
                    p->uid, p->pid, p->name);
        return AE_PERM;
    }
    char name[ACCT_NAME_MAX + 2] = "";
    char pass[ACCT_PASS_MAX + 2];
    size_t plen = 0;
    int r;
    if (op != AURORA_AUTH_SUDO) {
        r = copy_string_from_user(p, uuser, name, sizeof name);
        if (r < 0)
            return r;
    }
    if (op == AURORA_AUTH_LOGIN && p->uid != 0) {
        audit_event("login fail reason=not-root user=%s uid=%u pid=%d prog=%s", acct_valid_name(name) ? name : "?",
                    p->uid, p->pid, p->name);
        return AE_PERM;
    }
    bool need_pass = !(op == AURORA_AUTH_SU && p->uid == 0) && !(op == AURORA_AUTH_SUDO && p->uid == 0);
    if (need_pass) {
        r = copy_secret(p, upass, pass, sizeof pass, &plen);
        if (r)
            return r;
    }
    struct acct_db *db = db_load();
    if (!db) {
        secure_zero(pass, sizeof pass);
        return AE_NOMEM;
    }
    const char *cname = uname_of(db, p->uid, caller, sizeof caller);
    char cname_copy[ACCT_NAME_MAX + 1];
    str_copy(cname_copy, cname, sizeof cname_copy);
    struct account *target;
    if (op == AURORA_AUTH_SUDO)
        target = acct_find_uid(db, p->uid);
    else
        target = acct_valid_name(name) ? acct_find(db, name) : NULL;
    char tname[ACCT_NAME_MAX + 1];
    str_copy(tname, target ? target->name : (acct_valid_name(name) ? name : "?"), sizeof tname);
    /* Becoming root is an elevation; everything else is a login or a user switch. */
    bool elevation = op == AURORA_AUTH_SUDO || (op == AURORA_AUTH_SU && target && target->uid == 0);
    const char *ev = op == AURORA_AUTH_LOGIN ? "login" : elevation ? "elevate" : "su";
    char key[48];
    if (op == AURORA_AUTH_LOGIN)
        k_snprintf(key, sizeof key, "login:%s", tname);
    else
        k_snprintf(key, sizeof key, "uid:%u", p->uid);

    if (!need_pass) {
        /* Root switching users: no password, still recorded. */
        long res = 0;
        if (op == AURORA_AUTH_SU) {
            if (!target) {
                audit_event("su fail reason=no-such-user user=%s from=%s pid=%d", tname, cname_copy, p->pid);
                res = AE_ACCES;
            } else {
                audit_event("su ok method=root from=%s to=%s uid=%u pid=%d", cname_copy, target->name, target->uid,
                            p->pid);
                set_creds(p, target);
            }
        }
        if (!res && uout && target) {
            struct aurora_account pub;
            acct_public(target, &pub);
            res = copy_to_user(p, uout, &pub, sizeof pub);
        }
        kfree(db);
        return res;
    }

    uint64_t wait = rl_wait(key);
    if (wait) {
        audit_event("%s fail method=%s reason=rate-limited user=%s from=%s pid=%d wait_ms=%llu", ev, what[op], tname,
                    cname_copy, p->pid, (unsigned long long)wait);
        secure_zero(pass, sizeof pass);
        kfree(db);
        return AE_AGAIN;
    }
    if (op == AURORA_AUTH_SUDO && target && !(target->flags & AURORA_ACCT_ADMIN)) {
        rl_fail(key);
        audit_event("elevate fail method=sudo reason=not-admin user=%s uid=%u pid=%d", tname, p->uid, p->pid);
        secure_zero(pass, sizeof pass);
        kfree(db);
        return AE_PERM;
    }
    struct acct_hash h;
    bool have = target && target->pw.set;
    if (have)
        h = target->pw;
    uint32_t want_uid = target ? target->uid : 0;
    kfree(db);
    db = NULL;
    r = verify(have ? &h : NULL, pass, plen); /* the lock is released in here */
    secure_zero(pass, sizeof pass);
    secure_zero(&h, sizeof h);
    if (r < 0)
        return r;
    /* Read the file again: it may have changed while the lock was free. */
    db = db_load();
    if (!db)
        return AE_NOMEM;
    target = have ? acct_find_uid(db, want_uid) : NULL;
    if (r == 1 && (!target || strcmp(target->name, tname)))
        r = 0;
    if (r != 1) {
        rl_fail(key);
        audit_event("%s fail method=%s reason=%s user=%s from=%s pid=%d", ev, what[op],
                    !have ? (target || acct_find(db, tname) ? "locked" : "no-such-user") : "bad-password", tname,
                    cname_copy, p->pid);
        kfree(db);
        return AE_ACCES;
    }
    rl_ok(key);
    long res = 0;
    if (op == AURORA_AUTH_LOGIN) {
        audit_event("login ok user=%s uid=%u by=%s pid=%d", target->name, target->uid, p->name, p->pid);
    } else if (op == AURORA_AUTH_SU) {
        audit_event("%s ok method=su from=%s to=%s uid=%u pid=%d", ev, cname_copy, target->name, target->uid, p->pid);
        set_creds(p, target);
    } else {
        audit_event("elevate ok method=sudo user=%s uid=%u pid=%d", target->name, target->uid, p->pid);
        p->uid = 0;
        p->gid = 0;
    }
    if (uout) {
        struct aurora_account pub;
        acct_public(target, &pub);
        res = copy_to_user(p, uout, &pub, sizeof pub);
    }
    kfree(db);
    return res;
}

/* ---- SYS_ACCOUNT ---------------------------------------------------------------------- */

static int read_req(struct process *p, uint64_t u, struct aurora_account_req *req)
{
    int r = copy_from_user(p, req, u, sizeof *req);
    if (r)
        return r;
    req->name[sizeof req->name - 1] = 0;
    req->password[sizeof req->password - 1] = 0;
    req->old_password[sizeof req->old_password - 1] = 0;
    return 0;
}

static long acct_add(struct process *p, uint64_t uarg)
{
    struct aurora_account_req req;
    int r = read_req(p, uarg, &req);
    if (r)
        return r;
    size_t plen = strlen(req.password);
    if (!acct_valid_name(req.name) || plen == 0 || plen > ACCT_PASS_MAX || (req.flags & ~AURORA_ACCT_ADMIN)) {
        secure_zero(&req, sizeof req);
        return AE_INVAL;
    }
    struct acct_hash h;
    r = make_hash(&h, req.password, plen);
    secure_zero(req.password, sizeof req.password);
    if (r)
        return r;
    struct acct_db *db = db_load();
    if (!db)
        return AE_NOMEM;
    long res;
    if (acct_find(db, req.name)) {
        res = VFS_EEXIST;
    } else if (db->n >= ACCT_MAX) {
        res = VFS_ENOSPC;
    } else {
        uint32_t uid = acct_next_uid(db);
        struct account *a = &db->a[db->n];
        memset(a, 0, sizeof *a);
        str_copy(a->name, req.name, sizeof a->name);
        a->uid = a->gid = uid;
        a->flags = req.flags & AURORA_ACCT_ADMIN;
        k_snprintf(a->home, sizeof a->home, "/home/%s", req.name);
        a->pw = h;
        db->n++;
        res = uid ? db_save(db) : VFS_ENOSPC;
        if (res == 0) {
            struct vfs_stat st;
            struct vfs_cred c = { uid, uid, 0700 };
            int hr = vfs_stat(a->home, &st) == VFS_OK ? 0 : vfs_mkdir_as(a->home, &c);
            int qr = 0;
            if (req.quota)
                qr = vfs_quota_set(uid, req.quota);
            audit_event("account add user=%s uid=%u admin=%d home=%s%s quota=%llu%s by=uid%u pid=%d", a->name, uid,
                        a->flags & AURORA_ACCT_ADMIN ? 1 : 0, a->home, hr ? "(not created)" : "",
                        (unsigned long long)req.quota, qr ? "(not set)" : "", p->uid, p->pid);
            res = uid;
        }
    }
    if (res < 0)
        audit_event("account add fail user=%s err=%ld by=uid%u pid=%d", req.name, res, p->uid, p->pid);
    secure_zero(&h, sizeof h);
    kfree(db);
    return res;
}

static long acct_passwd(struct process *p, uint64_t uarg)
{
    struct aurora_account_req req;
    int r = read_req(p, uarg, &req);
    if (r)
        return r;
    size_t plen = strlen(req.password), olen = strlen(req.old_password);
    struct acct_db *db = db_load();
    if (!db) {
        secure_zero(&req, sizeof req);
        return AE_NOMEM;
    }
    struct account *a = req.name[0] ? (acct_valid_name(req.name) ? acct_find(db, req.name) : NULL)
                                    : acct_find_uid(db, p->uid);
    long res = 0;
    char key[48];
    k_snprintf(key, sizeof key, "uid:%u", p->uid);
    if (!a) {
        res = VFS_ENOENT;
    } else if (plen == 0 || plen > ACCT_PASS_MAX) {
        res = AE_INVAL;
    } else if (p->uid != 0 && a->uid != p->uid) {
        res = AE_PERM;
        audit_event("passwd fail reason=not-owner user=%s by=uid%u pid=%d", a->name, p->uid, p->pid);
    } else if (p->uid != 0) {
        uint64_t wait = rl_wait(key);
        if (wait) {
            audit_event("passwd fail reason=rate-limited user=%s pid=%d", a->name, p->pid);
            res = AE_AGAIN;
        } else {
            struct acct_hash h = a->pw;
            bool had = h.set;
            uint32_t uid = a->uid;
            kfree(db);
            db = NULL;
            int v = olen ? verify(had ? &h : NULL, req.old_password, olen) : 0;
            secure_zero(&h, sizeof h);
            if (v < 0) {
                res = v;
            } else if (v != 1) {
                rl_fail(key);
                audit_event("passwd fail reason=bad-password uid=%u pid=%d", uid, p->pid);
                res = AE_ACCES;
            } else {
                rl_ok(key);
            }
        }
    }
    if (res == 0) {
        kfree(db);
        struct acct_hash nh;
        r = make_hash(&nh, req.password, plen);
        db = r ? NULL : db_load();
        if (r) {
            res = r;
        } else if (!db) {
            res = AE_NOMEM;
        } else {
            a = req.name[0] ? acct_find(db, req.name) : acct_find_uid(db, p->uid);
            if (!a || (p->uid != 0 && a->uid != p->uid)) {
                res = VFS_ENOENT;
            } else {
                a->pw = nh;
                res = db_save(db);
                audit_event("passwd %s user=%s by=uid%u pid=%d", res ? "fail reason=save" : "ok", a->name, p->uid,
                            p->pid);
            }
        }
        secure_zero(&nh, sizeof nh);
    }
    secure_zero(&req, sizeof req);
    kfree(db);
    return res;
}

static long acct_delete(struct process *p, uint64_t uname)
{
    char name[ACCT_NAME_MAX + 2];
    int r = copy_string_from_user(p, uname, name, sizeof name);
    if (r < 0)
        return r;
    if (!acct_valid_name(name) || !strcmp(name, "root"))
        return AE_INVAL;
    struct acct_db *db = db_load();
    if (!db)
        return AE_NOMEM;
    struct account *a = acct_find(db, name);
    long res;
    if (!a || a->uid == 0) {
        res = a ? AE_INVAL : VFS_ENOENT;
    } else {
        uint32_t uid = a->uid;
        int i = (int)(a - db->a);
        memmove(&db->a[i], &db->a[i + 1], (size_t)(db->n - i - 1) * sizeof db->a[0]);
        db->n--;
        res = db_save(db);
        audit_event("account delete user=%s uid=%u %s by=uid%u pid=%d", name, uid, res ? "fail" : "ok", p->uid,
                    p->pid);
    }
    kfree(db);
    return res;
}

static uint32_t policy(void)
{
    uint32_t bits = 0;
#ifdef AURORA_TEST
    /* Test builds start a root session unless the command line asks for
     * the login screen (tools/users_test.py boots with `login`). Release
     * builds always show it. */
    if (!boot_option("login"))
        bits |= AURORA_POLICY_AUTOLOGIN;
#endif
    struct acct_db *db = db_load();
    if (db) {
        for (int i = 0; i < db->n; i++)
            if (db->a[i].uid != 0 && db->a[i].pw.set)
                bits |= AURORA_POLICY_HAVE_USERS;
        kfree(db);
    }
    return bits;
}

long sys_account(struct process *p, uint64_t op, uint64_t uarg, uint64_t ubuf, uint64_t len)
{
    switch (op) {
    case AURORA_ACCT_LIST: {
        struct acct_db *db = db_load();
        if (!db)
            return AE_NOMEM;
        long n = db->n;
        for (int i = 0; i < db->n && (uint64_t)i < len; i++) {
            struct aurora_account pub;
            acct_public(&db->a[i], &pub);
            int r = copy_to_user(p, ubuf + (uint64_t)i * sizeof pub, &pub, sizeof pub);
            if (r) {
                n = r;
                break;
            }
        }
        kfree(db);
        return n;
    }
    case AURORA_ACCT_ADD:
    case AURORA_ACCT_DELETE:
        if (p->uid != 0 || p->sb) {
            audit_event("account %s fail reason=%s uid=%u pid=%d", op == AURORA_ACCT_ADD ? "add" : "delete",
                        p->sb ? "sandbox" : "not-root", p->uid, p->pid);
            return AE_PERM;
        }
        return op == AURORA_ACCT_ADD ? acct_add(p, uarg) : acct_delete(p, uarg);
    case AURORA_ACCT_PASSWD:
        if (p->sb) {
            audit_event("passwd fail reason=sandbox uid=%u pid=%d", p->uid, p->pid);
            return AE_PERM;
        }
        return acct_passwd(p, uarg);
    case AURORA_ACCT_POLICY: return (long)policy();
    default: return AE_INVAL;
    }
}

/* ---- SYS_AUDIT ------------------------------------------------------------------------ */

/* User events: 20 per minute per uid for non-root callers, so a flood
 * cannot rotate the evidence out of the log quickly. */
#define USER_EVENTS_PER_MIN 20
static struct { uint32_t uid; uint32_t count; uint64_t window; } user_rate[16];

static bool user_event_ok(uint32_t uid)
{
    if (uid == 0)
        return true;
    uint64_t now = time_ms() / 60000;
    int slot = (int)(uid % ARRAY_LEN(user_rate));
    if (user_rate[slot].uid != uid || user_rate[slot].window != now) {
        user_rate[slot].uid = uid;
        user_rate[slot].window = now;
        user_rate[slot].count = 0;
    }
    return ++user_rate[slot].count <= USER_EVENTS_PER_MIN;
}

long sys_audit(struct process *p, uint64_t op, uint64_t ubuf, uint64_t len)
{
    if (op == AURORA_AUDIT_STATS) {
        struct aurora_audit_stats st;
        audit_stats(&st);
        return copy_to_user(p, ubuf, &st, sizeof st);
    }
    if (op != AURORA_AUDIT_APPEND)
        return AE_INVAL;
    char text[160];
    if (len >= sizeof text)
        len = sizeof text - 1;
    int r = copy_from_user(p, text, ubuf, len);
    if (r)
        return r;
    text[len] = 0;
    if (!user_event_ok(p->uid))
        return AE_AGAIN;
    audit_event("user uid=%u pid=%d prog=%s%s msg=%s", p->uid, p->pid, p->name, p->sb ? " sandboxed=1" : "", text);
    return 0;
}

/* ---- sandboxes -------------------------------------------------------------------------- */

#define SB_DENIALS_LOGGED 64
static uint32_t next_sb_id;

static void sb_put(struct sandbox *s)
{
    while (s && --s->refs == 0) {
        struct sandbox *parent = s->parent;
        kfree(s);
        s = parent;
    }
}

void users_inherit(struct process *child, const struct process *parent)
{
    child->sb = parent ? parent->sb : NULL;
    if (child->sb)
        child->sb->refs++;
}

void users_release(struct process *p)
{
    sb_put(p->sb);
    p->sb = NULL;
}

static int deny(struct process *p, const char *op, const char *what)
{
    struct sandbox *s = p->sb;
    if (s->denials < SB_DENIALS_LOGGED)
        audit_event("sandbox deny op=%s %s sandbox=%u uid=%u pid=%d prog=%s", op, what, s->id, p->uid, p->pid,
                    p->name);
    else if (s->denials == SB_DENIALS_LOGGED)
        audit_event("sandbox deny sandbox=%u: further denials of this sandbox are not logged", s->id);
    s->denials++;
    return AE_ACCES;
}

static const char *acc_str(uint32_t a) { return a == 3 ? "rw" : a == 2 ? "w" : "r"; }

int users_walk(const struct process *p, const char *norm)
{
    if (p->uid == 0)
        return 0;
    char prefix[VFS_PATH_MAX + 1];
    size_t n = strlen(norm);
    /* Every proper ancestor: "/", "/a", "/a/b" for "/a/b/c". */
    for (size_t i = 0; i < n; i++) {
        if (norm[i] != '/' )
            continue;
        size_t l = i == 0 ? 1 : i;
        if (l >= sizeof prefix)
            break;
        memcpy(prefix, norm, l);
        prefix[l] = 0;
        if (i == 0 && n == 1)
            break;
        struct vfs_stat st;
        if (vfs_stat(prefix, &st) != VFS_OK || st.type != VFS_DIR)
            return 0; /* the operation itself reports ENOENT / ENOTDIR */
        unsigned bits = st.uid == p->uid ? (st.mode >> 6) & 7 : st.gid == p->gid ? (st.mode >> 3) & 7 : st.mode & 7;
        if (!(bits & 1))
            return AE_ACCES;
    }
    return 0;
}

int users_check_path(struct process *p, const char *op, const char *norm, uint32_t access)
{
    if (!p->sb || sb_allows(p->sb, norm, access))
        return 0;
    char what[VFS_PATH_MAX + 16];
    k_snprintf(what, sizeof what, "path=%s want=%s", norm, acc_str(access));
    return deny(p, op, what);
}

int users_check_entry(struct process *p, const char *op, const char *norm)
{
    if (audit_protected(norm) || !strcmp(norm, ACCT_DIR))
        return AE_PERM;
    if (!p->sb || sb_allows_entry(p->sb, norm))
        return 0;
    char what[VFS_PATH_MAX + 16];
    k_snprintf(what, sizeof what, "path=%s want=w", norm);
    return deny(p, op, what);
}

int users_check_modify(struct process *p, const char *op, const char *norm)
{
    if (audit_protected(norm))
        return AE_PERM;
    return users_check_path(p, op, norm, AURORA_SB_WRITE);
}

int users_check_open(struct process *p, const char *norm, uint32_t oflags)
{
    uint32_t acc = oflags & AURORA_O_ACCMODE;
    bool write = acc != AURORA_O_RDONLY || (oflags & AURORA_O_TRUNC);
    struct vfs_stat st;
    bool exists = vfs_stat(norm, &st) == VFS_OK;
    if (audit_protected(norm) && (write || (!exists && (oflags & AURORA_O_CREAT))))
        return AE_PERM; /* only the kernel writes the account file and the audit log */
    if (!p->sb)
        return 0;
    if (!exists && (oflags & AURORA_O_CREAT))
        return users_check_entry(p, "create", norm);
    uint32_t need = (acc != AURORA_O_WRONLY ? AURORA_SB_READ : 0) | (write ? AURORA_SB_WRITE : 0);
    return users_check_path(p, "open", norm, need ? need : AURORA_SB_READ);
}

int users_check_device(struct process *p, const char *norm)
{
    if (!p->sb || sb_allows_device(p->sb, norm))
        return 0;
    char what[VFS_PATH_MAX + 16];
    k_snprintf(what, sizeof what, "device=%s", norm);
    return deny(p, "open", what);
}

int users_check_exec(const struct process *cp, const char *norm)
{
    struct process *p = (struct process *)cp;
    int r = users_walk(p, norm);
    if (r)
        return r;
    return users_check_path(p, "exec", norm, AURORA_SB_READ);
}

int users_check_flag(struct process *p, const char *op, uint32_t flag)
{
    if (!p->sb || (p->sb->flags & flag) == flag)
        return 0;
    return deny(p, op, flag == AURORA_SB_NET ? "need=net" : flag == AURORA_SB_DISPLAY ? "need=display" : "need=ipc");
}

int users_check_priv(struct process *p, const char *op)
{
    if (!p->sb)
        return 0;
    deny(p, op, "need=unsandboxed");
    return AE_PERM;
}

bool users_may_signal(const struct process *p, const struct process *t)
{
    return !p->sb || sb_contains(p->sb, t->sb);
}

static long sandbox_enter(struct process *p, struct sandbox *s);

long sys_sandbox(struct process *p, uint64_t op, uint64_t uarg)
{
    if (op == AURORA_SB_GET) {
        struct aurora_sandbox out;
        sb_to_abi(p->sb, &out);
        return copy_to_user(p, uarg, &out, sizeof out);
    }
    if (op != AURORA_SB_APPLY)
        return AE_INVAL;
    struct aurora_sandbox *in = kmalloc(sizeof *in);
    struct sandbox *s = kmalloc(sizeof *s);
    if (!in || !s) {
        kfree(in);
        kfree(s);
        return AE_NOMEM;
    }
    long r = copy_from_user(p, in, uarg, sizeof *in);
    if (!r)
        r = sb_from_abi(in, s);
    kfree(in);
    if (r) {
        kfree(s);
        return r;
    }
    return sandbox_enter(p, s);
}

/* Narrow-only check, then p is in s (which it owns from now on). */
static long sandbox_enter(struct process *p, struct sandbox *s)
{
    if (p->sb && !sb_subset(s, p->sb)) {
        deny(p, "sandbox-widen", "grants outside the current sandbox");
        kfree(s);
        return AE_PERM;
    }
    s->refs = 1;
    s->id = ++next_sb_id;
    s->parent = p->sb; /* keeps the parent's reference */
    p->sb = s;
    char dirs[200] = "";
    for (uint32_t i = 0; i < s->ndirs; i++) {
        char one[140];
        k_snprintf(one, sizeof one, "%s%s:%s", i ? "," : "", s->dirs[i].path, acc_str(s->dirs[i].access));
        str_append(dirs, one, sizeof dirs);
    }
    audit_event("sandbox start sandbox=%u parent=%u uid=%u pid=%d prog=%s net=%d display=%d ipc=%d devs=%u dirs=%s",
                s->id, s->parent ? s->parent->id : 0, p->uid, p->pid, p->name, (s->flags & AURORA_SB_NET) ? 1 : 0,
                (s->flags & AURORA_SB_DISPLAY) ? 1 : 0, (s->flags & AURORA_SB_IPC) ? 1 : 0, s->ndevs,
                dirs[0] ? dirs : "-");
    return 0;
}

/* 2.0b: the sandbox rebuilt on handles (D-2.0b-5). Directory grants are
 * directory handles the caller holds, bounded by their rights; afterwards
 * the process holds only the handles it kept. Everything is checked before
 * anything changes. */
long sys_handle_sandbox(struct process *p, uint64_t usb, uint64_t ugrants, uint64_t n)
{
    if (n > AURORA_HG_MAX)
        return AE_INVAL;
    struct aurora_handle_grant g[AURORA_HG_MAX];
    if (n && copy_from_user(p, g, ugrants, n * sizeof g[0]))
        return AE_FAULT;
    struct aurora_sandbox *in = kmalloc(sizeof *in);
    struct sandbox *s = kmalloc(sizeof *s);
    long r = in && s ? 0 : AE_NOMEM;
    if (!r)
        r = copy_from_user(p, in, usb, sizeof *in);
    if (!r && in->ndirs)
        r = AE_INVAL; /* directories come from handles only */
    if (!r)
        r = sb_from_abi(in, s);
    kfree(in);
    uint32_t keep[PROC_MAX_FDS] = { 0 };
    bool kept[PROC_MAX_FDS] = { false };
    for (uint64_t i = 0; i < n && !r; i++) {
        int slot = proc_fd_slot(p, g[i].handle);
        if (g[i].reserved || !g[i].flags || (g[i].flags & ~(AURORA_HG_KEEP | AURORA_HG_DIR))) {
            r = AE_INVAL;
        } else if (slot < 0) {
            r = AE_BADF;
        } else if (g[i].flags & AURORA_HG_DIR) {
            const struct fdesc *e = &p->fds[slot];
            uint32_t want = g[i].rights & (AURORA_RIGHT_READ | AURORA_RIGHT_WRITE);
            if (e->f->kind != FK_DIR) {
                r = VFS_ENOTDIR;
            } else if (!want || s->ndirs >= AURORA_SB_DIRS) {
                r = AE_INVAL;
            } else if ((want & ~e->rights) || !(e->rights & AURORA_RIGHT_TRANSFER)) {
                if (p->sb)
                    deny(p, "sandbox-widen", "a grant beyond the handle's rights");
                r = AE_PERM;
            } else {
                str_copy(s->dirs[s->ndirs].path, e->f->path, sizeof s->dirs[0].path);
                s->dirs[s->ndirs++].access = ((want & AURORA_RIGHT_READ) ? AURORA_SB_READ : 0) |
                                             ((want & AURORA_RIGHT_WRITE) ? AURORA_SB_WRITE : 0);
            }
        }
        if (!r && (g[i].flags & AURORA_HG_KEEP)) {
            keep[slot] |= g[i].rights;
            kept[slot] = true;
        }
    }
    if (r) {
        kfree(s);
        return r;
    }
    r = sandbox_enter(p, s);
    if (r)
        return r;
    for (int i = 0; i < PROC_MAX_FDS; i++) {
        if (!p->fds[i].f)
            continue;
        if (kept[i])
            p->fds[i].rights &= keep[i];
        else
            proc_fd_close(p, i);
    }
    return 0;
}
