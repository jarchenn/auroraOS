/* git - a small git-compatible version-control client for Aurora (1.1,
 * D-1.1-8). Repositories use git's own formats (loose zlib objects, the
 * DIRC v2 index, refs), so a repository made here passes `git fsck` on any
 * machine, and one cloned from a git server works here.
 *
 *   git init [DIR]                 git add PATH...       git rm [--cached] PATH...
 *   git commit -m MSG              git status            git diff [--cached]
 *   git log [-n N] [--oneline]     git ls-files          git cat-file -p|-t|-s OBJ
 *   git rev-parse [--short] REV    git clone URL [DIR]   (smart HTTP, http:// only)
 *
 * Identity: GIT_AUTHOR_NAME/EMAIL/DATE and GIT_COMMITTER_* from the
 * environment, else [user] name/email in .git/config, else "Aurora User".
 * Not implemented: branches other than the current one, merge, push,
 * packed object reading other than what clone unpacks (clone writes loose
 * objects), HTTPS. Plain zlib from third_party (pinned 1.3.1). */
#include <aurora.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "zlib.h"

/* ---- utilities ---------------------------------------------------------------- */

static void die(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("fatal: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(128);
}

static void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p)
        die("out of memory");
    return p;
}

static void *xrealloc(void *p, size_t n)
{
    p = realloc(p, n ? n : 1);
    if (!p)
        die("out of memory");
    return p;
}

static char *xstrdup(const char *s)
{
    char *d = strdup(s);
    if (!d)
        die("out of memory");
    return d;
}

struct buf {
    uint8_t *p;
    size_t len, cap;
};

static void bput(struct buf *b, const void *d, size_t n)
{
    if (b->len + n + 1 > b->cap) {
        size_t c = b->cap ? b->cap : 256;
        while (c < b->len + n + 1)
            c *= 2;
        b->p = xrealloc(b->p, c);
        b->cap = c;
    }
    if (n)
        memcpy(b->p + b->len, d, n);
    b->len += n;
    b->p[b->len] = 0;
}

static void bputs(struct buf *b, const char *s) { bput(b, s, strlen(s)); }

static void bprintf(struct buf *b, const char *fmt, ...)
{
    char tmp[8192];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof tmp)
        die("line too long");
    bput(b, tmp, (size_t)n);
}

static bool read_file(const char *path, struct buf *out)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return false;
    memset(out, 0, sizeof *out);
    bput(out, "", 0);
    for (;;) {
        char chunk[65536];
        ssize_t n = read(fd, chunk, sizeof chunk);
        if (n < 0) {
            close(fd);
            return false;
        }
        if (n == 0)
            break;
        bput(out, chunk, (size_t)n);
    }
    close(fd);
    return true;
}

static void mkdirs(const char *path)
{
    char buf[1024];
    snprintf(buf, sizeof buf, "%s", path);
    for (char *p = buf + 1; *p; p++)
        if (*p == '/') {
            *p = 0;
            mkdir(buf, 0755);
            *p = '/';
        }
    mkdir(buf, 0755);
}

static void write_file(const char *path, const void *data, size_t len, unsigned mode)
{
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.lock", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (fd < 0) {
        char dir[1024];
        snprintf(dir, sizeof dir, "%s", path);
        char *s = strrchr(dir, '/');
        if (s) {
            *s = 0;
            mkdirs(dir);
        }
        fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, mode);
    }
    if (fd < 0)
        die("cannot create %s: %s", tmp, strerror(errno));
    const uint8_t *p = data;
    while (len) {
        ssize_t n = write(fd, p, len);
        if (n <= 0)
            die("write %s: %s", tmp, strerror(errno));
        p += n;
        len -= (size_t)n;
    }
    if (close(fd) < 0)
        die("write %s: %s", tmp, strerror(errno));
    if (rename(tmp, path) < 0)
        die("rename %s: %s", path, strerror(errno));
}

/* ---- SHA-1 -------------------------------------------------------------------- */

struct sha1 {
    uint32_t h[5];
    uint64_t len;
    uint8_t blk[64];
    size_t n;
};

#define ROL(x, n) (((x) << (n)) | ((x) >> (32 - (n))))

static void sha1_block(struct sha1 *s, const uint8_t *p)
{
    uint32_t w[80];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 80; i++)
        w[i] = ROL(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
        else { f = b ^ c ^ d; k = 0xCA62C1D6; }
        uint32_t t = ROL(a, 5) + f + e + k + w[i];
        e = d; d = c; c = ROL(b, 30); b = a; a = t;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e;
}

static void sha1_init(struct sha1 *s)
{
    s->h[0] = 0x67452301; s->h[1] = 0xEFCDAB89; s->h[2] = 0x98BADCFE; s->h[3] = 0x10325476; s->h[4] = 0xC3D2E1F0;
    s->len = 0;
    s->n = 0;
}

static void sha1_update(struct sha1 *s, const void *data, size_t n)
{
    const uint8_t *p = data;
    s->len += n;
    while (n) {
        size_t k = 64 - s->n < n ? 64 - s->n : n;
        memcpy(s->blk + s->n, p, k);
        s->n += k;
        p += k;
        n -= k;
        if (s->n == 64) {
            sha1_block(s, s->blk);
            s->n = 0;
        }
    }
}

static void sha1_final(struct sha1 *s, uint8_t out[20])
{
    uint64_t bits = s->len * 8;
    uint8_t pad = 0x80, z = 0;
    sha1_update(s, &pad, 1);
    while (s->n != 56)
        sha1_update(s, &z, 1);
    uint8_t l[8];
    for (int i = 0; i < 8; i++)
        l[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha1_update(s, l, 8);
    for (int i = 0; i < 5; i++) {
        out[4 * i] = (uint8_t)(s->h[i] >> 24);
        out[4 * i + 1] = (uint8_t)(s->h[i] >> 16);
        out[4 * i + 2] = (uint8_t)(s->h[i] >> 8);
        out[4 * i + 3] = (uint8_t)s->h[i];
    }
}

static void hex(const uint8_t id[20], char out[41])
{
    static const char d[] = "0123456789abcdef";
    for (int i = 0; i < 20; i++) {
        out[2 * i] = d[id[i] >> 4];
        out[2 * i + 1] = d[id[i] & 15];
    }
    out[40] = 0;
}

static bool unhex(const char *s, uint8_t id[20])
{
    for (int i = 0; i < 20; i++) {
        int v = 0;
        for (int k = 0; k < 2; k++) {
            char c = s[2 * i + k];
            int x = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (x < 0)
                return false;
            v = v * 16 + x;
        }
        id[i] = (uint8_t)v;
    }
    return true;
}

static const uint8_t ZERO_ID[20];

/* ---- repository and objects -------------------------------------------------------- */

static char gitdir[1024] = ".git";
static char worktree[1024] = ".";

static void find_repo(void)
{
    char cwd[1024];
    if (!getcwd(cwd, sizeof cwd))
        die("getcwd: %s", strerror(errno));
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", cwd);
    for (;;) {
        char probe[1100];
        snprintf(probe, sizeof probe, "%s/.git/HEAD", strcmp(dir, "/") ? dir : "");
        struct stat st;
        if (stat(probe, &st) == 0) {
            snprintf(worktree, sizeof worktree, "%s", dir);
            snprintf(gitdir, sizeof gitdir, "%s/.git", strcmp(dir, "/") ? dir : "");
            return;
        }
        char *s = strrchr(dir, '/');
        if (!s || s == dir) {
            if (strcmp(dir, "/")) {
                strcpy(dir, "/");
                continue;
            }
            die("not a git repository (or any of the parent directories): .git");
        }
        *s = 0;
    }
}

/* Path of the worktree-relative file `rel` given the current directory. */
static char cwd_prefix[1024]; /* cwd relative to the worktree, "" or "dir/" */

static void compute_prefix(void)
{
    char cwd[1024];
    if (!getcwd(cwd, sizeof cwd))
        die("getcwd");
    size_t wl = strlen(worktree);
    cwd_prefix[0] = 0;
    if (!strncmp(cwd, worktree, wl) && cwd[wl] == '/')
        snprintf(cwd_prefix, sizeof cwd_prefix, "%s/", cwd + wl + 1);
}

static void obj_path(const uint8_t id[20], char *out, size_t cap)
{
    char h[41];
    hex(id, h);
    snprintf(out, cap, "%s/objects/%.2s/%s", gitdir, h, h + 2);
}

static const char *type_names[] = { "", "commit", "tree", "blob", "tag" };

static void hash_object(const char *type, const void *data, size_t len, uint8_t id[20])
{
    char hdr[64];
    int hl = snprintf(hdr, sizeof hdr, "%s %zu", type, len) + 1;
    struct sha1 s;
    sha1_init(&s);
    sha1_update(&s, hdr, (size_t)hl);
    sha1_update(&s, data, len);
    sha1_final(&s, id);
}

static void write_object(const char *type, const void *data, size_t len, uint8_t id[20])
{
    hash_object(type, data, len, id);
    char path[1100];
    obj_path(id, path, sizeof path);
    struct stat st;
    if (stat(path, &st) == 0)
        return;
    char hdr[64];
    int hl = snprintf(hdr, sizeof hdr, "%s %zu", type, len) + 1;
    size_t rawlen = (size_t)hl + len;
    uint8_t *raw = xmalloc(rawlen);
    memcpy(raw, hdr, (size_t)hl);
    memcpy(raw + hl, data, len);
    uLongf zl = compressBound((uLong)rawlen);
    uint8_t *z = xmalloc(zl);
    if (compress2(z, &zl, raw, (uLong)rawlen, Z_DEFAULT_COMPRESSION) != Z_OK)
        die("zlib");
    write_file(path, z, zl, 0444);
    free(raw);
    free(z);
}

/* Inflates a whole zlib stream. */
static bool inflate_all(const uint8_t *in, size_t inlen, struct buf *out, size_t *consumed, size_t hint)
{
    z_stream zs;
    memset(&zs, 0, sizeof zs);
    if (inflateInit(&zs) != Z_OK)
        return false;
    memset(out, 0, sizeof *out);
    size_t cap = hint ? hint + 1 : 4096;
    out->p = xmalloc(cap);
    out->cap = cap;
    zs.next_in = (Bytef *)in;
    zs.avail_in = (uInt)inlen;
    int r;
    do {
        if (out->len + 1 >= out->cap) {
            out->cap *= 2;
            out->p = xrealloc(out->p, out->cap);
        }
        zs.next_out = out->p + out->len;
        zs.avail_out = (uInt)(out->cap - out->len - 1);
        r = inflate(&zs, Z_NO_FLUSH);
        out->len = out->cap - 1 - zs.avail_out;
        if (r == Z_BUF_ERROR && zs.avail_in == 0)
            break;
    } while (r == Z_OK || (r == Z_BUF_ERROR && zs.avail_out == 0));
    out->p[out->len] = 0;
    if (consumed)
        *consumed = inlen - zs.avail_in;
    inflateEnd(&zs);
    return r == Z_STREAM_END;
}

/* Reads an object: returns the type index (1..4) or 0 if missing. */
static int read_object(const uint8_t id[20], struct buf *data)
{
    char path[1100];
    obj_path(id, path, sizeof path);
    struct buf z;
    if (!read_file(path, &z))
        return 0;
    struct buf raw;
    if (!inflate_all(z.p, z.len, &raw, NULL, 0))
        die("corrupt object %s", path);
    free(z.p);
    char *sp = memchr(raw.p, ' ', raw.len), *nul = memchr(raw.p, 0, raw.len);
    if (!sp || !nul || nul < sp)
        die("bad object header in %s", path);
    int type = 0;
    for (int t = 1; t <= 4; t++)
        if ((size_t)(sp - (char *)raw.p) == strlen(type_names[t]) && !memcmp(raw.p, type_names[t], strlen(type_names[t])))
            type = t;
    size_t hl = (size_t)(nul - (char *)raw.p) + 1;
    memset(data, 0, sizeof *data);
    bput(data, raw.p + hl, raw.len - hl);
    free(raw.p);
    return type;
}

/* ---- refs ----------------------------------------------------------------------- */

static bool read_ref_file(const char *name, char *out, size_t cap)
{
    char path[1100];
    snprintf(path, sizeof path, "%s/%s", gitdir, name);
    struct buf b;
    if (!read_file(path, &b))
        return false;
    size_t n = b.len;
    while (n && (b.p[n - 1] == '\n' || b.p[n - 1] == '\r'))
        n--;
    if (n >= cap)
        n = cap - 1;
    memcpy(out, b.p, n);
    out[n] = 0;
    free(b.p);
    return true;
}

/* The ref HEAD points to ("refs/heads/main"). */
static void head_ref(char *out, size_t cap)
{
    char h[256];
    if (!read_ref_file("HEAD", h, sizeof h))
        die("no HEAD");
    if (strncmp(h, "ref: ", 5))
        die("detached HEAD is not supported");
    snprintf(out, cap, "%s", h + 5);
}

static bool resolve_ref(const char *name, uint8_t id[20])
{
    char v[256];
    if (read_ref_file(name, v, sizeof v)) {
        if (!strncmp(v, "ref: ", 5))
            return resolve_ref(v + 5, id);
        return strlen(v) >= 40 && unhex(v, id);
    }
    /* packed-refs */
    char path[1100];
    snprintf(path, sizeof path, "%s/packed-refs", gitdir);
    struct buf b;
    if (!read_file(path, &b))
        return false;
    bool found = false;
    for (char *l = (char *)b.p; l && *l;) {
        char *e = strchr(l, '\n');
        if (e)
            *e = 0;
        if (strlen(l) > 41 && l[40] == ' ' && !strcmp(l + 41, name) && unhex(l, id))
            found = true;
        l = e ? e + 1 : NULL;
    }
    free(b.p);
    return found;
}

static bool head_commit(uint8_t id[20])
{
    char ref[256];
    head_ref(ref, sizeof ref);
    return resolve_ref(ref, id);
}

static void update_ref(const char *name, const uint8_t id[20])
{
    char path[1100], h[42];
    snprintf(path, sizeof path, "%s/%s", gitdir, name);
    hex(id, h);
    h[40] = '\n';
    write_file(path, h, 41, 0644);
}

/* Resolves a revision: HEAD, a ref name, a branch, or a (possibly short) hex id. */
static bool resolve_rev(const char *rev, uint8_t id[20])
{
    if (!strcmp(rev, "HEAD"))
        return head_commit(id);
    char name[300];
    snprintf(name, sizeof name, "refs/heads/%s", rev);
    if (resolve_ref(rev, id) || resolve_ref(name, id))
        return true;
    size_t n = strlen(rev);
    if (n == 40 && unhex(rev, id))
        return true;
    if (n >= 4 && n < 40) {
        char dir[1100];
        snprintf(dir, sizeof dir, "%s/objects/%.2s", gitdir, rev);
        DIR *d = opendir(dir);
        if (!d)
            return false;
        struct dirent *e;
        int hits = 0;
        while ((e = readdir(d))) {
            if (strlen(e->d_name) == 38 && !strncmp(e->d_name, rev + 2, n - 2)) {
                char full[41];
                snprintf(full, sizeof full, "%.2s%s", rev, e->d_name);
                unhex(full, id);
                hits++;
            }
        }
        closedir(d);
        return hits == 1;
    }
    return false;
}

/* ---- the index (DIRC version 2) ----------------------------------------------------- */

struct ientry {
    uint32_t ctime_s, ctime_ns, mtime_s, mtime_ns, dev, ino, mode, uid, gid, size;
    uint8_t id[20];
    char *path;
};

struct index {
    struct ientry *v;
    size_t n, cap;
};

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void put_be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

static int ientry_cmp(const void *a, const void *b)
{
    return strcmp(((const struct ientry *)a)->path, ((const struct ientry *)b)->path);
}

static void read_index(struct index *ix)
{
    memset(ix, 0, sizeof *ix);
    char path[1100];
    snprintf(path, sizeof path, "%s/index", gitdir);
    struct buf b;
    if (!read_file(path, &b))
        return;
    if (b.len < 12 + 20 || memcmp(b.p, "DIRC", 4) || be32(b.p + 4) != 2)
        die("unsupported index (only version 2)");
    uint32_t n = be32(b.p + 8);
    size_t off = 12;
    for (uint32_t i = 0; i < n; i++) {
        if (off + 62 > b.len)
            die("index truncated");
        const uint8_t *e = b.p + off;
        struct ientry x;
        x.ctime_s = be32(e); x.ctime_ns = be32(e + 4); x.mtime_s = be32(e + 8); x.mtime_ns = be32(e + 12);
        x.dev = be32(e + 16); x.ino = be32(e + 20); x.mode = be32(e + 24); x.uid = be32(e + 28);
        x.gid = be32(e + 32); x.size = be32(e + 36);
        memcpy(x.id, e + 40, 20);
        unsigned flags = (unsigned)e[60] << 8 | e[61];
        size_t nl = flags & 0xfff;
        if (nl == 0xfff)
            nl = strlen((const char *)e + 62);
        x.path = xmalloc(nl + 1);
        memcpy(x.path, e + 62, nl);
        x.path[nl] = 0;
        size_t elen = (62 + nl + 8) & ~(size_t)7;
        off += elen;
        if (ix->n == ix->cap) {
            ix->cap = ix->cap ? ix->cap * 2 : 64;
            ix->v = xrealloc(ix->v, ix->cap * sizeof *ix->v);
        }
        ix->v[ix->n++] = x;
    }
    free(b.p);
}

static void write_index(struct index *ix)
{
    qsort(ix->v, ix->n, sizeof *ix->v, ientry_cmp);
    struct buf b = { 0 };
    uint8_t h[12];
    memcpy(h, "DIRC", 4);
    put_be32(h + 4, 2);
    put_be32(h + 8, (uint32_t)ix->n);
    bput(&b, h, 12);
    for (size_t i = 0; i < ix->n; i++) {
        struct ientry *x = &ix->v[i];
        size_t nl = strlen(x->path);
        size_t elen = (62 + nl + 8) & ~(size_t)7;
        uint8_t *e = calloc(1, elen);
        put_be32(e, x->ctime_s); put_be32(e + 4, x->ctime_ns); put_be32(e + 8, x->mtime_s); put_be32(e + 12, x->mtime_ns);
        put_be32(e + 16, x->dev); put_be32(e + 20, x->ino); put_be32(e + 24, x->mode); put_be32(e + 28, x->uid);
        put_be32(e + 32, x->gid); put_be32(e + 36, x->size);
        memcpy(e + 40, x->id, 20);
        unsigned flags = nl < 0xfff ? (unsigned)nl : 0xfff;
        e[60] = (uint8_t)(flags >> 8);
        e[61] = (uint8_t)flags;
        memcpy(e + 62, x->path, nl);
        bput(&b, e, elen);
        free(e);
    }
    struct sha1 s;
    uint8_t d[20];
    sha1_init(&s);
    sha1_update(&s, b.p, b.len);
    sha1_final(&s, d);
    bput(&b, d, 20);
    char path[1100];
    snprintf(path, sizeof path, "%s/index", gitdir);
    write_file(path, b.p, b.len, 0644);
    free(b.p);
}

static struct ientry *index_find(struct index *ix, const char *path)
{
    for (size_t i = 0; i < ix->n; i++)
        if (!strcmp(ix->v[i].path, path))
            return &ix->v[i];
    return NULL;
}

static void index_remove(struct index *ix, const char *path)
{
    for (size_t i = 0; i < ix->n; i++)
        if (!strcmp(ix->v[i].path, path)) {
            free(ix->v[i].path);
            ix->v[i] = ix->v[--ix->n];
            return;
        }
}

static void wt_path(const char *rel, char *out, size_t cap) { snprintf(out, cap, "%s/%s", worktree, rel); }

static void stat_entry(struct ientry *x, const struct stat *st)
{
    x->ctime_s = (uint32_t)st->st_ctime;
    x->ctime_ns = 0;
    x->mtime_s = (uint32_t)st->st_mtime;
    x->mtime_ns = 0;
    x->dev = (uint32_t)st->st_dev;
    x->ino = (uint32_t)st->st_ino;
    x->mode = (st->st_mode & 0111) ? 0100755 : 0100644;
    x->uid = (uint32_t)st->st_uid;
    x->gid = (uint32_t)st->st_gid;
    x->size = (uint32_t)st->st_size;
}

static bool hash_worktree_file(const char *rel, uint8_t id[20], bool write)
{
    char full[1100];
    wt_path(rel, full, sizeof full);
    struct buf b;
    if (!read_file(full, &b))
        return false;
    if (write)
        write_object("blob", b.p, b.len, id);
    else
        hash_object("blob", b.p, b.len, id);
    free(b.p);
    return true;
}

/* ---- .gitignore (simple subset: one pattern per line, '#' comments, a
 * trailing '/' for directories, '*' '?' '[...]' globs, leading '/' anchors) --- */

static struct { char *pat; bool dir, anchored; } ignores[256];
static int nignores;

static void load_ignores(void)
{
    char path[1100];
    snprintf(path, sizeof path, "%s/.gitignore", worktree);
    struct buf b;
    if (!read_file(path, &b))
        return;
    for (char *l = (char *)b.p; l && *l && nignores < 256;) {
        char *e = strchr(l, '\n');
        if (e)
            *e = 0;
        size_t n = strlen(l);
        while (n && (l[n - 1] == '\r' || l[n - 1] == ' '))
            l[--n] = 0;
        if (n && l[0] != '#' && l[0] != '!') {
            bool dir = l[n - 1] == '/';
            if (dir)
                l[--n] = 0;
            bool anch = l[0] == '/';
            ignores[nignores].pat = xstrdup(anch ? l + 1 : l);
            ignores[nignores].dir = dir;
            ignores[nignores].anchored = anch || strchr(l + (anch ? 1 : 0), '/') != NULL;
            nignores++;
        }
        l = e ? e + 1 : NULL;
    }
    free(b.p);
}

static bool ignored(const char *rel, bool is_dir)
{
    const char *base = strrchr(rel, '/');
    base = base ? base + 1 : rel;
    for (int i = 0; i < nignores; i++) {
        if (ignores[i].dir && !is_dir)
            continue;
        if (ignores[i].anchored ? !fnmatch(ignores[i].pat, rel, 0) : !fnmatch(ignores[i].pat, base, 0))
            return true;
    }
    return false;
}

/* Lists worktree files under `rel` (a file or directory), sorted. */
static void list_worktree(const char *rel, char ***out, size_t *n, size_t *cap)
{
    char full[1100];
    wt_path(rel[0] ? rel : ".", full, sizeof full);
    struct stat st;
    if (stat(full, &st) < 0)
        return;
    if (!S_ISDIR(st.st_mode)) {
        if (*n == *cap) {
            *cap = *cap ? *cap * 2 : 128;
            *out = xrealloc(*out, *cap * sizeof **out);
        }
        (*out)[(*n)++] = xstrdup(rel);
        return;
    }
    DIR *d = opendir(full);
    if (!d)
        return;
    char **names = NULL;
    size_t nn = 0, nc = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || !strcmp(e->d_name, ".git"))
            continue;
        if (nn == nc) {
            nc = nc ? nc * 2 : 64;
            names = xrealloc(names, nc * sizeof *names);
        }
        names[nn++] = xstrdup(e->d_name);
    }
    closedir(d);
    for (size_t i = 1; i < nn; i++)
        for (size_t j = i; j > 0 && strcmp(names[j - 1], names[j]) > 0; j--) {
            char *t = names[j];
            names[j] = names[j - 1];
            names[j - 1] = t;
        }
    for (size_t i = 0; i < nn; i++) {
        char child[1024];
        snprintf(child, sizeof child, "%s%s%s", rel, rel[0] ? "/" : "", names[i]);
        char cf[1100];
        wt_path(child, cf, sizeof cf);
        struct stat cs;
        bool isd = stat(cf, &cs) == 0 && S_ISDIR(cs.st_mode);
        if (!ignored(child, isd))
            list_worktree(child, out, n, cap);
        free(names[i]);
    }
    free(names);
}

/* "dir/../x" style arguments are normalised against the cwd prefix. */
static void arg_path(const char *arg, char *out, size_t cap)
{
    char tmp[2048];
    snprintf(tmp, sizeof tmp, "%s%s", cwd_prefix, arg);
    char *parts[256];
    int np = 0;
    for (char *t = strtok(tmp, "/"); t; t = strtok(NULL, "/")) {
        if (!strcmp(t, "."))
            continue;
        if (!strcmp(t, "..")) {
            if (np)
                np--;
            continue;
        }
        if (np < 256)
            parts[np++] = t;
    }
    out[0] = 0;
    for (int i = 0; i < np; i++)
        snprintf(out + strlen(out), cap - strlen(out), "%s%s", i ? "/" : "", parts[i]);
}

/* ---- trees ------------------------------------------------------------------------ */

struct tentry {
    unsigned mode;
    char *name;
    uint8_t id[20];
};

static size_t parse_tree(const struct buf *b, struct tentry **out)
{
    size_t n = 0, cap = 0;
    *out = NULL;
    for (size_t off = 0; off < b->len;) {
        const char *sp = memchr(b->p + off, ' ', b->len - off);
        if (!sp)
            break;
        const char *nul = memchr(sp, 0, b->len - (size_t)((const uint8_t *)sp - b->p));
        if (!nul || (size_t)((const uint8_t *)nul - b->p) + 21 > b->len)
            break;
        if (n == cap) {
            cap = cap ? cap * 2 : 32;
            *out = xrealloc(*out, cap * sizeof **out);
        }
        (*out)[n].mode = (unsigned)strtoul((const char *)b->p + off, NULL, 8);
        (*out)[n].name = xstrdup(sp + 1);
        memcpy((*out)[n].id, nul + 1, 20);
        n++;
        off = (size_t)((const uint8_t *)nul - b->p) + 21;
    }
    return n;
}

/* Flattens a tree into path -> (mode, id), sorted. */
struct flat {
    char *path;
    unsigned mode;
    uint8_t id[20];
};
struct flats {
    struct flat *v;
    size_t n, cap;
};

static void flatten(const uint8_t tree[20], const char *prefix, struct flats *out)
{
    struct buf b;
    if (read_object(tree, &b) != 2)
        die("bad tree object");
    struct tentry *te;
    size_t n = parse_tree(&b, &te);
    free(b.p);
    for (size_t i = 0; i < n; i++) {
        char path[1024];
        snprintf(path, sizeof path, "%s%s", prefix, te[i].name);
        if (te[i].mode == 040000) {
            char sub[1100];
            snprintf(sub, sizeof sub, "%s/", path);
            flatten(te[i].id, sub, out);
        } else {
            if (out->n == out->cap) {
                out->cap = out->cap ? out->cap * 2 : 128;
                out->v = xrealloc(out->v, out->cap * sizeof *out->v);
            }
            out->v[out->n].path = xstrdup(path);
            out->v[out->n].mode = te[i].mode;
            memcpy(out->v[out->n].id, te[i].id, 20);
            out->n++;
        }
        free(te[i].name);
    }
    free(te);
}

static int flat_cmp(const void *a, const void *b) { return strcmp(((const struct flat *)a)->path, ((const struct flat *)b)->path); }

static void head_flat(struct flats *out)
{
    memset(out, 0, sizeof *out);
    uint8_t c[20];
    if (!head_commit(c))
        return;
    struct buf b;
    if (read_object(c, &b) != 1)
        die("HEAD is not a commit");
    uint8_t tree[20];
    if (strncmp((char *)b.p, "tree ", 5) || !unhex((char *)b.p + 5, tree))
        die("bad commit");
    free(b.p);
    flatten(tree, "", out);
    qsort(out->v, out->n, sizeof *out->v, flat_cmp);
}

/* Writes tree objects for index entries [lo, hi) that share `prefix`. git
 * sorts tree entries by name with directories compared as "name/". */
struct tbuild {
    char name[256];
    unsigned mode;
    uint8_t id[20];
};

static int tbuild_cmp(const void *a, const void *b)
{
    const struct tbuild *x = a, *y = b;
    char kx[300], ky[300];
    snprintf(kx, sizeof kx, "%s%s", x->name, x->mode == 040000 ? "/" : "");
    snprintf(ky, sizeof ky, "%s%s", y->name, y->mode == 040000 ? "/" : "");
    return strcmp(kx, ky);
}

static void build_tree(struct index *ix, size_t lo, size_t hi, size_t plen, uint8_t out[20])
{
    struct tbuild *ents = xmalloc((hi - lo + 1) * sizeof *ents);
    size_t ne = 0;
    for (size_t i = lo; i < hi;) {
        const char *rest = ix->v[i].path + plen;
        const char *slash = strchr(rest, '/');
        if (!slash) {
            snprintf(ents[ne].name, sizeof ents[ne].name, "%s", rest);
            ents[ne].mode = ix->v[i].mode;
            memcpy(ents[ne].id, ix->v[i].id, 20);
            ne++;
            i++;
            continue;
        }
        size_t dl = (size_t)(slash - rest);
        size_t j = i;
        while (j < hi && !strncmp(ix->v[j].path + plen, rest, dl) && ix->v[j].path[plen + dl] == '/')
            j++;
        snprintf(ents[ne].name, sizeof ents[ne].name, "%.*s", (int)dl, rest);
        ents[ne].mode = 040000;
        build_tree(ix, i, j, plen + dl + 1, ents[ne].id);
        ne++;
        i = j;
    }
    qsort(ents, ne, sizeof *ents, tbuild_cmp);
    struct buf b = { 0 };
    bput(&b, "", 0);
    for (size_t i = 0; i < ne; i++) {
        bprintf(&b, "%o %s", ents[i].mode, ents[i].name);
        bput(&b, "", 1);
        bput(&b, ents[i].id, 20);
    }
    write_object("tree", b.p, b.len, out);
    free(b.p);
    free(ents);
}

/* ---- identity and config ---------------------------------------------------------------- */

static bool config_get(const char *section, const char *key, char *out, size_t cap)
{
    char path[1100];
    snprintf(path, sizeof path, "%s/config", gitdir);
    struct buf b;
    if (!read_file(path, &b))
        return false;
    bool in = false, found = false;
    for (char *l = (char *)b.p; l && *l;) {
        char *e = strchr(l, '\n');
        if (e)
            *e = 0;
        while (*l == ' ' || *l == '\t')
            l++;
        if (*l == '[') {
            char *r = strchr(l, ']');
            in = r && (size_t)(r - l - 1) == strlen(section) && !strncmp(l + 1, section, strlen(section));
        } else if (in) {
            char *eq = strchr(l, '=');
            if (eq) {
                char *k = l, *ke = eq;
                while (ke > k && (ke[-1] == ' ' || ke[-1] == '\t'))
                    ke--;
                char *v = eq + 1;
                while (*v == ' ' || *v == '\t')
                    v++;
                if ((size_t)(ke - k) == strlen(key) && !strncmp(k, key, strlen(key))) {
                    snprintf(out, cap, "%s", v);
                    size_t n = strlen(out);
                    while (n && (out[n - 1] == '\r' || out[n - 1] == ' '))
                        out[--n] = 0;
                    found = true;
                }
            }
        }
        l = e ? e + 1 : NULL;
    }
    free(b.p);
    return found;
}

static void ident(const char *who, char *out, size_t cap)
{
    char nk[64], ek[64], dk[64], name[128], email[128], date[64];
    snprintf(nk, sizeof nk, "GIT_%s_NAME", who);
    snprintf(ek, sizeof ek, "GIT_%s_EMAIL", who);
    snprintf(dk, sizeof dk, "GIT_%s_DATE", who);
    const char *n = getenv(nk), *e = getenv(ek), *d = getenv(dk);
    if (!n && config_get("user", "name", name, sizeof name))
        n = name;
    if (!e && config_get("user", "email", email, sizeof email))
        e = email;
    if (d)
        snprintf(date, sizeof date, "%s", d);
    else
        snprintf(date, sizeof date, "%lld +0000", (long long)time(NULL));
    snprintf(out, cap, "%s <%s> %s", n ? n : "Aurora User", e ? e : "user@aurora", date);
}

/* ---- commands ---------------------------------------------------------------------------- */

static int cmd_init(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : ".";
    char g[1100];
    snprintf(g, sizeof g, "%s/.git", dir);
    mkdirs(g);
    const char *subs[] = { "objects", "objects/info", "objects/pack", "refs", "refs/heads", "refs/tags", "info", "hooks" };
    for (size_t i = 0; i < sizeof subs / sizeof *subs; i++) {
        char p[1200];
        snprintf(p, sizeof p, "%s/%s", g, subs[i]);
        mkdirs(p);
    }
    char p[1200];
    struct stat st;
    snprintf(p, sizeof p, "%s/HEAD", g);
    bool existed = stat(p, &st) == 0;
    if (!existed) {
        write_file(p, "ref: refs/heads/main\n", 21, 0644);
        snprintf(p, sizeof p, "%s/config", g);
        const char *cfg = "[core]\n\trepositoryformatversion = 0\n\tfilemode = true\n\tbare = false\n";
        write_file(p, cfg, strlen(cfg), 0644);
        snprintf(p, sizeof p, "%s/description", g);
        const char *desc = "Unnamed repository; edit this file 'description' to name the repository.\n";
        write_file(p, desc, strlen(desc), 0644);
    }
    char abs[1024];
    if (chdir(dir) == 0 && getcwd(abs, sizeof abs))
        printf("%s empty Git repository in %s/.git/\n", existed ? "Reinitialized existing" : "Initialized", abs);
    return 0;
}

static int cmd_add(int argc, char **argv)
{
    find_repo();
    compute_prefix();
    load_ignores();
    struct index ix;
    read_index(&ix);
    if (argc < 2)
        die("nothing specified, nothing added");
    for (int i = 1; i < argc; i++) {
        char rel[1024];
        arg_path(argv[i], rel, sizeof rel);
        char **files = NULL;
        size_t n = 0, cap = 0;
        list_worktree(rel, &files, &n, &cap);
        /* files in the index under `rel` that are gone from the worktree */
        size_t rl = strlen(rel);
        for (size_t k = 0; k < ix.n;) {
            const char *p = ix.v[k].path;
            bool under = !rl || !strcmp(p, rel) || (!strncmp(p, rel, rl) && p[rl] == '/');
            char full[1100];
            wt_path(p, full, sizeof full);
            struct stat st;
            if (under && stat(full, &st) < 0)
                index_remove(&ix, p);
            else
                k++;
        }
        if (!n && rl) {
            char full[1100];
            wt_path(rel, full, sizeof full);
            struct stat st;
            if (stat(full, &st) < 0)
                die("pathspec '%s' did not match any files", argv[i]);
        }
        for (size_t k = 0; k < n; k++) {
            char full[1100];
            wt_path(files[k], full, sizeof full);
            struct stat st;
            if (stat(full, &st) < 0)
                continue;
            struct ientry *x = index_find(&ix, files[k]);
            if (!x) {
                if (ix.n == ix.cap) {
                    ix.cap = ix.cap ? ix.cap * 2 : 64;
                    ix.v = xrealloc(ix.v, ix.cap * sizeof *ix.v);
                }
                x = &ix.v[ix.n++];
                memset(x, 0, sizeof *x);
                x->path = xstrdup(files[k]);
            }
            stat_entry(x, &st);
            if (!hash_worktree_file(files[k], x->id, true))
                die("cannot read %s", files[k]);
            free(files[k]);
        }
        free(files);
    }
    write_index(&ix);
    return 0;
}

static int cmd_rm(int argc, char **argv)
{
    find_repo();
    compute_prefix();
    bool cached = false;
    struct index ix;
    read_index(&ix);
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--cached")) {
            cached = true;
            continue;
        }
        char rel[1024];
        arg_path(argv[i], rel, sizeof rel);
        if (!index_find(&ix, rel))
            die("pathspec '%s' did not match any files", argv[i]);
        index_remove(&ix, rel);
        if (!cached) {
            char full[1100];
            wt_path(rel, full, sizeof full);
            unlink(full);
        }
        printf("rm '%s'\n", rel);
    }
    write_index(&ix);
    return 0;
}

static int cmd_commit(int argc, char **argv)
{
    find_repo();
    const char *msg = NULL;
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "-m") && i + 1 < argc)
            msg = argv[++i];
    if (!msg)
        die("commit needs -m MESSAGE");
    struct index ix;
    read_index(&ix);
    qsort(ix.v, ix.n, sizeof *ix.v, ientry_cmp);
    uint8_t tree[20], parent[20], cid[20];
    build_tree(&ix, 0, ix.n, 0, tree);
    bool has_parent = head_commit(parent);
    if (has_parent) {
        struct buf pb;
        read_object(parent, &pb);
        uint8_t ptree[20];
        if (!strncmp((char *)pb.p, "tree ", 5) && unhex((char *)pb.p + 5, ptree) && !memcmp(ptree, tree, 20)) {
            printf("nothing to commit, working tree clean\n");
            return 1;
        }
        free(pb.p);
    }
    char th[41], ph[41], author[512], committer[512];
    hex(tree, th);
    ident("AUTHOR", author, sizeof author);
    ident("COMMITTER", committer, sizeof committer);
    struct buf b = { 0 };
    bprintf(&b, "tree %s\n", th);
    if (has_parent) {
        hex(parent, ph);
        bprintf(&b, "parent %s\n", ph);
    }
    bprintf(&b, "author %s\ncommitter %s\n\n%s", author, committer, msg);
    if (!b.len || b.p[b.len - 1] != '\n')
        bputs(&b, "\n");
    write_object("commit", b.p, b.len, cid);
    char ref[256];
    head_ref(ref, sizeof ref);
    update_ref(ref, cid);
    char ch[41];
    hex(cid, ch);
    const char *br = strrchr(ref, '/');
    char first[256];
    snprintf(first, sizeof first, "%s", msg);
    char *nl = strchr(first, '\n');
    if (nl)
        *nl = 0;
    printf("[%s%s %.7s] %s\n", br ? br + 1 : ref, has_parent ? "" : " (root-commit)", ch, first);
    free(b.p);
    return 0;
}

static int cmd_log(int argc, char **argv)
{
    find_repo();
    long limit = -1;
    bool oneline = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--oneline"))
            oneline = true;
        else if (!strcmp(argv[i], "-n") && i + 1 < argc)
            limit = atol(argv[++i]);
        else if (argv[i][0] == '-' && isdigit((unsigned char)argv[i][1]))
            limit = atol(argv[i] + 1);
    }
    uint8_t c[20];
    if (!head_commit(c)) {
        fprintf(stderr, "fatal: your current branch does not have any commits yet\n");
        return 128;
    }
    for (long k = 0; limit < 0 || k < limit; k++) {
        struct buf b;
        if (read_object(c, &b) != 1)
            die("bad commit");
        char h[41];
        hex(c, h);
        char *body = strstr((char *)b.p, "\n\n");
        body = body ? body + 2 : (char *)b.p + b.len;
        if (oneline) {
            char *e = strchr(body, '\n');
            printf("%.7s %.*s\n", h, e ? (int)(e - body) : (int)strlen(body), body);
        } else {
            printf("commit %s\n", h);
            char *a = strstr((char *)b.p, "\nauthor ");
            if (a) {
                a += 8;
                char *e = strchr(a, '\n');
                char line[512];
                snprintf(line, sizeof line, "%.*s", (int)(e - a), a);
                char *gt = strrchr(line, '>');
                if (gt) {
                    long long t = atoll(gt + 2);
                    gt[1] = 0;
                    time_t tt = (time_t)t;
                    struct tm tm;
                    gmtime_r(&tt, &tm);
                    char ds[64];
                    strftime(ds, sizeof ds, "%a %b %e %H:%M:%S %Y", &tm);
                    printf("Author: %s\nDate:   %s +0000\n", line, ds);
                }
            }
            printf("\n");
            for (char *l = body; *l;) {
                char *e = strchr(l, '\n');
                printf("    %.*s\n", e ? (int)(e - l) : (int)strlen(l), l);
                if (!e)
                    break;
                l = e + 1;
            }
            printf("\n");
        }
        char *p = strstr((char *)b.p, "\nparent ");
        bool more = p && unhex(p + 8, c);
        free(b.p);
        if (!more)
            break;
    }
    return 0;
}

static int cmd_ls_files(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    find_repo();
    struct index ix;
    read_index(&ix);
    qsort(ix.v, ix.n, sizeof *ix.v, ientry_cmp);
    for (size_t i = 0; i < ix.n; i++)
        printf("%s\n", ix.v[i].path);
    return 0;
}

static int cmd_cat_file(int argc, char **argv)
{
    find_repo();
    if (argc != 3)
        die("usage: git cat-file -p|-t|-s OBJECT");
    uint8_t id[20];
    if (!resolve_rev(argv[2], id))
        die("Not a valid object name %s", argv[2]);
    struct buf b;
    int t = read_object(id, &b);
    if (!t)
        die("object not found");
    if (!strcmp(argv[1], "-t"))
        printf("%s\n", type_names[t]);
    else if (!strcmp(argv[1], "-s"))
        printf("%zu\n", b.len);
    else if (t == 2) {
        struct tentry *te;
        size_t n = parse_tree(&b, &te);
        for (size_t i = 0; i < n; i++) {
            char h[41];
            hex(te[i].id, h);
            printf("%06o %s %s\t%s\n", te[i].mode, te[i].mode == 040000 ? "tree" : "blob", h, te[i].name);
        }
    } else {
        fwrite(b.p, 1, b.len, stdout);
    }
    return 0;
}

static int cmd_rev_parse(int argc, char **argv)
{
    find_repo();
    bool shorten = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--short")) {
            shorten = true;
            continue;
        }
        uint8_t id[20];
        if (!resolve_rev(argv[i], id))
            die("ambiguous argument '%s': unknown revision", argv[i]);
        char h[41];
        hex(id, h);
        printf("%.*s\n", shorten ? 7 : 40, h);
    }
    return 0;
}

/* ---- diff (Myers, unified, 3 lines of context) ------------------------------------------------ */

struct lines {
    const char **s;
    size_t *len;
    size_t n;
};

static void split_lines(const struct buf *b, struct lines *l)
{
    l->n = 0;
    size_t cap = 64;
    l->s = xmalloc(cap * sizeof *l->s);
    l->len = xmalloc(cap * sizeof *l->len);
    for (size_t i = 0; i < b->len;) {
        size_t j = i;
        while (j < b->len && b->p[j] != '\n')
            j++;
        if (j < b->len)
            j++;
        if (l->n == cap) {
            cap *= 2;
            l->s = xrealloc(l->s, cap * sizeof *l->s);
            l->len = xrealloc(l->len, cap * sizeof *l->len);
        }
        l->s[l->n] = (const char *)b->p + i;
        l->len[l->n] = j - i;
        l->n++;
        i = j;
    }
}

static bool line_eq(const struct lines *a, size_t i, const struct lines *b, size_t j)
{
    return a->len[i] == b->len[j] && !memcmp(a->s[i], b->s[j], a->len[i]);
}

/* edit script: ops[k] = ' ' (both), '-' (a only), '+' (b only) */
static char *myers(const struct lines *a, const struct lines *b, size_t *nops)
{
    long n = (long)a->n, m = (long)b->n, max = n + m;
    long off = max + 1;
    long *v = xmalloc((size_t)(2 * max + 3) * sizeof *v);
    long **trace = xmalloc((size_t)(max + 1) * sizeof *trace);
    v[off + 1] = 0;
    long d;
    for (d = 0; d <= max; d++) {
        trace[d] = xmalloc((size_t)(2 * max + 3) * sizeof **trace);
        for (long k = -d; k <= d; k += 2) {
            long x = (k == -d || (k != d && v[off + k - 1] < v[off + k + 1])) ? v[off + k + 1] : v[off + k - 1] + 1;
            long y = x - k;
            while (x < n && y < m && line_eq(a, (size_t)x, b, (size_t)y))
                x++, y++;
            v[off + k] = x;
            if (x >= n && y >= m) {
                memcpy(trace[d], v, (size_t)(2 * max + 3) * sizeof *v);
                goto done;
            }
        }
        memcpy(trace[d], v, (size_t)(2 * max + 3) * sizeof *v);
    }
done:;
    char *ops = xmalloc((size_t)(n + m + 1));
    size_t no = 0;
    long x = n, y = m;
    for (long dd = d; dd > 0; dd--) {
        long *pv = trace[dd - 1];
        long k = x - y;
        long pk = (k == -dd || (k != dd && pv[off + k - 1] < pv[off + k + 1])) ? k + 1 : k - 1;
        long px = pv[off + pk], py = px - pk;
        while (x > px && y > py) {
            ops[no++] = ' ';
            x--, y--;
        }
        if (x == px)
            ops[no++] = '+', y--;
        else
            ops[no++] = '-', x--;
    }
    while (x > 0 && y > 0)
        ops[no++] = ' ', x--, y--;
    for (long i = 0; i <= d && i <= max; i++)
        free(trace[i]);
    free(trace);
    free(v);
    for (size_t i = 0; i < no / 2; i++) {
        char t = ops[i];
        ops[i] = ops[no - 1 - i];
        ops[no - 1 - i] = t;
    }
    *nops = no;
    return ops;
}

static void print_line(char tag, const char *s, size_t n)
{
    putchar(tag);
    fwrite(s, 1, n, stdout);
    if (!n || s[n - 1] != '\n')
        printf("\n\\ No newline at end of file\n");
}

static void unified(const char *path, const uint8_t ida[20], const struct buf *a, const uint8_t idb[20],
                    const struct buf *b, unsigned mode)
{
    char ha[41], hb[41];
    hex(ida, ha);
    hex(idb, hb);
    bool del = !memcmp(idb, ZERO_ID, 20) && b->len == 0 && !mode, add = !memcmp(ida, ZERO_ID, 20);
    printf("diff --git a/%s b/%s\n", path, path);
    if (add)
        printf("new file mode %06o\nindex 0000000..%.7s\n--- /dev/null\n+++ b/%s\n", mode, hb, path);
    else if (del)
        printf("deleted file mode 100644\nindex %.7s..0000000\n--- a/%s\n+++ /dev/null\n", ha, path);
    else
        printf("index %.7s..%.7s %06o\n--- a/%s\n+++ b/%s\n", ha, hb, mode, path, path);
    struct lines la, lb;
    split_lines(a, &la);
    split_lines(b, &lb);
    size_t no;
    char *ops = myers(&la, &lb, &no);
    /* group into hunks with 3 lines of context */
    size_t i = 0;
    while (i < no) {
        while (i < no && ops[i] == ' ')
            i++;
        if (i >= no)
            break;
        size_t start = i >= 3 ? i - 3 : 0, end = i;
        for (;;) {
            while (end < no && ops[end] != ' ')
                end++;
            size_t ctx = 0;
            while (end + ctx < no && ops[end + ctx] == ' ' && ctx < 7)
                ctx++;
            if (end + ctx < no && ctx < 7 && ops[end + ctx] != ' ') {
                end += ctx;
                continue;
            }
            end = end + (ctx < 3 ? ctx : 3);
            break;
        }
        size_t ai = 0, bi = 0;
        for (size_t k = 0; k < start; k++) {
            if (ops[k] != '+')
                ai++;
            if (ops[k] != '-')
                bi++;
        }
        size_t ac = 0, bc = 0;
        for (size_t k = start; k < end; k++) {
            if (ops[k] != '+')
                ac++;
            if (ops[k] != '-')
                bc++;
        }
        printf("@@ -%zu", ac ? ai + 1 : ai);
        if (ac != 1)
            printf(",%zu", ac);
        printf(" +%zu", bc ? bi + 1 : bi);
        if (bc != 1)
            printf(",%zu", bc);
        printf(" @@\n");
        for (size_t k = start; k < end; k++) {
            if (ops[k] == ' ') {
                print_line(' ', la.s[ai], la.len[ai]);
                ai++, bi++;
            } else if (ops[k] == '-') {
                print_line('-', la.s[ai], la.len[ai]);
                ai++;
            } else {
                print_line('+', lb.s[bi], lb.len[bi]);
                bi++;
            }
        }
        i = end;
    }
    free(ops);
    free(la.s);
    free(la.len);
    free(lb.s);
    free(lb.len);
}

static int cmd_diff(int argc, char **argv)
{
    find_repo();
    bool cached = argc > 1 && (!strcmp(argv[1], "--cached") || !strcmp(argv[1], "--staged"));
    struct index ix;
    read_index(&ix);
    qsort(ix.v, ix.n, sizeof *ix.v, ientry_cmp);
    if (cached) {
        struct flats h;
        head_flat(&h);
        size_t i = 0, j = 0;
        while (i < h.n || j < ix.n) {
            int c = i >= h.n ? 1 : j >= ix.n ? -1 : strcmp(h.v[i].path, ix.v[j].path);
            struct buf a = { 0 }, b = { 0 };
            bput(&a, "", 0);
            bput(&b, "", 0);
            if (c < 0) {
                read_object(h.v[i].id, &a);
                unified(h.v[i].path, h.v[i].id, &a, ZERO_ID, &b, 0);
                i++;
            } else if (c > 0) {
                read_object(ix.v[j].id, &b);
                unified(ix.v[j].path, ZERO_ID, &a, ix.v[j].id, &b, ix.v[j].mode);
                j++;
            } else {
                if (memcmp(h.v[i].id, ix.v[j].id, 20)) {
                    read_object(h.v[i].id, &a);
                    read_object(ix.v[j].id, &b);
                    unified(ix.v[j].path, h.v[i].id, &a, ix.v[j].id, &b, ix.v[j].mode);
                }
                i++, j++;
            }
            free(a.p);
            free(b.p);
        }
        return 0;
    }
    for (size_t j = 0; j < ix.n; j++) {
        uint8_t id[20];
        struct buf a = { 0 }, b = { 0 };
        if (!hash_worktree_file(ix.v[j].path, id, false)) {
            read_object(ix.v[j].id, &a);
            bput(&b, "", 0);
            unified(ix.v[j].path, ix.v[j].id, &a, ZERO_ID, &b, 0);
        } else if (memcmp(id, ix.v[j].id, 20)) {
            read_object(ix.v[j].id, &a);
            char full[1100];
            wt_path(ix.v[j].path, full, sizeof full);
            read_file(full, &b);
            unified(ix.v[j].path, ix.v[j].id, &a, id, &b, ix.v[j].mode);
        }
        free(a.p);
        free(b.p);
    }
    return 0;
}

static int cmd_status(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    find_repo();
    load_ignores();
    char ref[256];
    head_ref(ref, sizeof ref);
    printf("On branch %s\n", strrchr(ref, '/') ? strrchr(ref, '/') + 1 : ref);
    struct index ix;
    read_index(&ix);
    qsort(ix.v, ix.n, sizeof *ix.v, ientry_cmp);
    struct flats h;
    head_flat(&h);
    if (!h.n)
        printf("\nNo commits yet\n");
    bool any = false, hdr = false;
    size_t i = 0, j = 0;
    while (i < h.n || j < ix.n) {
        int c = i >= h.n ? 1 : j >= ix.n ? -1 : strcmp(h.v[i].path, ix.v[j].path);
        const char *what = NULL, *path = NULL;
        if (c < 0)
            what = "deleted:    ", path = h.v[i++].path;
        else if (c > 0)
            what = "new file:   ", path = ix.v[j++].path;
        else {
            if (memcmp(h.v[i].id, ix.v[j].id, 20))
                what = "modified:   ", path = ix.v[j].path;
            i++, j++;
        }
        if (what) {
            if (!hdr)
                printf("\nChanges to be committed:\n");
            hdr = any = true;
            printf("\t%s%s\n", what, path);
        }
    }
    hdr = false;
    for (size_t k = 0; k < ix.n; k++) {
        uint8_t id[20];
        const char *what = NULL;
        if (!hash_worktree_file(ix.v[k].path, id, false))
            what = "deleted:    ";
        else if (memcmp(id, ix.v[k].id, 20))
            what = "modified:   ";
        if (what) {
            if (!hdr)
                printf("\nChanges not staged for commit:\n");
            hdr = any = true;
            printf("\t%s%s\n", what, ix.v[k].path);
        }
    }
    char **files = NULL;
    size_t n = 0, cap = 0;
    list_worktree("", &files, &n, &cap);
    hdr = false;
    for (size_t k = 0; k < n; k++) {
        if (!index_find(&ix, files[k])) {
            if (!hdr)
                printf("\nUntracked files:\n");
            hdr = any = true;
            printf("\t%s\n", files[k]);
        }
    }
    if (!any)
        printf("nothing to commit, working tree clean\n");
    return 0;
}

/* ---- clone over smart HTTP --------------------------------------------------------------- */

struct url {
    char host[128];
    uint16_t port;
    char path[512];
};

static void parse_url(const char *u, struct url *out)
{
    if (strncmp(u, "http://", 7))
        die("only http:// URLs are supported (got %s)", u);
    const char *h = u + 7, *slash = strchr(h, '/');
    size_t hl = slash ? (size_t)(slash - h) : strlen(h);
    if (!hl || hl >= sizeof out->host)
        die("bad URL %s", u);
    memcpy(out->host, h, hl);
    out->host[hl] = 0;
    out->port = 80;
    char *colon = strchr(out->host, ':');
    if (colon) {
        *colon = 0;
        out->port = (uint16_t)atoi(colon + 1);
    }
    snprintf(out->path, sizeof out->path, "%s", slash ? slash : "/");
    size_t pl = strlen(out->path);
    while (pl > 1 && out->path[pl - 1] == '/')
        out->path[--pl] = 0;
}

/* One HTTP/1.1 request; returns the body (chunked decoding included). */
static void http(const struct url *u, const char *method, const char *path, const char *ctype, const struct buf *body,
                 struct buf *out)
{
    uint32_t ip;
    if (aurora_resolve(u->host, &ip, 5000))
        die("cannot resolve %s", u->host);
    int s = aurora_socket(AURORA_SOCK_TCP);
    if (s < 0 || aurora_connect(s, ip, u->port, 10000))
        die("cannot connect to %s:%u: %s", u->host, u->port, strerror(errno));
    struct buf req = { 0 };
    bprintf(&req, "%s %s HTTP/1.1\r\nHost: %s:%u\r\nUser-Agent: git/aurora-1.1\r\nAccept: */*\r\nConnection: close\r\n",
            method, path, u->host, u->port);
    if (body) {
        bprintf(&req, "Content-Type: %s\r\nContent-Length: %zu\r\n", ctype, body->len);
        bprintf(&req, "Accept: application/x-git-upload-pack-result\r\n");
    }
    bputs(&req, "\r\n");
    if (body)
        bput(&req, body->p, body->len);
    for (size_t off = 0; off < req.len;) {
        long n = aurora_send(s, req.p + off, req.len - off);
        if (n <= 0)
            die("send failed");
        off += (size_t)n;
    }
    free(req.p);
    struct buf resp = { 0 };
    bput(&resp, "", 0);
    for (;;) {
        char chunk[65536];
        long n = aurora_recv(s, chunk, sizeof chunk, 30000);
        if (n < 0)
            die("receive failed: %s", strerror(errno));
        if (n == 0)
            break;
        bput(&resp, chunk, (size_t)n);
    }
    close(s);
    char *he = strstr((char *)resp.p, "\r\n\r\n");
    if (!he)
        die("malformed HTTP response");
    *he = 0;
    if (strncmp((char *)resp.p, "HTTP/1.", 7) || strncmp((char *)resp.p + 8, " 200", 4))
        die("HTTP request %s %s failed: %.80s", method, path, (char *)resp.p);
    bool chunked = false;
    for (char *l = (char *)resp.p; l; l = strstr(l, "\r\n") ? strstr(l, "\r\n") + 2 : NULL) {
        if (!strncasecmp(l, "Transfer-Encoding:", 18) && strstr(l, "chunked"))
            chunked = true;
        if (!strstr(l, "\r\n"))
            break;
    }
    const uint8_t *p = (uint8_t *)he + 4, *end = resp.p + resp.len;
    memset(out, 0, sizeof *out);
    bput(out, "", 0);
    if (!chunked) {
        bput(out, p, (size_t)(end - p));
    } else {
        while (p < end) {
            unsigned long n = strtoul((const char *)p, NULL, 16);
            const uint8_t *nl = memchr(p, '\n', (size_t)(end - p));
            if (!nl)
                break;
            p = nl + 1;
            if (n == 0 || p + n > end)
                break;
            bput(out, p, n);
            p += n + 2;
        }
    }
    free(resp.p);
}

static void pkt(struct buf *b, const char *s)
{
    char h[5];
    snprintf(h, sizeof h, "%04zx", strlen(s) + 4);
    bput(b, h, 4);
    bputs(b, s);
}

/* pack objects in memory while deltas are resolved */
struct pobj {
    size_t off;
    int type;           /* 1..4 resolved; 6 ofs-delta, 7 ref-delta */
    size_t base_off;    /* ofs-delta */
    uint8_t base_id[20];/* ref-delta */
    struct buf data;
    uint8_t id[20];
    bool done;
};

static size_t delta_varint(const uint8_t **p, const uint8_t *end)
{
    size_t v = 0;
    int shift = 0;
    while (*p < end) {
        uint8_t c = *(*p)++;
        v |= (size_t)(c & 0x7f) << shift;
        shift += 7;
        if (!(c & 0x80))
            break;
    }
    return v;
}

static void apply_delta(const struct buf *base, const struct buf *delta, struct buf *out)
{
    const uint8_t *p = delta->p, *end = delta->p + delta->len;
    size_t bsz = delta_varint(&p, end), rsz = delta_varint(&p, end);
    if (bsz != base->len)
        die("delta base size mismatch");
    memset(out, 0, sizeof *out);
    bput(out, "", 0);
    while (p < end) {
        uint8_t op = *p++;
        if (op & 0x80) {
            size_t off = 0, sz = 0;
            for (int i = 0; i < 4; i++)
                if (op & (1 << i))
                    off |= (size_t)*p++ << (8 * i);
            for (int i = 0; i < 3; i++)
                if (op & (0x10 << i))
                    sz |= (size_t)*p++ << (8 * i);
            if (!sz)
                sz = 0x10000;
            if (off + sz > base->len)
                die("bad delta copy");
            bput(out, base->p + off, sz);
        } else if (op) {
            if (p + op > end)
                die("bad delta insert");
            bput(out, p, op);
            p += op;
        } else {
            die("bad delta opcode");
        }
    }
    if (out->len != rsz)
        die("delta result size mismatch");
}

static struct pobj *pobjs;
static size_t npobjs;

static struct pobj *pobj_at(size_t off)
{
    size_t lo = 0, hi = npobjs;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (pobjs[mid].off == off)
            return &pobjs[mid];
        if (pobjs[mid].off < off)
            lo = mid + 1;
        else
            hi = mid;
    }
    return NULL;
}

static bool resolve_pobj(struct pobj *o, int depth)
{
    if (o->done)
        return true;
    if (depth > 5000)
        die("delta chain too deep");
    struct buf base = { 0 };
    int btype = 0;
    if (o->type == 6) {
        struct pobj *b = pobj_at(o->base_off);
        if (!b || !resolve_pobj(b, depth + 1))
            return false;
        base = b->data;
        btype = b->type;
    } else {
        struct pobj *b = NULL;
        for (size_t i = 0; i < npobjs && !b; i++)
            if (pobjs[i].done && !memcmp(pobjs[i].id, o->base_id, 20))
                b = &pobjs[i];
        if (!b) {
            for (size_t i = 0; i < npobjs && !b; i++)
                if (!pobjs[i].done && pobjs[i].type < 6 && resolve_pobj(&pobjs[i], depth + 1) &&
                    !memcmp(pobjs[i].id, o->base_id, 20))
                    b = &pobjs[i];
        }
        if (!b)
            return false;
        base = b->data;
        btype = b->type;
    }
    struct buf res;
    apply_delta(&base, &o->data, &res);
    free(o->data.p);
    o->data = res;
    o->type = btype;
    hash_object(type_names[o->type], o->data.p, o->data.len, o->id);
    o->done = true;
    return true;
}

static void unpack(const uint8_t *pk, size_t len)
{
    if (len < 32 || memcmp(pk, "PACK", 4) || be32(pk + 4) != 2)
        die("not a version 2 pack");
    uint32_t n = be32(pk + 8);
    struct sha1 s;
    uint8_t d[20];
    sha1_init(&s);
    sha1_update(&s, pk, len - 20);
    sha1_final(&s, d);
    if (memcmp(d, pk + len - 20, 20))
        die("pack checksum mismatch");
    pobjs = xmalloc((size_t)n * sizeof *pobjs);
    npobjs = 0;
    size_t off = 12;
    for (uint32_t i = 0; i < n; i++) {
        struct pobj *o = &pobjs[npobjs++];
        memset(o, 0, sizeof *o);
        o->off = off;
        uint8_t c = pk[off++];
        o->type = (c >> 4) & 7;
        size_t size = c & 15;
        int shift = 4;
        while (c & 0x80) {
            c = pk[off++];
            size |= (size_t)(c & 0x7f) << shift;
            shift += 7;
        }
        if (o->type == 6) {
            c = pk[off++];
            size_t rel = c & 0x7f;
            while (c & 0x80) {
                c = pk[off++];
                rel = ((rel + 1) << 7) | (c & 0x7f);
            }
            o->base_off = o->off - rel;
        } else if (o->type == 7) {
            memcpy(o->base_id, pk + off, 20);
            off += 20;
        } else if (o->type < 1 || o->type > 4) {
            die("bad pack object type %d", o->type);
        }
        size_t used;
        if (!inflate_all(pk + off, len - 20 - off, &o->data, &used, size) || o->data.len != size)
            die("corrupt pack object at %zu", o->off);
        off += used;
        if (o->type <= 4) {
            hash_object(type_names[o->type], o->data.p, o->data.len, o->id);
            o->done = true;
        }
    }
    size_t written = 0;
    for (size_t i = 0; i < npobjs; i++) {
        if (!resolve_pobj(&pobjs[i], 0))
            die("cannot resolve delta object");
        uint8_t id[20];
        write_object(type_names[pobjs[i].type], pobjs[i].data.p, pobjs[i].data.len, id);
        written++;
    }
    for (size_t i = 0; i < npobjs; i++)
        free(pobjs[i].data.p);
    free(pobjs);
    printf("Received %u objects, wrote %zu loose objects\n", n, written);
}

static void checkout_head(void)
{
    struct flats h;
    head_flat(&h);
    struct index ix = { 0 };
    for (size_t i = 0; i < h.n; i++) {
        struct buf b;
        if (read_object(h.v[i].id, &b) != 3)
            die("bad blob for %s", h.v[i].path);
        char full[1100];
        wt_path(h.v[i].path, full, sizeof full);
        char dir[1100];
        snprintf(dir, sizeof dir, "%s", full);
        char *sl = strrchr(dir, '/');
        if (sl) {
            *sl = 0;
            mkdirs(dir);
        }
        if (h.v[i].mode == 0120000) {
            fprintf(stderr, "warning: %s: symbolic links are not supported, written as a file\n", h.v[i].path);
        }
        write_file(full, b.p, b.len, (h.v[i].mode & 0111) ? 0755 : 0644);
        free(b.p);
        struct stat st;
        stat(full, &st);
        if (ix.n == ix.cap) {
            ix.cap = ix.cap ? ix.cap * 2 : 128;
            ix.v = xrealloc(ix.v, ix.cap * sizeof *ix.v);
        }
        struct ientry *x = &ix.v[ix.n++];
        memset(x, 0, sizeof *x);
        stat_entry(x, &st);
        x->mode = h.v[i].mode == 0100755 ? 0100755 : 0100644;
        memcpy(x->id, h.v[i].id, 20);
        x->path = xstrdup(h.v[i].path);
    }
    write_index(&ix);
    printf("Checked out %zu files\n", ix.n);
}

static int cmd_clone(int argc, char **argv)
{
    if (argc < 2)
        die("usage: git clone http://HOST[:PORT]/PATH [DIR]");
    struct url u;
    parse_url(argv[1], &u);
    char dir[512];
    if (argc > 2) {
        snprintf(dir, sizeof dir, "%s", argv[2]);
    } else {
        const char *b = strrchr(u.path, '/');
        snprintf(dir, sizeof dir, "%s", b ? b + 1 : "repo");
        size_t dl = strlen(dir);
        if (dl > 4 && !strcmp(dir + dl - 4, ".git"))
            dir[dl - 4] = 0;
    }
    printf("Cloning into '%s'...\n", dir);
    char path[700];
    snprintf(path, sizeof path, "%s/info/refs?service=git-upload-pack", u.path);
    struct buf refs;
    http(&u, "GET", path, NULL, NULL, &refs);
    /* pkt-lines: "# service=...", flush, then "<id> <ref>[\0caps]" */
    char head_target[256] = "";
    uint8_t head_id[20];
    bool have_head = false;
    struct { char name[256]; uint8_t id[20]; } heads[256];
    int nheads = 0;
    for (size_t off = 0; off + 4 <= refs.len;) {
        char lh[5] = { 0 };
        memcpy(lh, refs.p + off, 4);
        size_t l = strtoul(lh, NULL, 16);
        if (l == 0) {
            off += 4;
            continue;
        }
        if (l < 4 || off + l > refs.len)
            die("bad pkt-line in ref advertisement");
        char line[2048];
        size_t ll = l - 4 < sizeof line - 1 ? l - 4 : sizeof line - 1;
        memcpy(line, refs.p + off + 4, ll);
        line[ll] = 0;
        off += l;
        if (line[0] == '#')
            continue;
        char *caps = memchr(line, 0, ll);
        if (caps && caps < line + ll) {
            caps++;
            char *sr = strstr(caps, "symref=HEAD:");
            if (sr) {
                sr += 12;
                size_t k = strcspn(sr, " \n");
                snprintf(head_target, sizeof head_target, "%.*s", (int)k, sr);
            }
        }
        size_t L = strlen(line);
        while (L && line[L - 1] == '\n')
            line[--L] = 0;
        if (L < 42 || line[40] != ' ')
            continue;
        uint8_t id[20];
        if (!unhex(line, id))
            continue;
        const char *name = line + 41;
        if (!strcmp(name, "HEAD")) {
            memcpy(head_id, id, 20);
            have_head = true;
        } else if (!strncmp(name, "refs/heads/", 11) && nheads < 256) {
            snprintf(heads[nheads].name, sizeof heads[nheads].name, "%s", name);
            memcpy(heads[nheads].id, id, 20);
            nheads++;
        }
    }
    free(refs.p);
    if (!have_head && nheads) {
        memcpy(head_id, heads[0].id, 20);
        snprintf(head_target, sizeof head_target, "%s", heads[0].name);
        have_head = true;
    }
    if (!have_head)
        die("remote repository is empty or not a git repository");
    if (!head_target[0])
        for (int i = 0; i < nheads; i++)
            if (!memcmp(heads[i].id, head_id, 20))
                snprintf(head_target, sizeof head_target, "%s", heads[i].name);
    if (!head_target[0])
        snprintf(head_target, sizeof head_target, "refs/heads/main");
    /* request: want every branch tip; the first line carries capabilities */
    struct buf req = { 0 };
    char h[41], line[256];
    hex(head_id, h);
    snprintf(line, sizeof line, "want %s side-band-64k ofs-delta no-progress agent=git/aurora-1.1\n", h);
    pkt(&req, line);
    for (int i = 0; i < nheads; i++) {
        hex(heads[i].id, h);
        snprintf(line, sizeof line, "want %s\n", h);
        pkt(&req, line);
    }
    bputs(&req, "0000");
    pkt(&req, "done\n");
    snprintf(path, sizeof path, "%s/git-upload-pack", u.path);
    struct buf resp;
    http(&u, "POST", path, "application/x-git-upload-pack-request", &req, &resp);
    free(req.p);
    struct buf pack = { 0 };
    bput(&pack, "", 0);
    for (size_t off = 0; off + 4 <= resp.len;) {
        char lh[5] = { 0 };
        memcpy(lh, resp.p + off, 4);
        size_t l = strtoul(lh, NULL, 16);
        if (l == 0) {
            off += 4;
            continue;
        }
        if (l < 4 || off + l > resp.len)
            die("bad pkt-line in pack response");
        const uint8_t *d = resp.p + off + 4;
        size_t dl = l - 4;
        off += l;
        if (dl >= 3 && !memcmp(d, "NAK", 3))
            continue;
        if (d[0] == 1)
            bput(&pack, d + 1, dl - 1);
        else if (d[0] == 3)
            die("remote error: %.*s", (int)dl - 1, d + 1);
    }
    free(resp.p);
    char *sub[] = { "init", dir };
    cmd_init(2, sub); /* chdir(dir) */
    snprintf(gitdir, sizeof gitdir, ".git");
    snprintf(worktree, sizeof worktree, ".");
    unpack(pack.p, pack.len);
    free(pack.p);
    for (int i = 0; i < nheads; i++)
        update_ref(heads[i].name, heads[i].id);
    if (!nheads)
        update_ref(head_target, head_id);
    char headref[300];
    int hl = snprintf(headref, sizeof headref, "ref: %s\n", head_target);
    write_file(".git/HEAD", headref, (size_t)hl, 0644);
    char cfg[1024];
    int cl = snprintf(cfg, sizeof cfg,
                      "[core]\n\trepositoryformatversion = 0\n\tfilemode = true\n\tbare = false\n"
                      "[remote \"origin\"]\n\turl = %s\n\tfetch = +refs/heads/*:refs/remotes/origin/*\n",
                      argv[1]);
    write_file(".git/config", cfg, (size_t)cl, 0644);
    checkout_head();
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: git <init|add|rm|commit|status|diff|log|ls-files|cat-file|rev-parse|clone> ...\n");
        return 1;
    }
    const char *c = argv[1];
    argv++;
    argc--;
    if (!strcmp(c, "init")) return cmd_init(argc, argv);
    if (!strcmp(c, "add")) return cmd_add(argc, argv);
    if (!strcmp(c, "rm")) return cmd_rm(argc, argv);
    if (!strcmp(c, "commit")) return cmd_commit(argc, argv);
    if (!strcmp(c, "status")) return cmd_status(argc, argv);
    if (!strcmp(c, "diff")) return cmd_diff(argc, argv);
    if (!strcmp(c, "log")) return cmd_log(argc, argv);
    if (!strcmp(c, "ls-files")) return cmd_ls_files(argc, argv);
    if (!strcmp(c, "cat-file")) return cmd_cat_file(argc, argv);
    if (!strcmp(c, "rev-parse")) return cmd_rev_parse(argc, argv);
    if (!strcmp(c, "clone")) return cmd_clone(argc, argv);
    if (!strcmp(c, "--version") || !strcmp(c, "version")) {
        printf("git version 2.0-aurora (Aurora 1.1 client)\n");
        return 0;
    }
    fprintf(stderr, "git: '%s' is not a git command\n", c);
    return 1;
}
