/* port - the ports tree's helper (1.2, docs/ports.md). Runs on Aurora
 * (/system/bin/port) and, compiled with the host C compiler, on the build
 * host (tools/ports.py); both build the ports with ports/ports.mk.
 *
 *   port verify FILE SHA256        exit 1 unless FILE's SHA-256 is SHA256
 *   port extract ARCHIVE DIR       unpack a .tar.gz (or .tgz / .tar) into DIR
 *   port patch DIR PATCH           apply a unified diff (-p1) to DIR; every
 *                                  hunk must match exactly (no fuzz)
 *   port mkdir DIR                 create DIR and its parents
 *   port stamp FILE                create or truncate FILE
 *   port copy FROM TO              copy a file (what configure would generate)
 *   port sha256 FILE...            print each file's SHA-256 ("<hex>  <file>")
 *
 * extract takes regular files and directories only (links and devices are
 * skipped with a message, as are names with a component longer than
 * Aurora's 63 bytes), and refuses absolute names and "..": a source
 * archive cannot write outside DIR. Original code; zlib for inflate. */
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "zlib.h"

#ifdef _WIN32
#include <direct.h>
#define mkdir_one(p) _mkdir(p)
#else
#define mkdir_one(p) mkdir(p, 0755)
#endif

static void die(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("port: error: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(1);
}

struct buf {
    uint8_t *p;
    size_t len, cap;
};

static void buf_add(struct buf *b, const void *d, size_t n)
{
    if (b->len + n + 1 > b->cap) {
        size_t c = b->cap ? b->cap : 4096;
        while (c < b->len + n + 1)
            c *= 2;
        b->p = realloc(b->p, c);
        if (!b->p)
            die("out of memory");
        b->cap = c;
    }
    memcpy(b->p + b->len, d, n);
    b->len += n;
    b->p[b->len] = 0;
}

static struct buf read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        die("cannot open %s: %s", path, strerror(errno));
    struct buf b = { 0 };
    static uint8_t chunk[1 << 16];
    size_t n;
    while ((n = fread(chunk, 1, sizeof chunk, f)) > 0)
        buf_add(&b, chunk, n);
    fclose(f);
    if (!b.p)
        buf_add(&b, "", 0);
    return b;
}

static void write_file(const char *path, const void *d, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f || (n && fwrite(d, 1, n, f) != n) || fclose(f))
        die("cannot write %s", path);
}

static void mkdirs(const char *path)
{
    char *p = strdup(path);
    for (char *s = p + 1; *s; s++) {
        if (*s == '/') {
            *s = 0;
            mkdir_one(p);
            *s = '/';
        }
    }
    mkdir_one(p);
    free(p);
}

/* ---- SHA-256 (FIPS 180-4; the same code as tools/native/abt.c) --------- */

struct sha256 {
    uint32_t h[8];
    uint64_t len;
    uint8_t blk[64];
    size_t n;
};

static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_block(struct sha256 *s, const uint8_t *p)
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = h + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
        uint32_t t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
    s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static void sha256_init(struct sha256 *s)
{
    static const uint32_t iv[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    memcpy(s->h, iv, sizeof iv);
    s->len = 0;
    s->n = 0;
}

static void sha256_update(struct sha256 *s, const uint8_t *p, size_t n)
{
    s->len += n;
    while (n) {
        size_t k = 64 - s->n < n ? 64 - s->n : n;
        memcpy(s->blk + s->n, p, k);
        s->n += k;
        p += k;
        n -= k;
        if (s->n == 64) {
            sha256_block(s, s->blk);
            s->n = 0;
        }
    }
}

static void sha256_final(struct sha256 *s, uint8_t out[32])
{
    uint64_t bits = s->len * 8;
    uint8_t pad = 0x80;
    sha256_update(s, &pad, 1);
    uint8_t z = 0;
    while (s->n != 56)
        sha256_update(s, &z, 1);
    uint8_t l[8];
    for (int i = 0; i < 8; i++)
        l[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha256_update(s, l, 8);
    for (int i = 0; i < 8; i++) {
        out[4 * i] = (uint8_t)(s->h[i] >> 24);
        out[4 * i + 1] = (uint8_t)(s->h[i] >> 16);
        out[4 * i + 2] = (uint8_t)(s->h[i] >> 8);
        out[4 * i + 3] = (uint8_t)s->h[i];
    }
}


static int cmd_verify(int argc, char **argv)
{
    if (argc != 4 || strlen(argv[3]) != 64)
        die("usage: port verify FILE SHA256");
    struct buf b = read_file(argv[2]);
    struct sha256 s;
    sha256_init(&s);
    sha256_update(&s, b.p, b.len);
    uint8_t d[32];
    sha256_final(&s, d);
    char hex[65];
    for (int i = 0; i < 32; i++)
        snprintf(hex + 2 * i, 3, "%02x", d[i]);
    if (strcmp(hex, argv[3])) {
        fprintf(stderr, "port: %s: SHA-256 MISMATCH\n  expected %s\n  got      %s\n", argv[2], argv[3], hex);
        return 1;
    }
    printf("port: %s: SHA-256 verified (%s)\n", argv[2], hex);
    return 0;
}

/* ---- extract ---------------------------------------------------------------- */

static struct buf gunzip(const struct buf *in)
{
    struct buf out = { 0 };
    z_stream z;
    memset(&z, 0, sizeof z);
    if (inflateInit2(&z, 16 + MAX_WBITS) != Z_OK)
        die("inflateInit failed");
    z.next_in = in->p;
    z.avail_in = (uInt)in->len;
    static uint8_t chunk[1 << 16];
    int r;
    do {
        z.next_out = chunk;
        z.avail_out = sizeof chunk;
        r = inflate(&z, Z_NO_FLUSH);
        if (r != Z_OK && r != Z_STREAM_END)
            die("gzip data is corrupt (%d)", r);
        buf_add(&out, chunk, sizeof chunk - z.avail_out);
    } while (r != Z_STREAM_END);
    inflateEnd(&z);
    return out;
}

static uint64_t octal(const uint8_t *p, size_t n)
{
    uint64_t v = 0;
    for (size_t i = 0; i < n && p[i]; i++)
        if (p[i] >= '0' && p[i] <= '7')
            v = v * 8 + (uint64_t)(p[i] - '0');
    return v;
}

static bool safe_name(const char *n)
{
    if (!*n || n[0] == '/' || n[0] == '\\' || strchr(n, ':'))
        return false;
    for (const char *s = n; *s;) {
        const char *e = s;
        while (*e && *e != '/')
            e++;
        if (e - s == 2 && s[0] == '.' && s[1] == '.')
            return false;
        s = *e ? e + 1 : e;
    }
    return true;
}

static bool long_component(const char *n)
{
    for (const char *s = n; *s;) {
        const char *e = strchr(s, '/');
        size_t len = e ? (size_t)(e - s) : strlen(s);
        if (len > 63)
            return true;
        s = e ? e + 1 : s + len;
    }
    return false;
}

static int cmd_extract(int argc, char **argv)
{
    if (argc != 4)
        die("usage: port extract ARCHIVE DIR");
    struct buf raw = read_file(argv[2]);
    struct buf t = raw.len > 2 && raw.p[0] == 0x1f && raw.p[1] == 0x8b ? gunzip(&raw) : raw;
    mkdirs(argv[3]);
    char longname[4096] = "";
    size_t files = 0, skipped = 0;
    for (size_t off = 0; off + 512 <= t.len;) {
        const uint8_t *h = t.p + off;
        if (!h[0])
            break; /* end-of-archive block */
        uint64_t size = octal(h + 124, 12);
        char type = (char)h[156];
        size_t data = off + 512;
        if (size > t.len - data)
            die("%s: truncated archive", argv[2]);
        off = data + (size_t)((size + 511) / 512 * 512);
        char name[4096];
        if (longname[0]) {
            snprintf(name, sizeof name, "%s", longname);
            longname[0] = 0;
        } else if (!memcmp(h + 257, "ustar", 5) && h[345]) {
            snprintf(name, sizeof name, "%.155s/%.100s", (const char *)h + 345, (const char *)h);
        } else {
            snprintf(name, sizeof name, "%.100s", (const char *)h);
        }
        if (type == 'L') { /* GNU long name: the next entry's name */
            snprintf(longname, sizeof longname, "%.*s", (int)(size < 4095 ? size : 4095), (const char *)t.p + data);
            continue;
        }
        if (type == 'x') { /* pax: take "path" */
            const char *p = (const char *)t.p + data, *end = p + size;
            while (p < end) {
                char *sp = memchr(p, ' ', (size_t)(end - p));
                long len = strtol(p, NULL, 10);
                if (!sp || len <= 0 || len > end - p)
                    break;
                if (!strncmp(sp + 1, "path=", 5))
                    snprintf(longname, sizeof longname, "%.*s", (int)(p + len - (sp + 6) - 1), sp + 6);
                p += len;
            }
            continue;
        }
        if (type == 'g')
            continue; /* pax global header (git archive's commit id) */
        size_t nl = strlen(name);
        while (nl && name[nl - 1] == '/')
            name[--nl] = 0;
        if (!nl)
            continue;
        if (!safe_name(name))
            die("%s: unsafe member name %s", argv[2], name);
        if (long_component(name)) { /* Aurora's limit; the same rule on every host */
            fprintf(stderr, "port: skipping %s (a name component is longer than 63 bytes)\n", name);
            skipped++;
            continue;
        }
        char path[8192];
        snprintf(path, sizeof path, "%s/%s", argv[3], name);
        if (type == '5') {
            mkdirs(path);
        } else if (type == '0' || type == 0 || type == '7') {
            char *slash = strrchr(path, '/');
            *slash = 0;
            mkdirs(path);
            *slash = '/';
            write_file(path, t.p + data, (size_t)size);
            files++;
        } else {
            fprintf(stderr, "port: skipping %s (type %c: links and devices are not extracted)\n", name, type);
            skipped++;
        }
    }
    printf("port: extracted %zu files from %s (%zu skipped)\n", files, argv[2], skipped);
    return 0;
}

/* ---- patch -------------------------------------------------------------------- */

struct lines {
    char **v;
    size_t n, cap;
};

static void lines_add(struct lines *l, char *s)
{
    if (l->n == l->cap) {
        l->cap = l->cap ? 2 * l->cap : 256;
        l->v = realloc(l->v, l->cap * sizeof *l->v);
        if (!l->v)
            die("out of memory");
    }
    l->v[l->n++] = s;
}

/* Splits into lines that keep their "\n" (the last may lack it). */
static struct lines split(char *s, size_t len)
{
    struct lines l = { 0 };
    for (size_t i = 0; i < len;) {
        size_t j = i;
        while (j < len && s[j] != '\n')
            j++;
        size_t n = j < len ? j - i + 1 : j - i;
        char *x = malloc(n + 1);
        memcpy(x, s + i, n);
        x[n] = 0;
        lines_add(&l, x);
        i += n;
    }
    return l;
}

static bool same_line(const char *a, const char *b)
{
    size_t na = strcspn(a, "\r\n"), nb = strcspn(b, "\r\n");
    return na == nb && !memcmp(a, b, na);
}

/* Applies the hunks for one file (patch lines [p, q)). */
static void patch_file(const char *dir, const char *rel, struct lines *pl, size_t p, size_t q)
{
    char path[8192];
    snprintf(path, sizeof path, "%s/%s", dir, rel);
    struct buf f = read_file(path);
    struct lines src = split((char *)f.p, f.len);
    struct lines out = { 0 };
    size_t at = 0; /* next unconsumed source line */
    int hunks = 0;
    while (p < q) {
        long os = 0, ol = 1, ns = 0, nl = 1;
        if (sscanf(pl->v[p], "@@ -%ld,%ld +%ld,%ld @@", &os, &ol, &ns, &nl) < 2 &&
            sscanf(pl->v[p], "@@ -%ld +%ld,%ld @@", &os, &ns, &nl) < 2)
            die("%s: bad hunk header: %s", rel, pl->v[p]);
        p++;
        size_t start = (size_t)(os > 0 ? os - 1 : 0);
        if (start < at || start > src.n)
            die("%s: hunk %d out of order or past the end", rel, hunks + 1);
        while (at < start)
            lines_add(&out, src.v[at++]);
        for (; p < q && pl->v[p][0] != '@'; p++) {
            char c = pl->v[p][0];
            const char *text = pl->v[p] + 1;
            if (c == '\\')
                continue; /* "\ No newline at end of file" */
            if (c == ' ' || c == '-') {
                if (at >= src.n || !same_line(src.v[at], text))
                    die("%s: hunk %d does not apply at line %zu", rel, hunks + 1, at + 1);
                if (c == ' ')
                    lines_add(&out, src.v[at]);
                at++;
            } else if (c == '+') {
                char *x = strdup(text);
                if (!strchr(x, '\n')) { /* keep the file's line endings */
                    x = realloc(x, strlen(x) + 2);
                    strcat(x, "\n");
                }
                lines_add(&out, x);
            } else if (c == '\n' || c == '\r') {
                lines_add(&out, src.v[at++]); /* an empty context line */
            } else {
                die("%s: bad patch line: %s", rel, pl->v[p]);
            }
        }
        hunks++;
    }
    while (at < src.n)
        lines_add(&out, src.v[at++]);
    struct buf o = { 0 };
    for (size_t i = 0; i < out.n; i++)
        buf_add(&o, out.v[i], strlen(out.v[i]));
    write_file(path, o.p ? o.p : (uint8_t *)"", o.len);
    printf("port: patched %s (%d hunks)\n", rel, hunks);
}

static int cmd_patch(int argc, char **argv)
{
    if (argc != 4)
        die("usage: port patch DIR PATCH");
    struct buf b = read_file(argv[3]);
    struct lines pl = split((char *)b.p, b.len);
    for (size_t i = 0; i < pl.n; i++) {
        if (strncmp(pl.v[i], "--- ", 4) || i + 1 >= pl.n || strncmp(pl.v[i + 1], "+++ ", 4))
            continue;
        char rel[4096];
        if (sscanf(pl.v[i + 1] + 4, "%4095s", rel) != 1)
            die("bad +++ line");
        const char *r = strchr(rel, '/'); /* -p1 */
        if (!r || !safe_name(r + 1))
            die("bad file name in patch: %s", rel);
        size_t j = i + 2;
        while (j < pl.n && strncmp(pl.v[j], "--- ", 4))
            j++;
        patch_file(argv[2], r + 1, &pl, i + 2, j);
        i = j - 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2)
        die("usage: port verify|extract|patch|mkdir|stamp|copy ...");
    if (!strcmp(argv[1], "verify"))
        return cmd_verify(argc, argv);
    if (!strcmp(argv[1], "extract"))
        return cmd_extract(argc, argv);
    if (!strcmp(argv[1], "patch"))
        return cmd_patch(argc, argv);
    if (!strcmp(argv[1], "mkdir") && argc == 3) {
        mkdirs(argv[2]);
        return 0;
    }
    if (!strcmp(argv[1], "sha256")) {
        for (int i = 2; i < argc; i++) {
            struct buf b = read_file(argv[i]);
            struct sha256 s;
            sha256_init(&s);
            sha256_update(&s, b.p, b.len);
            uint8_t d[32];
            sha256_final(&s, d);
            for (int k = 0; k < 32; k++)
                printf("%02x", d[k]);
            printf("  %s\n", argv[i]);
            free(b.p);
        }
        return 0;
    }
    if (!strcmp(argv[1], "copy") && argc == 4) {
        struct buf b = read_file(argv[2]);
        write_file(argv[3], b.p, b.len);
        return 0;
    }
    if (!strcmp(argv[1], "stamp") && argc == 3) {
        write_file(argv[2], "", 0);
        return 0;
    }
    die("unknown command %s", argv[1]);
}
