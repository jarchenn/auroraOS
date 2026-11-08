/* 1.3: the account file and password hashes (core/users.h, D-1.3-2/3).
 *
 * File format (/home/.aurora/accounts, root 0600, written only by the
 * kernel), one account per line:
 *
 *   name:uid:gid:flags:home:hash
 *
 *   name   [a-z_][a-z0-9_-]{0,30}
 *   uid    0..65535, gid 0..65535 (decimal, no sign, no leading zeros)
 *   flags  "-" or "admin"
 *   home   an absolute normalised path, at most 63 bytes
 *   hash   "!" (locked) or "$argon2id$v=19$m=M,t=T,p=P$<salt>$<tag>" with
 *          unpadded standard base64, a 16-byte salt and a 32-byte tag
 *
 * Lines starting with '#' and empty lines are ignored. The parser is
 * strict and bounded; it is fuzzed by tests/host/test_users.c. Portable:
 * no kernel services are used. */
#include "core/users.h"
#include "lib/aes.h"
#include "lib.h"

static bool is_lower(char c) { return c >= 'a' && c <= 'z'; }
static bool is_digit(char c) { return c >= '0' && c <= '9'; }

bool acct_valid_name(const char *name)
{
    size_t n = 0;
    if (!name || !(is_lower(name[0]) || name[0] == '_'))
        return false;
    for (; name[n]; n++) {
        char c = name[n];
        if (n >= ACCT_NAME_MAX)
            return false;
        if (!(is_lower(c) || is_digit(c) || c == '_' || c == '-'))
            return false;
    }
    return n >= 1;
}

/* ---- base64 (RFC 4648 alphabet, no padding) -------------------------------------- */

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t acct_b64_encode(const uint8_t *in, size_t n, char *out, size_t cap)
{
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16;
        size_t k = n - i >= 3 ? 3 : n - i;
        if (k > 1)
            v |= (uint32_t)in[i + 1] << 8;
        if (k > 2)
            v |= in[i + 2];
        size_t chars = k + 1;
        if (o + chars + 1 > cap)
            return 0;
        for (size_t c = 0; c < chars; c++)
            out[o++] = B64[(v >> (18 - 6 * c)) & 63];
    }
    if (o + 1 > cap)
        return 0;
    out[o] = 0;
    return o;
}

static int b64_val(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

long acct_b64_decode(const char *in, size_t n, uint8_t *out, size_t cap)
{
    if (n % 4 == 1)
        return -1;
    size_t o = 0;
    for (size_t i = 0; i < n; i += 4) {
        size_t k = n - i >= 4 ? 4 : n - i;
        uint32_t v = 0;
        for (size_t c = 0; c < 4; c++) {
            int d = c < k ? b64_val(in[i + c]) : 0;
            if (d < 0)
                return -1;
            v = v << 6 | (uint32_t)d;
        }
        size_t bytes = k - 1;
        /* Unused low bits of the last group must be zero (canonical). */
        if (k == 2 && (v & 0xFFFF))
            return -1;
        if (k == 3 && (v & 0xFF))
            return -1;
        if (o + bytes > cap)
            return -1;
        for (size_t b = 0; b < bytes; b++)
            out[o++] = (uint8_t)(v >> (16 - 8 * b));
    }
    return (long)o;
}

/* ---- PHC hash strings ------------------------------------------------------------- */

/* Parses an unsigned decimal in [lo, hi] from s[*i..n) up to a delimiter. */
static bool take_num(const char *s, size_t n, size_t *i, uint32_t lo, uint32_t hi, uint32_t *out)
{
    size_t start = *i;
    uint64_t v = 0;
    while (*i < n && is_digit(s[*i])) {
        v = v * 10 + (uint64_t)(s[*i] - '0');
        if (v > hi)
            return false;
        (*i)++;
    }
    size_t len = *i - start;
    if (len == 0 || (len > 1 && s[start] == '0') || v < lo)
        return false;
    *out = (uint32_t)v;
    return true;
}

static bool take_lit(const char *s, size_t n, size_t *i, const char *lit)
{
    size_t l = strlen(lit);
    if (n - *i < l || memcmp(s + *i, lit, l))
        return false;
    *i += l;
    return true;
}

bool acct_hash_parse(const char *s, size_t n, struct acct_hash *h)
{
    memset(h, 0, sizeof *h);
    if (n == 1 && s[0] == '!')
        return true; /* locked */
    size_t i = 0;
    uint32_t ver;
    if (!take_lit(s, n, &i, "$argon2id$v=") || !take_num(s, n, &i, 19, 19, &ver))
        return false;
    if (!take_lit(s, n, &i, "$m=") || !take_num(s, n, &i, ACCT_M_MIN, ACCT_M_MAX, &h->m_kib))
        return false;
    if (!take_lit(s, n, &i, ",t=") || !take_num(s, n, &i, 1, ACCT_T_MAX, &h->t_cost))
        return false;
    if (!take_lit(s, n, &i, ",p=") || !take_num(s, n, &i, 1, ACCT_LANES_MAX, &h->lanes))
        return false;
    if (h->m_kib < 8 * h->lanes || !take_lit(s, n, &i, "$"))
        return false;
    size_t s0 = i;
    while (i < n && s[i] != '$')
        i++;
    if (i >= n)
        return false;
    uint8_t buf[64];
    if (acct_b64_decode(s + s0, i - s0, buf, sizeof buf) != ACCT_SALT_LEN)
        return false;
    memcpy(h->salt, buf, ACCT_SALT_LEN);
    i++;
    if (acct_b64_decode(s + i, n - i, buf, sizeof buf) != ACCT_HASH_LEN)
        return false;
    memcpy(h->hash, buf, ACCT_HASH_LEN);
    h->set = true;
    return true;
}

size_t acct_hash_format(const struct acct_hash *h, char *out, size_t cap)
{
    if (!h->set) {
        if (cap < 2)
            return 0;
        out[0] = '!';
        out[1] = 0;
        return 1;
    }
    char salt[32], tag[48];
    if (!acct_b64_encode(h->salt, ACCT_SALT_LEN, salt, sizeof salt) ||
        !acct_b64_encode(h->hash, ACCT_HASH_LEN, tag, sizeof tag))
        return 0;
    int r = k_snprintf(out, cap, "$argon2id$v=19$m=%u,t=%u,p=%u$%s$%s", h->m_kib, h->t_cost, h->lanes, salt, tag);
    return r > 0 && (size_t)r < cap ? (size_t)r : 0;
}

static bool derive(const struct acct_hash *h, const char *pw, size_t len, const struct argon2_mem *mem,
                   uint8_t out[ACCT_HASH_LEN])
{
    if (len == 0 || len > ACCT_PASS_MAX || h->t_cost < 1 || h->t_cost > ACCT_T_MAX || h->lanes < 1 ||
        h->lanes > ACCT_LANES_MAX || h->m_kib < 8 * h->lanes || h->m_kib > ACCT_M_MAX)
        return false;
    struct argon2_params p = { h->t_cost, h->m_kib, h->lanes, NULL, 0, NULL, 0 };
    return argon2id(&p, (const uint8_t *)pw, len, h->salt, ACCT_SALT_LEN, mem, out, ACCT_HASH_LEN) == ARGON2_OK;
}

bool acct_hash_compute(struct acct_hash *h, const char *pw, size_t len, const struct argon2_mem *mem)
{
    if (!derive(h, pw, len, mem, h->hash))
        return false;
    h->set = true;
    return true;
}

bool acct_verify(const struct acct_hash *h, const char *pw, size_t len, const struct argon2_mem *mem)
{
    if (!h->set)
        return false;
    uint8_t tag[ACCT_HASH_LEN];
    if (!derive(h, pw, len, mem, tag))
        return false;
    uint8_t diff = 0;
    for (size_t i = 0; i < ACCT_HASH_LEN; i++)
        diff |= (uint8_t)(tag[i] ^ h->hash[i]);
    secure_zero(tag, sizeof tag);
    return diff == 0;
}

/* ---- the file ---------------------------------------------------------------------- */

static bool valid_home(const char *s, size_t n)
{
    if (n == 0 || n > ACCT_HOME_MAX || s[0] != '/')
        return false;
    if (n == 1)
        return true;
    /* Components of [A-Za-z0-9._-], no "." or "..", no empty ones. */
    size_t start = 1;
    for (size_t i = 1; i <= n; i++) {
        if (i == n || s[i] == '/') {
            size_t cl = i - start;
            if (cl == 0 || !vfs_valid_name(s + start, cl) || (cl == 1 && s[start] == '.') ||
                (cl == 2 && s[start] == '.' && s[start + 1] == '.'))
                return false;
            start = i + 1;
        }
    }
    return true;
}

/* One line without its newline. */
static bool parse_line(const char *s, size_t n, struct account *a)
{
    const char *f[6];
    size_t fl[6];
    size_t k = 0, start = 0;
    /* No control characters anywhere: an embedded NUL would end a field
     * early ("r\0oot" is not "r"; found by tests/host/test_users.c fuzzing). */
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)s[i] < 0x20 || (unsigned char)s[i] == 0x7f)
            return false;
    for (size_t i = 0; i <= n; i++) {
        if (i == n || s[i] == ':') {
            if (k == 6)
                return false; /* too many fields */
            f[k] = s + start;
            fl[k] = i - start;
            k++;
            start = i + 1;
        }
    }
    if (k != 6)
        return false;
    memset(a, 0, sizeof *a);
    if (fl[0] == 0 || fl[0] > ACCT_NAME_MAX)
        return false;
    memcpy(a->name, f[0], fl[0]);
    if (!acct_valid_name(a->name))
        return false;
    size_t i = 0;
    if (!take_num(f[1], fl[1], &i, 0, 65535, &a->uid) || i != fl[1])
        return false;
    i = 0;
    if (!take_num(f[2], fl[2], &i, 0, 65535, &a->gid) || i != fl[2])
        return false;
    if (fl[3] == 5 && !memcmp(f[3], "admin", 5))
        a->flags = AURORA_ACCT_ADMIN;
    else if (!(fl[3] == 1 && f[3][0] == '-'))
        return false;
    if (!valid_home(f[4], fl[4]))
        return false;
    memcpy(a->home, f[4], fl[4]);
    return acct_hash_parse(f[5], fl[5], &a->pw);
}

void acct_parse(const char *text, size_t len, struct acct_db *db)
{
    memset(db, 0, sizeof *db);
    size_t start = 0;
    for (size_t i = 0; i <= len; i++) {
        if (i < len && text[i] != '\n')
            continue;
        const char *s = text + start;
        size_t n = i - start;
        start = i + 1;
        if (n && s[n - 1] == '\r')
            n--;
        if (n == 0 || s[0] == '#')
            continue;
        struct account a;
        if (db->n >= ACCT_MAX || !parse_line(s, n, &a) || acct_find(db, a.name) || acct_find_uid(db, a.uid)) {
            db->bad_lines++;
            continue;
        }
        db->a[db->n++] = a;
    }
    if (!acct_find_uid(db, 0) && !acct_find(db, "root")) {
        /* Root always exists; locked until root sets a password. */
        if (db->n == ACCT_MAX)
            db->n--; /* the last parsed account makes room (never reached by a file the kernel wrote) */
        memmove(&db->a[1], &db->a[0], (size_t)db->n * sizeof db->a[0]);
        memset(&db->a[0], 0, sizeof db->a[0]);
        str_copy(db->a[0].name, "root", sizeof db->a[0].name);
        db->a[0].flags = AURORA_ACCT_ADMIN;
        str_copy(db->a[0].home, "/home", sizeof db->a[0].home);
        db->n++;
    }
}

size_t acct_format(const struct acct_db *db, char *out, size_t cap)
{
    size_t o = 0;
    const char *head = "# Aurora accounts (1.3). Written by the kernel; see docs/security.md.\n";
    size_t hl = strlen(head);
    if (hl + 1 > cap)
        return 0;
    memcpy(out, head, hl);
    o = hl;
    for (int i = 0; i < db->n; i++) {
        const struct account *a = &db->a[i];
        char hash[160];
        if (!acct_hash_format(&a->pw, hash, sizeof hash))
            return 0;
        int r = k_snprintf(out + o, cap - o, "%s:%u:%u:%s:%s:%s\n", a->name, a->uid, a->gid,
                           (a->flags & AURORA_ACCT_ADMIN) ? "admin" : "-", a->home, hash);
        if (r < 0 || (size_t)r >= cap - o)
            return 0;
        o += (size_t)r;
    }
    return o;
}

struct account *acct_find(struct acct_db *db, const char *name)
{
    for (int i = 0; i < db->n; i++)
        if (!strcmp(db->a[i].name, name))
            return &db->a[i];
    return NULL;
}

struct account *acct_find_uid(struct acct_db *db, uint32_t uid)
{
    for (int i = 0; i < db->n; i++)
        if (db->a[i].uid == uid)
            return &db->a[i];
    return NULL;
}

uint32_t acct_next_uid(const struct acct_db *db)
{
    for (uint32_t u = ACCT_UID_FIRST; u <= ACCT_UID_LAST; u++) {
        bool used = false;
        for (int i = 0; i < db->n && !used; i++)
            used = db->a[i].uid == u || db->a[i].gid == u;
        if (!used)
            return u;
    }
    return 0;
}

void acct_public(const struct account *a, struct aurora_account *out)
{
    memset(out, 0, sizeof *out);
    str_copy(out->name, a->name, sizeof out->name);
    out->uid = a->uid;
    out->gid = a->gid;
    out->flags = (a->flags & AURORA_ACCT_ADMIN) | (a->pw.set ? 0 : AURORA_ACCT_LOCKED);
    str_copy(out->home, a->home, sizeof out->home);
}
