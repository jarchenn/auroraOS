#ifndef AURORA_USERS_H
#define AURORA_USERS_H
/* 1.3: accounts, password hashes, sandboxes and the audit log
 * (docs/security.md, D-1.3-*).
 *
 * The portable parts (account file parser and writer, PHC hash strings,
 * Argon2id verification, sandbox grant logic, the audit file writer over
 * the VFS) are compiled into the host tests too (tests/host/test_users.c).
 * The system calls that use them are in core/sys_users.c. */
#include "types.h"
#include "abi/aurora_abi.h"
#include "fs/vfs.h"
#include "lib/argon2.h"

/* ---- accounts (core/accounts.c) --------------------------------------------- */

#define ACCT_MAX 32
#define ACCT_NAME_MAX 31
#define ACCT_PASS_MAX 127
#define ACCT_SALT_LEN 16
#define ACCT_HASH_LEN 32
#define ACCT_FILE_MAX 16384
#define ACCT_HOME_MAX 63
#define ACCT_UID_FIRST 1000
#define ACCT_UID_LAST 59999
#define ACCT_NOBODY 65534

/* Default Argon2id cost of new hashes (RFC 9106 second recommendation's
 * shape with less memory; 1.7's disk key uses the same, D-1.3-3). */
#define ACCT_T_COST 3
#define ACCT_M_KIB (32u * 1024u)
#define ACCT_LANES 1
/* Bounds accepted from the file: a damaged or hostile file must not make
 * the kernel allocate more than this per check. */
#define ACCT_T_MAX 16
#define ACCT_M_MIN 8
#define ACCT_M_MAX (128u * 1024u)
#define ACCT_LANES_MAX 4

#define ACCT_DIR "/home/.aurora"
#define ACCT_FILE "/home/.aurora/accounts"

struct acct_hash {
    bool set;                      /* false: locked (no password) */
    uint32_t t_cost, m_kib, lanes;
    uint8_t salt[ACCT_SALT_LEN];
    uint8_t hash[ACCT_HASH_LEN];
};

struct account {
    char name[ACCT_NAME_MAX + 1];
    uint32_t uid, gid;
    uint32_t flags;                /* AURORA_ACCT_ADMIN */
    char home[ACCT_HOME_MAX + 1];
    struct acct_hash pw;
};

struct acct_db {
    struct account a[ACCT_MAX];
    int n;
    uint32_t bad_lines;            /* lines the parser refused */
};

bool acct_valid_name(const char *name);
/* Parses an account file. Malformed lines, duplicate names or uids and
 * lines past ACCT_MAX are skipped (counted in bad_lines). A root entry
 * (uid 0, locked, home /home) is added when the file has none. Never reads
 * past len; text need not be NUL-terminated. */
void acct_parse(const char *text, size_t len, struct acct_db *db);
/* Writes the file; returns its length, or 0 if cap is too small. */
size_t acct_format(const struct acct_db *db, char *out, size_t cap);

/* PHC string "$argon2id$v=19$m=M,t=T,p=P$salt$hash" (unpadded base64). */
bool acct_hash_parse(const char *s, size_t len, struct acct_hash *h);
size_t acct_hash_format(const struct acct_hash *h, char *out, size_t cap);
size_t acct_b64_encode(const uint8_t *in, size_t n, char *out, size_t cap);
/* -1 on any invalid character, padding or non-canonical trailing bits. */
long acct_b64_decode(const char *in, size_t n, uint8_t *out, size_t cap);

/* h->salt, t_cost, m_kib and lanes must be set; fills h->hash. */
bool acct_hash_compute(struct acct_hash *h, const char *pw, size_t len, const struct argon2_mem *mem);
/* Constant-time comparison of the derived tag. A locked hash never matches. */
bool acct_verify(const struct acct_hash *h, const char *pw, size_t len, const struct argon2_mem *mem);

struct account *acct_find(struct acct_db *db, const char *name);
struct account *acct_find_uid(struct acct_db *db, uint32_t uid);
/* Lowest free uid >= ACCT_UID_FIRST, 0 if none. */
uint32_t acct_next_uid(const struct acct_db *db);
void acct_public(const struct account *a, struct aurora_account *out);

/* ---- sandboxes (core/sandbox.c) ------------------------------------------- */

struct sandbox {
    int refs;
    uint32_t id;
    struct sandbox *parent;        /* the sandbox it was narrowed from */
    uint32_t flags;                /* AURORA_SB_NET | DISPLAY | IPC */
    uint32_t ndirs, ndevs;
    struct {
        char path[VFS_PATH_MAX + 1];
        uint32_t access;
    } dirs[AURORA_SB_DIRS];
    char devs[AURORA_SB_DEVS][32];
    uint32_t denials;              /* audited denials (capped) */
};

/* path equals base or lies below it ("/" contains everything). */
bool sb_within(const char *base, const char *path);
/* Devices every sandbox may open. */
bool sb_device_implicit(const char *path);
/* Fills out from the ABI form; refuses unnormalised or relative paths,
 * bad access bits, unknown flags and device names outside /dev. */
int sb_from_abi(const struct aurora_sandbox *in, struct sandbox *out);
void sb_to_abi(const struct sandbox *in, struct aurora_sandbox *out);
/* Checks against one sandbox (not its parents: a child sandbox is a
 * subset of its parent by construction). */
bool sb_allows(const struct sandbox *s, const char *path, uint32_t access);
/* Creating, removing or renaming `path`: it must lie strictly below a
 * granted writable directory (the grant's root itself cannot be removed). */
bool sb_allows_entry(const struct sandbox *s, const char *path);
bool sb_allows_device(const struct sandbox *s, const char *path);
/* Every grant of inner is covered by outer (per access bit), its devices
 * are allowed by outer and its flags are a subset. */
bool sb_subset(const struct sandbox *inner, const struct sandbox *outer);
/* t is s or nested inside s (kill: a sandboxed process may only signal its
 * own sandbox and the sandboxes it created). */
bool sb_contains(const struct sandbox *s, const struct sandbox *t);

/* ---- audit log (core/audit.c) --------------------------------------------- */

#define AUDIT_FILE "/home/.aurora/audit.log"
#define AUDIT_OLD "/home/.aurora/audit.log.1"
#define AUDIT_ROTATE (48u * 1024u) /* below PFS's 64 KiB file limit */
#define AUDIT_LINE_MAX 320

/* Appends "<epoch> seq=N <text>\n" to the log (creating ACCT_DIR and the
 * file as root 0600; moving a full log to audit.log.1). */
void audit_event(const char *fmt, ...) PRINTF_LIKE(1, 2);
void audit_stats(struct aurora_audit_stats *out);
/* True for paths only the kernel may change (the account file and the logs). */
bool audit_protected(const char *norm);
void audit_set_clock(int64_t (*now)(void));

/* ---- kernel hooks (core/sys_users.c) ----------------------------------------
 * Each returns 0 or a negative AE_/VFS error; denials by a sandbox are
 * written to the audit log. `op` names the operation in the log. */
struct process;
/* Search (x) permission on every existing ancestor directory of norm. */
int users_walk(const struct process *p, const char *norm);
int users_check_open(struct process *p, const char *norm, uint32_t oflags);
int users_check_path(struct process *p, const char *op, const char *norm, uint32_t access);
/* Creating or removing the entry norm (mkdir, unlink, rmdir, rename). */
int users_check_entry(struct process *p, const char *op, const char *norm);
/* chmod, chown, truncate: a write to norm's metadata or data. */
int users_check_modify(struct process *p, const char *op, const char *norm);
int users_check_device(struct process *p, const char *norm);
int users_check_exec(const struct process *p, const char *norm);
int users_check_flag(struct process *p, const char *op, uint32_t flag); /* AURORA_SB_NET ... */
/* Operations no sandboxed process may perform (power, mounts, quotas...). */
int users_check_priv(struct process *p, const char *op);
bool users_may_signal(const struct process *p, const struct process *t);
void users_inherit(struct process *child, const struct process *parent);
void users_release(struct process *p);

long sys_auth(struct process *p, uint64_t op, uint64_t uuser, uint64_t upass, uint64_t uout);
long sys_account(struct process *p, uint64_t op, uint64_t uarg, uint64_t ubuf, uint64_t len);
long sys_sandbox(struct process *p, uint64_t op, uint64_t uarg);
long sys_audit(struct process *p, uint64_t op, uint64_t ubuf, uint64_t len);

#endif
