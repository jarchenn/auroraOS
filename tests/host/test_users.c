/* 1.3: accounts, password hashes, sandbox grants and the audit log
 * (core/accounts.c, core/sandbox.c, core/audit.c) on the host with
 * ASan + UBSan, plus mutation fuzzing of the account file parser (it reads
 * a file from the data disk) and of the PHC/base64 decoders. Deterministic
 * (fixed seeds); FUZZ_ITERS overrides the iteration count. */
/* users.h first: mingw's <stdio.h> (via harness.h) defines a SYS_OPEN macro. */
#include "core/users.h"
#include "harness.h"
#include "lib/argon2.h"
#include "lib.h"
#include <stdlib.h>

const char *t_suite = "users";

/* ---- Argon2 memory for the host: one allocation -------------------------------------- */

static uint64_t *flat_block(void *ctx, uint32_t i) { return (uint64_t *)((uint8_t *)ctx + (size_t)i * 1024); }

static bool host_mem(uint32_t m_kib, struct argon2_mem *am)
{
    am->ctx = calloc(m_kib, 1024);
    am->block = flat_block;
    return am->ctx != NULL;
}

static struct acct_hash hash_of(const char *pw, uint32_t t, uint32_t m, uint8_t salt_byte)
{
    struct acct_hash h;
    memset(&h, 0, sizeof h);
    h.t_cost = t;
    h.m_kib = m;
    h.lanes = 1;
    memset(h.salt, salt_byte, sizeof h.salt);
    struct argon2_mem am;
    if (host_mem(m, &am)) {
        acct_hash_compute(&h, pw, strlen(pw), &am);
        free(am.ctx);
    }
    return h;
}

static bool verify(const struct acct_hash *h, const char *pw)
{
    struct argon2_mem am;
    if (!host_mem(h->m_kib ? h->m_kib : 8, &am))
        return false;
    bool ok = acct_verify(h, pw, strlen(pw), &am);
    free(am.ctx);
    return ok;
}

/* ---- base64 and PHC strings --------------------------------------------------------- */

TEST(base64_round_trip)
{
    uint8_t in[40], back[64];
    char enc[80];
    for (size_t n = 0; n <= sizeof in; n++) {
        for (size_t i = 0; i < n; i++)
            in[i] = (uint8_t)(i * 37 + n);
        size_t e = acct_b64_encode(in, n, enc, sizeof enc);
        CHECK(e == (n * 4 + 2) / 3);
        CHECK_EQ(acct_b64_decode(enc, e, back, sizeof back), (long)n);
        CHECK(memcmp(in, back, n) == 0);
    }
    /* RFC 4648 vectors without padding. */
    CHECK_EQ(acct_b64_encode((const uint8_t *)"foobar", 6, enc, sizeof enc), 8);
    CHECK_STR(enc, "Zm9vYmFy");
    CHECK_EQ(acct_b64_encode((const uint8_t *)"fo", 2, enc, sizeof enc), 3);
    CHECK_STR(enc, "Zm8");
    /* Refused: padding, bad characters, a dangling character, non-canonical bits, overflow. */
    CHECK_EQ(acct_b64_decode("Zm8=", 4, back, sizeof back), -1);
    CHECK_EQ(acct_b64_decode("Zm-8", 4, back, sizeof back), -1);
    CHECK_EQ(acct_b64_decode("Zm9vY", 5, back, sizeof back), -1);
    CHECK_EQ(acct_b64_decode("Zm9", 3, back, sizeof back), -1); /* "fo" is Zm8: 9 sets unused bits */
    CHECK_EQ(acct_b64_decode("Zm9vYmFy", 8, back, 5), -1);
    CHECK_EQ(acct_b64_encode((const uint8_t *)"foobar", 6, enc, 8), 0); /* no room for the NUL */
}

TEST(phc_strings)
{
    struct acct_hash h = hash_of("hunter2", 1, 64, 7), p;
    char s[200];
    size_t n = acct_hash_format(&h, s, sizeof s);
    CHECK(n > 0 && !strncmp(s, "$argon2id$v=19$m=64,t=1,p=1$", 28));
    CHECK(acct_hash_parse(s, n, &p));
    CHECK(p.set && p.m_kib == 64 && p.t_cost == 1 && p.lanes == 1);
    CHECK(!memcmp(p.salt, h.salt, sizeof p.salt) && !memcmp(p.hash, h.hash, sizeof p.hash));
    CHECK(acct_hash_parse("!", 1, &p) && !p.set);
    CHECK(acct_hash_format(&p, s, sizeof s) == 1 && !strcmp(s, "!"));
    /* Every field is checked. */
    static const char *bad[] = {
        "",
        "$argon2i$v=19$m=64,t=1,p=1$AAAAAAAAAAAAAAAAAAAAAA$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA",
        "$argon2id$v=16$m=64,t=1,p=1$AAAAAAAAAAAAAAAAAAAAAA$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA",
        "$argon2id$v=19$m=7,t=1,p=1$AAAAAAAAAAAAAAAAAAAAAA$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA",
        "$argon2id$v=19$m=131073,t=1,p=1$AAAAAAAAAAAAAAAAAAAAAA$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA",
        "$argon2id$v=19$m=64,t=0,p=1$AAAAAAAAAAAAAAAAAAAAAA$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA",
        "$argon2id$v=19$m=64,t=17,p=1$AAAAAAAAAAAAAAAAAAAAAA$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA",
        "$argon2id$v=19$m=64,t=1,p=5$AAAAAAAAAAAAAAAAAAAAAA$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA",
        "$argon2id$v=19$m=16,t=1,p=4$AAAAAAAAAAAAAAAAAAAAAA$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA",
        "$argon2id$v=19$m=064,t=1,p=1$AAAAAAAAAAAAAAAAAAAAAA$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA",
        "$argon2id$v=19$m=64,t=1,p=1$AAAAAAAAAAAAAAAAAAAA$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA",
        "$argon2id$v=19$m=64,t=1,p=1$AAAAAAAAAAAAAAAAAAAAAA$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA",
        "$argon2id$v=19$m=64,t=1,p=1$AAAAAAAAAAAAAAAAAAAAAA",
        "$argon2id$v=19$m=64,t=1,p=1$AAAAAAAAAAAAAAAAAAAAAA$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA$",
        "$argon2id$v=19$m=99999999999999999999,t=1,p=1$AAAAAAAAAAAAAAAAAAAAAA$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA",
        "!!",
    };
    for (size_t i = 0; i < ARRAY_LEN(bad); i++)
        CHECK(!acct_hash_parse(bad[i], strlen(bad[i]), &p));
}

/* ---- hashing and verification --------------------------------------------------------- */

TEST(verify_passwords)
{
    struct acct_hash h = hash_of("correct horse", 2, 256, 1);
    CHECK(h.set);
    CHECK(verify(&h, "correct horse"));
    CHECK(!verify(&h, "correct hors"));
    CHECK(!verify(&h, "correct horse "));
    CHECK(!verify(&h, "Correct horse"));
    /* Different salt or cost: a different tag. */
    struct acct_hash h2 = hash_of("correct horse", 2, 256, 2), h3 = hash_of("correct horse", 3, 256, 1);
    CHECK(memcmp(h.hash, h2.hash, sizeof h.hash) != 0);
    CHECK(memcmp(h.hash, h3.hash, sizeof h.hash) != 0);
    /* A locked account never matches; empty and over-long passwords are refused. */
    struct acct_hash locked;
    memset(&locked, 0, sizeof locked);
    CHECK(!verify(&locked, "anything"));
    struct argon2_mem am;
    CHECK(host_mem(256, &am));
    CHECK(!acct_verify(&h, "", 0, &am));
    char longpw[200];
    memset(longpw, 'a', sizeof longpw);
    CHECK(!acct_verify(&h, longpw, 128, &am));
    struct acct_hash odd = h;
    odd.t_cost = 0;
    CHECK(!acct_verify(&odd, "correct horse", 13, &am));
    free(am.ctx);
    /* The kernel's default cost (Argon2id t=3, m=32 MiB, p=1), once. */
    struct acct_hash d = hash_of("default-cost", ACCT_T_COST, ACCT_M_KIB, 9);
    CHECK(d.set && verify(&d, "default-cost") && !verify(&d, "default-cosT"));
}

/* ---- the account file ---------------------------------------------------------------- */

static const char *valid_file(void)
{
    static char buf[4096];
    struct acct_hash a = hash_of("pw-a", 1, 64, 3), b = hash_of("pw-b", 1, 64, 4);
    char ha[160], hb[160];
    acct_hash_format(&a, ha, sizeof ha);
    acct_hash_format(&b, hb, sizeof hb);
    snprintf(buf, sizeof buf,
             "# comment\n"
             "root:0:0:admin:/home:!\n"
             "\n"
             "alice:1000:1000:admin:/home/alice:%s\n"
             "bob:1001:1001:-:/home/bob:%s\r\n"
             "carol:1002:1002:-:/home/carol:!",
             ha, hb);
    return buf;
}

TEST(parse_valid_file)
{
    struct acct_db db;
    const char *f = valid_file();
    acct_parse(f, strlen(f), &db);
    CHECK_EQ(db.n, 4);
    CHECK_EQ(db.bad_lines, 0);
    struct account *a = acct_find(&db, "alice"), *b = acct_find(&db, "bob"), *c = acct_find(&db, "carol");
    CHECK(a && a->uid == 1000 && a->gid == 1000 && (a->flags & AURORA_ACCT_ADMIN) && !strcmp(a->home, "/home/alice"));
    CHECK(b && b->uid == 1001 && !(b->flags & AURORA_ACCT_ADMIN) && b->pw.set);
    CHECK(c && !c->pw.set);
    CHECK(a && verify(&a->pw, "pw-a") && !verify(&a->pw, "pw-b"));
    CHECK(b && verify(&b->pw, "pw-b"));
    CHECK(acct_find_uid(&db, 0) && !strcmp(acct_find_uid(&db, 0)->name, "root"));
    CHECK_EQ(acct_next_uid(&db), 1003);
    struct aurora_account pub;
    acct_public(c, &pub);
    CHECK(pub.flags == AURORA_ACCT_LOCKED && pub.uid == 1002);
    /* Format and parse again: identical. */
    char out[ACCT_FILE_MAX];
    size_t n = acct_format(&db, out, sizeof out);
    CHECK(n > 0);
    struct acct_db db2;
    acct_parse(out, n, &db2);
    CHECK_EQ(db2.n, db.n);
    CHECK(memcmp(db.a, db2.a, sizeof db.a[0] * (size_t)db.n) == 0);
    CHECK_EQ(acct_format(&db, out, 40), 0); /* too small: nothing half-written */
}

TEST(parse_refuses_bad_lines)
{
    static const char *bad[] = {
        "Alice:1000:1000:-:/home/alice:!",       /* upper case */
        "1alice:1000:1000:-:/home/alice:!",      /* digit first */
        "al ice:1000:1000:-:/home/alice:!",
        "alice:1000:1000:-:/home/alice",          /* five fields */
        "alice:1000:1000:-:/home/alice:!:extra",
        "alice:-1:1000:-:/home/alice:!",
        "alice:65536:1000:-:/home/alice:!",
        "alice:0100:1000:-:/home/alice:!",       /* leading zero */
        "alice::1000:-:/home/alice:!",
        "alice:1000:1000:root:/home/alice:!",
        "alice:1000:1000:-:home/alice:!",         /* relative */
        "alice:1000:1000:-:/home/../etc:!",
        "alice:1000:1000:-:/home//alice:!",
        "alice:1000:1000:-:/home/alice/:!",
        "alice:1000:1000:-:/home/al ice:!",
        "alice:1000:1000:-:/home/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa:!",
        "alice:1000:1000:-:/home/alice:$argon2id$v=19",
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa:1000:1000:-:/home/a:!", /* 33 characters */
        ":1000:1000:-:/home/a:!",
    };
    for (size_t i = 0; i < ARRAY_LEN(bad); i++) {
        struct acct_db db;
        acct_parse(bad[i], strlen(bad[i]), &db);
        CHECK_EQ(db.bad_lines, 1);
        CHECK_EQ(db.n, 1); /* only the root account the parser adds */
        CHECK(!acct_find(&db, "alice"));
    }
    /* Control characters, an embedded NUL in particular, refuse the line
     * (the fuzzer found "r\0ot" being read as the name "r"). */
    static const char nul_line[] = "r\0ot:0:0:admin:/home:!\nbob:1001:1001:-:/home/b\tx:!\n";
    {
        struct acct_db db;
        acct_parse(nul_line, sizeof nul_line - 1, &db);
        CHECK_EQ(db.bad_lines, 2);
        CHECK(!acct_find(&db, "r") && !acct_find(&db, "bob") && acct_find(&db, "root"));
    }
    /* Duplicates: the first wins. A missing root is added, locked. */
    const char *dup = "alice:1000:1000:-:/home/alice:!\nalice:1001:1001:-:/home/x:!\nbob:1000:1000:-:/home/bob:!\n";
    struct acct_db db;
    acct_parse(dup, strlen(dup), &db);
    CHECK_EQ(db.bad_lines, 2);
    CHECK(acct_find(&db, "alice") && acct_find(&db, "alice")->uid == 1000 && !acct_find(&db, "bob"));
    CHECK(acct_find(&db, "root") && !acct_find(&db, "root")->pw.set && acct_find(&db, "root")->uid == 0);
    /* A root-named account with another uid does not get a second root. */
    const char *fake = "root:1000:1000:admin:/home:!\n";
    acct_parse(fake, strlen(fake), &db);
    CHECK(!acct_find_uid(&db, 0));
    /* More than ACCT_MAX accounts: the rest is refused. */
    static char many[ACCT_FILE_MAX];
    size_t o = 0;
    for (int i = 0; i < ACCT_MAX + 5; i++)
        o += (size_t)snprintf(many + o, sizeof many - o, "u%d:%d:%d:-:/home/u%d:!\n", i, 1000 + i, 1000 + i, i);
    acct_parse(many, o, &db);
    CHECK_EQ(db.n, ACCT_MAX);
    CHECK(acct_find(&db, "root") != NULL);
    CHECK(db.bad_lines >= 5);
    /* Valid names. */
    CHECK(acct_valid_name("a") && acct_valid_name("_svc") && acct_valid_name("user-1_x"));
    CHECK(!acct_valid_name("") && !acct_valid_name("-a") && !acct_valid_name("a.b") && !acct_valid_name("a:b"));
    CHECK(!acct_valid_name("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa")); /* 32 */
    CHECK(acct_valid_name("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));  /* 31 */
}

/* ---- fuzzing ---------------------------------------------------------------------------- */

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint32_t rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)(rng >> 16);
}

static long iterations(long dflt)
{
    const char *e = getenv("FUZZ_ITERS");
    return e ? atol(e) : dflt;
}

static void check_db(const struct acct_db *db)
{
    CHECK(db->n >= 1 && db->n <= ACCT_MAX);
    for (int i = 0; i < db->n; i++) {
        CHECK(acct_valid_name(db->a[i].name));
        CHECK(db->a[i].home[0] == '/');
        for (int k = 0; k < i; k++)
            CHECK(strcmp(db->a[i].name, db->a[k].name) && db->a[i].uid != db->a[k].uid);
        if (db->a[i].pw.set)
            CHECK(db->a[i].pw.m_kib <= ACCT_M_MAX && db->a[i].pw.t_cost <= ACCT_T_MAX && db->a[i].pw.lanes >= 1);
    }
}

TEST(fuzz_account_file)
{
    const char *seed = valid_file();
    size_t seed_len = strlen(seed);
    long iters = iterations(20000);
    static const char interesting[] = ":\n\r!$=,#/0123456789aZ+-_. \0\xff";
    long parsed = 0;
    for (long it = 0; it < iters; it++) {
        size_t len = seed_len;
        char *buf = malloc(seed_len * 2 + 64);
        memcpy(buf, seed, seed_len);
        int muts = 1 + (int)(rnd() % 8);
        for (int m = 0; m < muts; m++) {
            size_t pos = len ? rnd() % len : 0;
            switch (rnd() % 6) {
            case 0: buf[pos] = (char)rnd(); break;
            case 1: buf[pos] = interesting[rnd() % (sizeof interesting - 1)]; break;
            case 2: buf[pos] ^= (char)(1u << (rnd() % 8)); break;
            case 3: /* delete a byte */
                if (len) {
                    memmove(buf + pos, buf + pos + 1, len - pos - 1);
                    len--;
                }
                break;
            case 4: /* insert a byte */
                if (len < seed_len * 2 + 32) {
                    memmove(buf + pos + 1, buf + pos, len - pos);
                    buf[pos] = interesting[rnd() % (sizeof interesting - 1)];
                    len++;
                }
                break;
            case 5: len = pos; break; /* truncate */
            }
        }
        /* An exact-size buffer: ASan sees any read past len. */
        char *exact = malloc(len ? len : 1);
        memcpy(exact, buf, len);
        free(buf);
        struct acct_db db;
        acct_parse(exact, len, &db);
        free(exact);
        check_db(&db);
        parsed += db.n;
        /* Whatever was accepted formats and parses back to the same accounts. */
        static char out[ACCT_FILE_MAX];
        size_t n = acct_format(&db, out, sizeof out);
        CHECK(n > 0);
        struct acct_db db2;
        acct_parse(out, n, &db2);
        CHECK(db2.n == db.n && db2.bad_lines == 0);
        CHECK(memcmp(db.a, db2.a, sizeof db.a[0] * (size_t)db.n) == 0);
    }
    CHECK(parsed > iters); /* the mutants were not all rejected wholesale */
}

TEST(fuzz_hash_strings)
{
    long iters = iterations(20000);
    static const char alphabet[] = "$argon2idv=19m,tp0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz+/=!:";
    char good[200];
    struct acct_hash h = hash_of("x", 1, 8, 5), p;
    size_t gl = acct_hash_format(&h, good, sizeof good);
    for (long it = 0; it < iters; it++) {
        char s[200];
        size_t len;
        if (rnd() % 2) {
            len = rnd() % 120;
            for (size_t i = 0; i < len; i++)
                s[i] = alphabet[rnd() % (sizeof alphabet - 1)];
        } else {
            memcpy(s, good, gl);
            len = gl;
            for (int m = 0; m < 3; m++)
                s[rnd() % len] = alphabet[rnd() % (sizeof alphabet - 1)];
            len = rnd() % 4 ? len : rnd() % len;
        }
        char *exact = malloc(len ? len : 1);
        memcpy(exact, s, len);
        if (acct_hash_parse(exact, len, &p) && p.set) {
            CHECK(p.m_kib >= 8 * p.lanes && p.m_kib <= ACCT_M_MAX && p.t_cost >= 1 && p.t_cost <= ACCT_T_MAX);
            char again[200];
            size_t n = acct_hash_format(&p, again, sizeof again);
            struct acct_hash q;
            CHECK(n && acct_hash_parse(again, n, &q) && !memcmp(&p, &q, sizeof p));
        }
        uint8_t dec[96];
        acct_b64_decode(exact, len, dec, sizeof dec);
        free(exact);
    }
    CHECK(acct_hash_parse(good, gl, &p));
}

/* ---- sandbox grants ---------------------------------------------------------------------- */

static struct sandbox sb_make(uint32_t flags, const char *d1, uint32_t a1, const char *d2, uint32_t a2,
                              const char *dev)
{
    struct aurora_sandbox in;
    memset(&in, 0, sizeof in);
    in.flags = flags;
    if (d1) {
        strcpy(in.dirs[in.ndirs].path, d1);
        in.dirs[in.ndirs++].access = a1;
    }
    if (d2) {
        strcpy(in.dirs[in.ndirs].path, d2);
        in.dirs[in.ndirs++].access = a2;
    }
    if (dev)
        strcpy(in.devs[in.ndevs++], dev);
    struct sandbox s;
    CHECK_EQ(sb_from_abi(&in, &s), VFS_OK);
    return s;
}

TEST(sandbox_paths)
{
    CHECK(sb_within("/home/a", "/home/a") && sb_within("/home/a", "/home/a/b/c"));
    CHECK(!sb_within("/home/a", "/home/ab") && !sb_within("/home/a", "/home") && !sb_within("/home/a", "/"));
    CHECK(sb_within("/", "/anything") && sb_within("/", "/"));
    struct sandbox s = sb_make(0, "/home/a/box", AURORA_SB_READ | AURORA_SB_WRITE, "/system", AURORA_SB_READ, NULL);
    CHECK(sb_allows(&s, "/home/a/box/f", AURORA_SB_READ | AURORA_SB_WRITE));
    CHECK(sb_allows(&s, "/system/bin/sh", AURORA_SB_READ));
    CHECK(!sb_allows(&s, "/system/bin/sh", AURORA_SB_WRITE));
    CHECK(!sb_allows(&s, "/home/a/secret", AURORA_SB_READ));
    CHECK(!sb_allows(&s, "/home/a/boxed", AURORA_SB_READ)); /* a name prefix is not a directory */
    CHECK(!sb_allows(&s, "/home/a", AURORA_SB_READ));
    CHECK(sb_allows_entry(&s, "/home/a/box/new") && !sb_allows_entry(&s, "/home/a/box"));
    CHECK(!sb_allows_entry(&s, "/system/x") && !sb_allows_entry(&s, "/home/a/x"));
    /* r from one grant and w from another combine. */
    struct sandbox m = sb_make(0, "/d", AURORA_SB_READ, "/d/w", AURORA_SB_WRITE, NULL);
    CHECK(sb_allows(&m, "/d/w/f", AURORA_SB_READ | AURORA_SB_WRITE) && !sb_allows(&m, "/d/f", AURORA_SB_WRITE));
    /* Devices: the harmless ones always, others only when granted. */
    CHECK(sb_allows_device(&s, "/dev/null") && sb_allows_device(&s, "/dev/urandom") && sb_allows_device(&s, "/dev/tty"));
    CHECK(!sb_allows_device(&s, "/dev/console") && !sb_allows_device(&s, "/dev/audio"));
    struct sandbox d = sb_make(0, NULL, 0, NULL, 0, "/dev/audio");
    CHECK(sb_allows_device(&d, "/dev/audio") && !sb_allows_device(&d, "/dev/display"));
    CHECK(!sb_allows(&d, "/", AURORA_SB_READ)); /* no directories at all */
    /* The ABI form is validated. */
    struct aurora_sandbox in;
    struct sandbox out;
    static const char *badpaths[] = { "relative", "/a/../b", "/a/", "/a//b", "/a/./b", "", "/a b" };
    for (size_t i = 0; i < ARRAY_LEN(badpaths); i++) {
        memset(&in, 0, sizeof in);
        in.ndirs = 1;
        strcpy(in.dirs[0].path, badpaths[i]);
        in.dirs[0].access = AURORA_SB_READ;
        CHECK_EQ(sb_from_abi(&in, &out), VFS_EINVAL);
    }
    memset(&in, 0, sizeof in);
    in.ndirs = 1;
    strcpy(in.dirs[0].path, "/a");
    in.dirs[0].access = 4;
    CHECK_EQ(sb_from_abi(&in, &out), VFS_EINVAL);
    in.dirs[0].access = 0;
    CHECK_EQ(sb_from_abi(&in, &out), VFS_EINVAL);
    in.dirs[0].access = 1;
    in.ndirs = AURORA_SB_DIRS + 1;
    CHECK_EQ(sb_from_abi(&in, &out), VFS_EINVAL);
    in.ndirs = 1;
    memset(in.dirs[0].path, 'a', sizeof in.dirs[0].path); /* not NUL-terminated */
    CHECK_EQ(sb_from_abi(&in, &out), VFS_EINVAL);
    memset(&in, 0, sizeof in);
    in.ndevs = 1;
    strcpy(in.devs[0], "/home/x");
    CHECK_EQ(sb_from_abi(&in, &out), VFS_EINVAL);
    memset(&in, 0, sizeof in);
    in.flags = 0x100;
    CHECK_EQ(sb_from_abi(&in, &out), VFS_EINVAL);
    /* Round trip through the ABI form. */
    struct aurora_sandbox back;
    sb_to_abi(&s, &back);
    CHECK(back.flags == AURORA_SB_ACTIVE && back.ndirs == 2 && !strcmp(back.dirs[0].path, "/home/a/box"));
    sb_to_abi(NULL, &back);
    CHECK(back.flags == 0);
}

TEST(sandbox_narrowing)
{
    struct sandbox outer = sb_make(AURORA_SB_NET | AURORA_SB_DISPLAY, "/home/a", AURORA_SB_READ | AURORA_SB_WRITE,
                                   "/system", AURORA_SB_READ, "/dev/audio");
    struct sandbox in1 = sb_make(AURORA_SB_NET, "/home/a/docs", AURORA_SB_READ, "/system/fonts", AURORA_SB_READ, NULL);
    CHECK(sb_subset(&in1, &outer));
    struct sandbox in2 = sb_make(0, "/home/a/docs", AURORA_SB_READ | AURORA_SB_WRITE, NULL, 0, "/dev/audio");
    CHECK(sb_subset(&in2, &outer));
    struct sandbox wide1 = sb_make(0, "/home", AURORA_SB_READ, NULL, 0, NULL);
    struct sandbox wide2 = sb_make(0, "/system", AURORA_SB_READ | AURORA_SB_WRITE, NULL, 0, NULL);
    struct sandbox wide3 = sb_make(AURORA_SB_IPC, NULL, 0, NULL, 0, NULL);
    struct sandbox wide4 = sb_make(0, NULL, 0, NULL, 0, "/dev/console");
    struct sandbox wide5 = sb_make(0, "/home/ab", AURORA_SB_READ, NULL, 0, NULL);
    CHECK(!sb_subset(&wide1, &outer) && !sb_subset(&wide2, &outer) && !sb_subset(&wide3, &outer));
    CHECK(!sb_subset(&wide4, &outer) && !sb_subset(&wide5, &outer));
    struct sandbox implicit = sb_make(0, NULL, 0, NULL, 0, "/dev/null");
    CHECK(sb_subset(&implicit, &in1)); /* the always-allowed devices */
    /* Nesting for signals. */
    in1.parent = &outer;
    in2.parent = &in1;
    CHECK(sb_contains(&outer, &in2) && sb_contains(&in1, &in2) && sb_contains(&in2, &in2));
    CHECK(!sb_contains(&in2, &outer) && !sb_contains(&outer, NULL));
}

/* ---- the audit log over the RAM file system ---------------------------------------------- */

static int64_t fixed_clock(void) { return 1700000000; }

TEST(audit_log)
{
    vfs_init();
    audit_set_clock(fixed_clock);
    struct aurora_audit_stats st0;
    audit_stats(&st0);
    audit_event("login fail user=%s reason=%s", "alice", "bad-password");
    audit_event("evil\ninjected line\r%s", "x");
    char buf[RAMFS_MAX_FILE];
    size_t len = 0;
    CHECK_EQ(vfs_read_file(AUDIT_FILE, buf, sizeof buf - 1, &len), VFS_OK);
    buf[len] = 0;
    char want[160];
    snprintf(want, sizeof want, "1700000000 seq=%llu login fail user=alice reason=bad-password\n",
             (unsigned long long)st0.seq + 1);
    CHECK(strstr(buf, want) != NULL);
    CHECK(strstr(buf, "evil?injected line?x\n") != NULL); /* no forged second line */
    int lines = 0;
    for (size_t i = 0; i < len; i++)
        lines += buf[i] == '\n';
    CHECK_EQ(lines, 2);
    struct vfs_stat st;
    CHECK_EQ(vfs_stat(AUDIT_FILE, &st), VFS_OK);
    CHECK(st.mode == 0600 && st.uid == 0);
    CHECK_EQ(vfs_stat(ACCT_DIR, &st), VFS_OK);
    CHECK(st.mode == 0700 && st.type == VFS_DIR);
    /* Rotation keeps the log under the file limit, with the previous one kept. */
    for (int i = 0; i < 700; i++)
        audit_event("event %d %s", i, "................................................................");
    CHECK_EQ(vfs_stat(AUDIT_FILE, &st), VFS_OK);
    CHECK(st.size <= AUDIT_ROTATE);
    struct vfs_stat old;
    CHECK_EQ(vfs_stat(AUDIT_OLD, &old), VFS_OK);
    CHECK(old.size > AUDIT_ROTATE - AUDIT_LINE_MAX && old.size <= AUDIT_ROTATE);
    CHECK_EQ(vfs_read_file(AUDIT_FILE, buf, sizeof buf - 1, &len), VFS_OK);
    buf[len] = 0;
    CHECK(strstr(buf, "event 699 ") != NULL);
    struct aurora_audit_stats s1;
    audit_stats(&s1);
    CHECK_EQ(s1.events - st0.events, 702);
    CHECK_EQ(s1.failures, 0);
    CHECK_EQ(s1.seq, st0.seq + 702);
    /* A long event is cut at the line limit, still one line. */
    char big[600];
    memset(big, 'x', sizeof big - 1);
    big[sizeof big - 1] = 0;
    audit_event("%s", big);
    CHECK_EQ(vfs_read_file(AUDIT_FILE, buf, sizeof buf - 1, &len), VFS_OK);
    CHECK(len > 0 && buf[len - 1] == '\n');
    /* What the system call layer protects. */
    CHECK(audit_protected(AUDIT_FILE) && audit_protected(AUDIT_OLD) && audit_protected(ACCT_FILE));
    CHECK(audit_protected(ACCT_DIR) && !audit_protected("/home/.aurorax") && !audit_protected("/home"));
}

void run_tests(void)
{
    RUN(base64_round_trip);
    RUN(phc_strings);
    RUN(verify_passwords);
    RUN(parse_valid_file);
    RUN(parse_refuses_bad_lines);
    RUN(fuzz_account_file);
    RUN(fuzz_hash_strings);
    RUN(sandbox_paths);
    RUN(sandbox_narrowing);
    RUN(audit_log);
}
