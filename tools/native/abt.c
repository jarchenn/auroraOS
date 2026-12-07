/* abt - the Aurora build tool (1.1 "self-hosting").
 *
 * One portable C program for every build step that is not a compiler,
 * linker or archiver invocation, so the system image can be built without
 * Python (on Aurora itself, D-1.1-1). It is compiled with the host C
 * compiler on a development machine and with Aurora's own clang on Aurora;
 * both copies produce the same bytes. tools/build.py runs it on the host
 * too, so the host image and the self-hosted image come from one
 * implementation of these steps.
 *
 *   abt assets FONT8x16.bdf FONT12x24.bdf OUT.c      generated font + sine tables
 *   abt wav OUT.wav                                  the 0.8h test sound
 *   abt initramfs OUT.img SRCDIR LIST                AURFS archive, AZIP compressed
 *   abt mkfat OUT.img LIST                           MBR + FAT16 boot image
 *   abt license-lua LUA_H OUT                        Lua's licence text
 *   abt license-stb STB_H OUT [NAME VERSION]         stb_truetype's (stb_image's) licence text
 *   abt license-dropbear DROPBEAR_DIR OUT            Dropbear's licence texts (1.5)
 *   abt unicode CLASS BRACKETS MIRRORING OUT.c       bidi tables (tools/gen_unicode.py, 1.6)
 *   abt ifndef-wrap IN OUT                           Dropbear's default_options_guard.h
 *   abt makeobjs MAKEFILE.IN                         a Makefile.in's OBJECTS list (Dropbear)
 *   abt echo OUT WORD...                             a one-line text file
 *   abt release-number VERSION                       build.py's RELEASE (2.3)
 *   abt strip IN OUT                                 llvm-strip --strip-all for user programs
 *   abt syms IN OUT                                  a program's code symbols (2.4 crash reporter)
 *   abt newlib-headers NEWLIB CFG LIBCINC ABI_H OUT  sysroot headers (+ Aurora patches)
 *   abt newlib-mk NEWLIB CFG OBJDIR OUT.mk           make rules for newlib's sources
 *   abt ls DIR SUFFIX [EXCLUDE-COMPONENT]            sorted recursive file list
 *   abt sha256 FILE...                               SHA-256 digests
 *   abt cmp A B                                      byte comparison (exit 1 if different)
 *
 * LIST files have one "archive/path=source/file" per line. Sorting is by
 * path components compared as bytes, on every host (D-1.1-4).
 *
 * The numeric steps (sine tables, the test tone) use abt's own sine so the
 * output does not depend on the C library's libm (det_sin below; the same
 * algorithm is in tools/sounds.py and tools/gen_assets.py).
 */
#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include "zlib.h"

#ifdef _WIN32
#include <direct.h>
#define mkdir_one(p) _mkdir(p)
#else
#define mkdir_one(p) mkdir(p, 0755)
#endif

/* ---- utilities ------------------------------------------------------------ */

static void die(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("abt: error: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(2);
}

static void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p)
        die("out of memory (%zu bytes)", n);
    return p;
}

static void *xrealloc(void *p, size_t n)
{
    p = realloc(p, n ? n : 1);
    if (!p)
        die("out of memory (%zu bytes)", n);
    return p;
}

static char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = xmalloc(n);
    memcpy(d, s, n);
    return d;
}

struct buf {
    uint8_t *p;
    size_t len, cap;
};

static void buf_reserve(struct buf *b, size_t extra)
{
    if (b->len + extra <= b->cap)
        return;
    size_t cap = b->cap ? b->cap : 4096;
    while (cap < b->len + extra)
        cap *= 2;
    b->p = xrealloc(b->p, cap);
    b->cap = cap;
}

static void buf_add(struct buf *b, const void *d, size_t n)
{
    buf_reserve(b, n);
    if (n)
        memcpy(b->p + b->len, d, n);
    b->len += n;
}

static void buf_zero(struct buf *b, size_t n)
{
    buf_reserve(b, n);
    memset(b->p + b->len, 0, n);
    b->len += n;
}

static void buf_str(struct buf *b, const char *s) { buf_add(b, s, strlen(s)); }

static void buf_printf(struct buf *b, const char *fmt, ...)
{
    char tmp[4096];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof tmp)
        die("buf_printf overflow");
    buf_add(b, tmp, (size_t)n);
}

static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void put64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i)); }

static struct buf read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        die("cannot open %s: %s", path, strerror(errno));
    struct buf b = { 0 };
    for (;;) {
        buf_reserve(&b, 65536);
        size_t n = fread(b.p + b.len, 1, b.cap - b.len, f);
        b.len += n;
        if (n == 0)
            break;
    }
    if (ferror(f))
        die("cannot read %s", path);
    fclose(f);
    return b;
}

static void write_file(const char *path, const void *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        die("cannot create %s: %s", path, strerror(errno));
    if (len && fwrite(data, 1, len, f) != len)
        die("cannot write %s", path);
    if (fclose(f))
        die("cannot write %s", path);
}

/* Writes only when the content differs (keeps make's timestamps quiet). */
static void update_file(const char *path, const void *data, size_t len)
{
    FILE *f = fopen(path, "rb");
    if (f) {
        struct buf old = read_file(path);
        fclose(f);
        bool same = old.len == len && (len == 0 || memcmp(old.p, data, len) == 0);
        free(old.p);
        if (same)
            return;
    }
    write_file(path, data, len);
}

static void mkdirs(const char *path)
{
    char *p = xstrdup(path);
    for (char *s = p + 1; *s; s++) {
        if (*s == '/' || *s == '\\') {
            char c = *s;
            *s = 0;
            mkdir_one(p);
            *s = c;
        }
    }
    mkdir_one(p);
    free(p);
}

static bool is_dir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* Component-wise byte comparison of '/'-separated paths: "a/b" < "a-x"
 * because "a" < "a-x". This is the order of Python's sorted() on
 * PurePosixPath objects, used by tools/build.py (D-1.1-4). */
static int path_cmp(const char *a, const char *b)
{
    for (;;) {
        const char *ea = strchr(a, '/'), *eb = strchr(b, '/');
        size_t la = ea ? (size_t)(ea - a) : strlen(a), lb = eb ? (size_t)(eb - b) : strlen(b);
        size_t m = la < lb ? la : lb;
        int c = memcmp(a, b, m);
        if (c)
            return c;
        if (la != lb)
            return la < lb ? -1 : 1;
        if (!ea || !eb)
            return (ea != NULL) - (eb != NULL);
        a = ea + 1;
        b = eb + 1;
    }
}

static int path_cmp_q(const void *x, const void *y) { return path_cmp(*(char *const *)x, *(char *const *)y); }
static int str_cmp_q(const void *x, const void *y) { return strcmp(*(char *const *)x, *(char *const *)y); }

struct strlist {
    char **v;
    size_t n, cap;
};

static void sl_add(struct strlist *l, char *s)
{
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 64;
        l->v = xrealloc(l->v, l->cap * sizeof *l->v);
    }
    l->v[l->n++] = s;
}

/* Recursive walk; `rel` is relative to the walk root, '/' separated.
 * Collects files (and directories when `dirs`). */
static void walk(const char *root, const char *rel, struct strlist *out, bool dirs)
{
    char path[4096];
    snprintf(path, sizeof path, "%s%s%s", root, rel[0] ? "/" : "", rel);
    DIR *d = opendir(path);
    if (!d)
        die("cannot list %s", path);
    struct dirent *e;
    struct strlist names = { 0 };
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        sl_add(&names, xstrdup(e->d_name));
    }
    closedir(d);
    qsort(names.v, names.n, sizeof *names.v, str_cmp_q);
    for (size_t i = 0; i < names.n; i++) {
        char r[4096], full[4096];
        snprintf(r, sizeof r, "%s%s%s", rel, rel[0] ? "/" : "", names.v[i]);
        snprintf(full, sizeof full, "%s/%s", root, r);
        if (is_dir(full)) {
            if (dirs)
                sl_add(out, xstrdup(r));
            walk(root, r, out, dirs);
        } else {
            sl_add(out, xstrdup(r));
        }
        free(names.v[i]);
    }
    free(names.v);
}

/* ---- deterministic sine ------------------------------------------------------ */

/* sin(x) from IEEE-754 double operations only (no libm): Cody-Waite
 * reduction to [-pi, pi], a fold to [-pi/2, pi/2], and the Taylor series
 * to x^23 in Horner form. Not correctly rounded, but every host computes
 * exactly the same bits. tools/sounds.py has the same function. */
static double det_sin(double x)
{
    const double two_pi_hi = 6.28318530717958623200e+00; /* 2*pi rounded to double */
    const double two_pi_lo = 2.44929359829470635445e-16; /* 2*pi - two_pi_hi */
    const double pi = 3.14159265358979311600e+00;
    const double half_pi = 1.57079632679489655800e+00;
    double k = floor(x / two_pi_hi + 0.5);
    double r = (x - k * two_pi_hi) - k * two_pi_lo;
    if (r > half_pi)
        r = pi - r;
    else if (r < -half_pi)
        r = -pi - r;
    double r2 = r * r;
    /* coefficients (-1)^n / (2n+1)!, n = 1..11, built by repeated division */
    double c[12];
    c[0] = 1.0;
    for (int n = 1; n < 12; n++)
        c[n] = -c[n - 1] / (double)((2 * n) * (2 * n + 1));
    double s = c[11];
    for (int n = 10; n >= 0; n--)
        s = s * r2 + c[n];
    return r * s;
}

/* Python's round(): half to even. */
static long round_half_even(double v)
{
    double f = floor(v);
    double d = v - f;
    long r = (long)f;
    if (d > 0.5 || (d == 0.5 && (r & 1)))
        r++;
    return r;
}

/* ---- abt assets ----------------------------------------------------------------- */

struct bdf {
    int w, h;
    unsigned rows[128][32];
    bool have[128];
};

static void parse_bdf(const char *path, struct bdf *f)
{
    struct buf b = read_file(path);
    buf_add(&b, "", 1);
    memset(f, 0, sizeof *f);
    /* split lines (Python's splitlines on ASCII text: \n, \r\n, \r) */
    struct strlist lines = { 0 };
    char *s = (char *)b.p;
    while (*s) {
        char *e = s;
        while (*e && *e != '\n' && *e != '\r')
            e++;
        char c = *e;
        *e = 0;
        sl_add(&lines, s);
        if (c == '\r' && e[1] == '\n')
            e++;
        if (!c)
            break;
        s = e + 1;
    }
    for (size_t i = 0; i < lines.n; i++) {
        const char *ln = lines.v[i];
        if (!strncmp(ln, "FONTBOUNDINGBOX", 15)) {
            if (sscanf(ln + 15, "%d %d", &f->w, &f->h) != 2)
                die("%s: bad FONTBOUNDINGBOX", path);
            if (f->h > 32 || f->w > 16)
                die("%s: font too large", path);
        }
        if (!strncmp(ln, "ENCODING", 8)) {
            int code = atoi(ln + 8);
            size_t j = i;
            while (j < lines.n && strncmp(lines.v[j], "BITMAP", 6))
                j++;
            if (j + (size_t)f->h >= lines.n)
                die("%s: truncated glyph", path);
            if (code >= 0 && code < 128) {
                for (int k = 0; k < f->h; k++)
                    f->rows[code][k] = (unsigned)strtoul(lines.v[j + 1 + (size_t)k], NULL, 16);
                f->have[code] = true;
            }
            i = j + (size_t)f->h;
        }
    }
    free(lines.v);
    free(b.p);
}

static void emit_font(struct buf *o, const char *name, const char *path)
{
    struct bdf *f = xmalloc(sizeof *f);
    parse_bdf(path, f);
    int nbytes = (f->w + 7) / 8;
    buf_printf(o, "const struct font_data %s = { %d, %d, {\n", name, f->w, f->h);
    for (int code = 32; code < 127; code++) {
        buf_str(o, "  { ");
        for (int k = 0; k < f->h; k++) {
            unsigned v = f->have[code] ? f->rows[code][k] << (16 - nbytes * 8) : 0;
            buf_printf(o, "%s0x%04x", k ? ", " : "", v);
        }
        /* Python: repr(chr(code)), with the comment terminator broken up */
        char rep[8];
        if (code == '\'')
            snprintf(rep, sizeof rep, "\"'\"");
        else if (code == '\\')
            snprintf(rep, sizeof rep, "'\\\\'");
        else
            snprintf(rep, sizeof rep, "'%c'", code);
        buf_printf(o, " }, /* %s */\n", rep);
    }
    buf_str(o, "} };");
    free(f);
}

static int cmd_assets(int argc, char **argv)
{
    if (argc != 5)
        die("usage: abt assets FONT8x16.bdf FONT12x24.bdf OUT.c");
    struct buf o = { 0 };
    buf_str(&o, "/* Generated by tools/gen_assets.py. Do not edit. */\n");
    buf_str(&o, "/* Glyphs: Spleen 2.2.0, Copyright (c) 2018-2026 Frederic Cambus, BSD-2-Clause. */\n");
    buf_str(&o, "#include \"graphics/font.h\"\n");
    buf_str(&o, "#include <stdint.h>\n");
    emit_font(&o, "font_spleen_8x16", argv[2]);
    buf_str(&o, "\n");
    emit_font(&o, "font_spleen_12x24", argv[3]);
    buf_str(&o, "\n");
    buf_str(&o, "const int16_t sine_table_q12[256] = {\n");
    for (int i = 0; i < 256; i += 16) {
        buf_str(&o, "  ");
        for (int k = 0; k < 16; k++) {
            const double pi = 3.141592653589793;
            long v = round_half_even(det_sin(2 * pi * (double)(i + k) / 256) * 4096);
            buf_printf(&o, "%s%ld", k ? ", " : "", v);
        }
        buf_str(&o, i + 16 < 256 ? ",\n" : ",");
    }
    buf_str(&o, "\n};\n");
    update_file(argv[4], o.p, o.len);
    return 0;
}

/* ---- abt wav ------------------------------------------------------------------- */

static int cmd_wav(int argc, char **argv)
{
    if (argc != 3)
        die("usage: abt wav OUT.wav");
    const int rate = 48000;
    const int n = rate; /* one second */
    const double pi = 3.141592653589793;
    struct buf d = { 0 };
    double phase = 0.0;
    for (int i = 0; i < n; i++) {
        double ramp = 1.0;
        double a = (double)i / 2400, b = (double)(n - 1 - i) / 2400;
        if (a < ramp)
            ramp = a;
        if (b < ramp)
            ramp = b;
        double f = 200 + (double)(1800 * i) / n;
        phase += 2 * pi * f / rate;
        long l = (long)(12000 * ramp * det_sin(phase));
        long r = (long)(9000 * ramp * det_sin(2 * pi * 523 * (double)i / rate + 1.0));
        uint32_t h = (uint32_t)((uint64_t)(uint32_t)i * 2654435761u);
        l = (l & ~7L) | ((h >> 13) & 7);
        r = (r & ~7L) | ((h >> 21) & 7);
        uint8_t fr[4];
        put16(fr, (unsigned)(l & 0xffff));
        put16(fr + 2, (unsigned)(r & 0xffff));
        buf_add(&d, fr, 4);
    }
    uint8_t hdr[44];
    memcpy(hdr, "RIFF", 4);
    put32(hdr + 4, (uint32_t)(4 + 8 + 16 + 8 + d.len));
    memcpy(hdr + 8, "WAVEfmt ", 8);
    put32(hdr + 16, 16);
    put16(hdr + 20, 1);
    put16(hdr + 22, 2);
    put32(hdr + 24, (uint32_t)rate);
    put32(hdr + 28, (uint32_t)rate * 4);
    put16(hdr + 32, 4);
    put16(hdr + 34, 16);
    memcpy(hdr + 36, "data", 4);
    put32(hdr + 40, (uint32_t)d.len);
    struct buf o = { 0 };
    buf_add(&o, hdr, sizeof hdr);
    buf_add(&o, d.p, d.len);
    update_file(argv[2], o.p, o.len);
    return 0;
}

/* ---- list files ----------------------------------------------------------------- */

struct entry {
    char *dest; /* archive path */
    char *src;  /* source file, or NULL for a directory */
};

struct entries {
    struct entry *v;
    size_t n, cap;
};

static void ent_add(struct entries *e, char *dest, char *src)
{
    if (e->n == e->cap) {
        e->cap = e->cap ? e->cap * 2 : 128;
        e->v = xrealloc(e->v, e->cap * sizeof *e->v);
    }
    e->v[e->n].dest = dest;
    e->v[e->n].src = src;
    e->n++;
}

static void read_list(const char *path, struct entries *out)
{
    struct buf b = read_file(path);
    buf_add(&b, "", 1);
    char *s = (char *)b.p;
    while (*s) {
        char *e = strchr(s, '\n');
        if (e)
            *e = 0;
        size_t n = strlen(s);
        if (n && s[n - 1] == '\r')
            s[--n] = 0;
        if (n && s[0] != '#') {
            char *eq = strchr(s, '=');
            if (!eq)
                die("%s: line without '=': %s", path, s);
            *eq = 0;
            ent_add(out, xstrdup(s), xstrdup(eq + 1));
        }
        if (!e)
            break;
        s = e + 1;
    }
    /* keep the buffer: nothing points into it */
    free(b.p);
}

/* ---- abt initramfs ---------------------------------------------------------------- */

static bool component_ok(const char *c, size_t n)
{
    if (n == 0 || n > 63 || (n == 1 && c[0] == '.') || (n == 2 && c[0] == '.' && c[1] == '.'))
        return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)c[i];
        if (!(isalnum(ch) || ch == '.' || ch == '_' || ch == '-'))
            return false;
    }
    return true;
}

struct node {
    char *path;
    int type; /* 1 dir, 2 file */
    struct buf data;
};

static int node_cmp(const void *a, const void *b)
{
    return strcmp(((const struct node *)a)->path, ((const struct node *)b)->path);
}

struct nodes {
    struct node *v;
    size_t n, cap;
};

static struct node *nodes_find(struct nodes *ns, const char *path)
{
    for (size_t i = 0; i < ns->n; i++)
        if (!strcmp(ns->v[i].path, path))
            return &ns->v[i];
    return NULL;
}

static struct node *nodes_put(struct nodes *ns, const char *path, int type)
{
    struct node *x = nodes_find(ns, path);
    if (x)
        return x;
    if (ns->n == ns->cap) {
        ns->cap = ns->cap ? ns->cap * 2 : 256;
        ns->v = xrealloc(ns->v, ns->cap * sizeof *ns->v);
    }
    x = &ns->v[ns->n++];
    memset(x, 0, sizeof *x);
    x->path = xstrdup(path);
    x->type = type;
    return x;
}

static void pad8(struct buf *b)
{
    while (b->len % 8)
        buf_zero(b, 1);
}

static int cmd_initramfs(int argc, char **argv)
{
    if (argc != 5)
        die("usage: abt initramfs OUT.img SRCDIR LIST");
    struct nodes ns = { 0 };
    /* the source tree: CRLF is normalised to LF, .keep files skipped */
    struct strlist tree = { 0 };
    walk(argv[3], "", &tree, true);
    for (size_t i = 0; i < tree.n; i++) {
        const char *rel = tree.v[i];
        const char *base = strrchr(rel, '/');
        base = base ? base + 1 : rel;
        if (!strcmp(base, ".keep"))
            continue;
        char full[4096];
        snprintf(full, sizeof full, "%s/%s", argv[3], rel);
        if (is_dir(full)) {
            nodes_put(&ns, rel, 1);
        } else {
            struct node *x = nodes_put(&ns, rel, 2);
            struct buf raw = read_file(full);
            for (size_t k = 0; k < raw.len; k++) {
                if (raw.p[k] == '\r' && k + 1 < raw.len && raw.p[k + 1] == '\n')
                    continue;
                buf_add(&x->data, &raw.p[k], 1);
            }
            free(raw.p);
        }
    }
    struct entries extra = { 0 };
    read_list(argv[4], &extra);
    for (size_t i = 0; i < extra.n; i++) {
        char *p = xstrdup(extra.v[i].dest);
        for (char *s = p; *s; s++) {
            if (*s == '/') {
                *s = 0;
                if (!nodes_find(&ns, p))
                    nodes_put(&ns, p, 1);
                *s = '/';
            }
        }
        free(p);
        struct node *x = nodes_put(&ns, extra.v[i].dest, 2);
        free(x->data.p);
        x->type = 2;
        x->data = read_file(extra.v[i].src);
    }
    qsort(ns.v, ns.n, sizeof *ns.v, node_cmp);
    struct buf body = { 0 };
    for (size_t i = 0; i < ns.n; i++) {
        struct node *x = &ns.v[i];
        const char *c = x->path;
        while (*c) {
            const char *e = strchr(c, '/');
            size_t n = e ? (size_t)(e - c) : strlen(c);
            if (!component_ok(c, n))
                die("invalid initramfs path component in %s", x->path);
            c += n + (e ? 1 : 0);
            if (!e)
                break;
        }
        size_t pl = strlen(x->path);
        if (pl < 1 || pl > 255)
            die("path too long: %s", x->path);
        uint8_t h[16];
        put32(h, (uint32_t)x->type);
        put32(h + 4, (uint32_t)pl);
        put64(h + 8, x->type == 2 ? x->data.len : 0);
        buf_add(&body, h, 16);
        buf_add(&body, x->path, pl);
        pad8(&body);
        if (x->type == 2) {
            buf_add(&body, x->data.p, x->data.len);
            pad8(&body);
        }
    }
    uint8_t hdr[32];
    memcpy(hdr, "AURFS01", 8);
    put32(hdr + 8, 1);
    put32(hdr + 12, (uint32_t)ns.n);
    put64(hdr + 16, 32 + body.len);
    put32(hdr + 24, (uint32_t)crc32(0, body.p, (uInt)body.len));
    put32(hdr + 28, 0);
    struct buf raw = { 0 };
    buf_add(&raw, hdr, 32);
    buf_add(&raw, body.p, body.len);
    /* 0.7 "AZIP": magic, 64-bit raw size, zlib stream (level 9), exactly
     * what Python's zlib.compress(raw, 9) produces with zlib 1.3.1. */
    uLongf clen = compressBound((uLong)raw.len);
    uint8_t *z = xmalloc(clen + 12);
    memcpy(z, "AZIP", 4);
    put64(z + 4, raw.len);
    if (compress2(z + 12, &clen, raw.p, (uLong)raw.len, 9) != Z_OK)
        die("zlib compression failed");
    update_file(argv[2], z, clen + 12);
    return 0;
}

/* ---- abt mkfat ------------------------------------------------------------------- */

#define SECTOR 512
#define PART_START 2048

struct fdir;
struct fnode {
    char *name;
    struct fdir *dir;   /* directory, or NULL for a file */
    struct buf data;
    uint32_t cluster;
};
struct fdir {
    struct fnode *v;
    size_t n, cap;
    uint32_t cluster;
};

static struct fnode *fdir_child(struct fdir *d, const char *name, bool make_dir)
{
    for (size_t i = 0; i < d->n; i++)
        if (!strcmp(d->v[i].name, name))
            return &d->v[i];
    if (d->n == d->cap) {
        d->cap = d->cap ? d->cap * 2 : 16;
        d->v = xrealloc(d->v, d->cap * sizeof *d->v);
    }
    struct fnode *c = &d->v[d->n++];
    memset(c, 0, sizeof *c);
    c->name = xstrdup(name);
    if (make_dir) {
        c->dir = xmalloc(sizeof *c->dir);
        memset(c->dir, 0, sizeof *c->dir);
    }
    return c;
}

static int fnode_cmp(const void *a, const void *b)
{
    return strcmp(((const struct fnode *)a)->name, ((const struct fnode *)b)->name);
}

static void fdir_sort(struct fdir *d)
{
    qsort(d->v, d->n, sizeof *d->v, fnode_cmp);
    for (size_t i = 0; i < d->n; i++)
        if (d->v[i].dir)
            fdir_sort(d->v[i].dir);
}

static bool short_name_ok(const char *name)
{
    bool has_lower = false, has_upper = false;
    for (const char *s = name; *s; s++) {
        if (islower((unsigned char)*s))
            has_lower = true;
        if (isupper((unsigned char)*s))
            has_upper = true;
    }
    if (has_lower) /* Python: name.upper() != name -> not ok (requires upper case) */
        return false;
    (void)has_upper;
    const char *dot = strchr(name, '.');
    size_t bl = dot ? (size_t)(dot - name) : strlen(name);
    const char *ext = dot ? dot + 1 : "";
    if (bl == 0 || bl > 8 || strlen(ext) > 3 || strchr(ext, '.'))
        return false;
    for (const char *s = name; *s; s++) {
        if (*s == '.')
            continue;
        unsigned char c = (unsigned char)*s;
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return false;
    }
    return true;
}

struct shortset {
    char (*v)[11];
    size_t n, cap;
};

static bool ss_has(struct shortset *s, const char *x)
{
    for (size_t i = 0; i < s->n; i++)
        if (!memcmp(s->v[i], x, 11))
            return true;
    return false;
}

static void ss_add(struct shortset *s, const char *x)
{
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 16;
        s->v = xrealloc(s->v, s->cap * 11);
    }
    memcpy(s->v[s->n++], x, 11);
}

static void short_entry(char out[11], const char *base, size_t bl, const char *ext, size_t el)
{
    memset(out, ' ', 11);
    memcpy(out, base, bl < 8 ? bl : 8);
    memcpy(out + 8, ext, el < 3 ? el : 3);
}

static void make_short(const char *name, struct shortset *used, char out[11])
{
    if (short_name_ok(name)) {
        const char *dot = strchr(name, '.');
        size_t bl = dot ? (size_t)(dot - name) : strlen(name);
        short_entry(out, name, bl, dot ? dot + 1 : "", dot ? strlen(dot + 1) : 0);
        if (ss_has(used, out))
            die("duplicate short name for %s", name);
        ss_add(used, out);
        return;
    }
    /* rpartition on the last dot */
    const char *dot = strrchr(name, '.');
    char base[256] = "", ext[256] = "";
    size_t bn = 0, en = 0;
    const char *bend = dot ? dot : name + strlen(name);
    for (const char *s = name; s < bend && bn < 255; s++) {
        unsigned char c = (unsigned char)toupper((unsigned char)*s);
        if (isalnum(c) || c == '_' || c == '-')
            base[bn++] = (char)c;
    }
    if (dot)
        for (const char *s = dot + 1; *s && en < 255; s++) {
            unsigned char c = (unsigned char)toupper((unsigned char)*s);
            if (isalnum(c) || c == '_' || c == '-')
                ext[en++] = (char)c;
        }
    if (bn == 0) {
        strcpy(base, "FILE");
        bn = 4;
    }
    if (en > 3)
        en = 3;
    for (int n = 1; n < 100; n++) {
        char tail[8];
        snprintf(tail, sizeof tail, "~%d", n);
        size_t tl = strlen(tail);
        char b2[16];
        size_t keep = bn < 8 - tl ? bn : 8 - tl;
        memcpy(b2, base, keep);
        memcpy(b2 + keep, tail, tl);
        short_entry(out, b2, keep + tl, ext, en);
        if (!ss_has(used, out)) {
            ss_add(used, out);
            return;
        }
    }
    die("cannot create short name for %s", name);
}

static uint8_t lfn_checksum(const char s[11])
{
    unsigned c = 0;
    for (int i = 0; i < 11; i++)
        c = ((((c & 1) << 7) | (c >> 1)) + (uint8_t)s[i]) & 0xff;
    return (uint8_t)c;
}

static unsigned fat_date, fat_time;

static void fat_timestamp(void)
{
    const char *v = getenv("SOURCE_DATE_EPOCH");
    bool digits = v && *v;
    for (const char *s = v; digits && *s; s++)
        if (!isdigit((unsigned char)*s))
            digits = false;
    /* (Python: .strip().isdigit(); surrounding blanks are tolerated) */
    if (v && !digits) {
        const char *s = v;
        while (*s == ' ' || *s == '\t' || *s == '\n')
            s++;
        const char *e = s + strlen(s);
        while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\n'))
            e--;
        digits = e > s;
        for (const char *q = s; q < e; q++)
            if (!isdigit((unsigned char)*q))
                digits = false;
        if (digits)
            v = s;
    }
    if (!digits) {
        fat_date = ((2026 - 1980) << 9) | (1 << 5) | 1;
        fat_time = 0;
        return;
    }
    long long t = strtoll(v, NULL, 10);
    if (t < 315532800)
        t = 315532800;
    if (t > 4354819199LL)
        t = 4354819199LL;
    /* civil-from-days (UTC), no libc time functions */
    long long days = t / 86400, secs = t % 86400;
    long long z = days + 719468, era = z / 146097;
    long long doe = z - era * 146097;
    long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long y = yoe + era * 400, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    long long mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1;
    long long m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
    fat_date = (unsigned)(((y - 1980) << 9) | (m << 5) | d);
    fat_time = (unsigned)(((secs / 3600) << 11) | (((secs / 60) % 60) << 5) | ((secs % 60) / 2));
}

static void dirent32(struct buf *o, const char name[11], uint8_t attr, unsigned tm, unsigned date, uint32_t cluster,
                     uint32_t size)
{
    uint8_t e[32];
    memset(e, 0, sizeof e);
    memcpy(e, name, 11);
    e[11] = attr;
    put16(e + 14, tm);
    put16(e + 16, date);
    put16(e + 18, date);
    put16(e + 20, 0);
    put16(e + 22, tm);
    put16(e + 24, date);
    put16(e + 26, cluster & 0xffff);
    put32(e + 28, size);
    buf_add(o, e, 32);
}

static size_t entry_count(struct fdir *d, bool is_root)
{
    size_t n = is_root ? 0 : 2;
    for (size_t i = 0; i < d->n; i++) {
        n++;
        if (!short_name_ok(d->v[i].name))
            n += (strlen(d->v[i].name) + 1 + 12) / 13;
    }
    return n;
}

struct fat {
    uint16_t *fat;
    uint32_t clusters, next;
    uint32_t cluster_bytes;
    struct { uint32_t cluster; struct buf *data; } *blobs;
    size_t nblobs, capblobs;
};

static uint32_t fat_alloc(struct fat *f, size_t nbytes)
{
    size_t n = (nbytes + f->cluster_bytes - 1) / f->cluster_bytes;
    if (n == 0)
        n = 1;
    uint32_t first = f->next;
    if (first + n > f->clusters + 2)
        die("image full");
    for (size_t i = 0; i < n; i++) {
        uint32_t c = first + (uint32_t)i;
        f->fat[c] = (uint16_t)(i + 1 < n ? c + 1 : 0xFFFF);
    }
    f->next += (uint32_t)n;
    return first;
}

static void fat_blob(struct fat *f, uint32_t cluster, struct buf *data)
{
    if (f->nblobs == f->capblobs) {
        f->capblobs = f->capblobs ? f->capblobs * 2 : 64;
        f->blobs = xrealloc(f->blobs, f->capblobs * sizeof *f->blobs);
    }
    f->blobs[f->nblobs].cluster = cluster;
    f->blobs[f->nblobs].data = data;
    f->nblobs++;
}

static void fat_assign(struct fat *f, struct fdir *d, bool is_root)
{
    if (!is_root)
        d->cluster = fat_alloc(f, entry_count(d, false) * 32);
    for (size_t i = 0; i < d->n; i++) {
        struct fnode *c = &d->v[i];
        if (c->dir) {
            fat_assign(f, c->dir, false);
        } else if (c->data.len) {
            c->cluster = fat_alloc(f, c->data.len);
            fat_blob(f, c->cluster, &c->data);
        }
    }
}

static struct buf *dir_entries(struct fdir *d, uint32_t parent, bool is_root)
{
    struct buf *o = xmalloc(sizeof *o);
    memset(o, 0, sizeof *o);
    if (!is_root) {
        dirent32(o, ".          ", 0x10, 0, 0, d->cluster, 0);
        dirent32(o, "..         ", 0x10, 0, 0, parent, 0);
    }
    struct shortset used = { 0 };
    for (size_t i = 0; i < d->n; i++) {
        struct fnode *c = &d->v[i];
        char sh[11];
        make_short(c->name, &used, sh);
        if (!short_name_ok(c->name)) {
            uint8_t csum = lfn_checksum(sh);
            size_t nl = strlen(c->name);
            size_t units_n = nl + 1;
            while (units_n % 13)
                units_n++;
            uint16_t *u = xmalloc(units_n * 2);
            for (size_t k = 0; k < units_n; k++)
                u[k] = k < nl ? (uint16_t)(unsigned char)c->name[k] : k == nl ? 0 : 0xFFFF;
            size_t chunks = units_n / 13;
            for (size_t idx = chunks; idx >= 1; idx--) {
                const uint16_t *ch = u + (idx - 1) * 13;
                uint8_t e[32];
                memset(e, 0, sizeof e);
                e[0] = (uint8_t)(idx | (idx == chunks ? 0x40 : 0));
                for (int k = 0; k < 5; k++)
                    put16(e + 1 + 2 * k, ch[k]);
                e[11] = 0x0F;
                e[13] = csum;
                for (int k = 0; k < 6; k++)
                    put16(e + 14 + 2 * k, ch[5 + k]);
                for (int k = 0; k < 2; k++)
                    put16(e + 28 + 2 * k, ch[11 + k]);
                buf_add(o, e, 32);
            }
            free(u);
        }
        if (c->dir)
            dirent32(o, sh, 0x10, fat_time, fat_date, c->dir->cluster, 0);
        else
            dirent32(o, sh, 0x20, fat_time, fat_date, c->data.len ? c->cluster : 0, (uint32_t)c->data.len);
    }
    free(used.v);
    return o;
}

static void fat_emit_dirs(struct fat *f, struct fdir *d, uint32_t parent, bool is_root, struct buf **root_blob)
{
    struct buf *blob = dir_entries(d, parent, is_root);
    if (is_root)
        *root_blob = blob;
    else
        fat_blob(f, d->cluster, blob);
    for (size_t i = 0; i < d->n; i++)
        if (d->v[i].dir)
            fat_emit_dirs(f, d->v[i].dir, is_root ? 0 : d->cluster, false, root_blob);
}

static int cmd_mkfat(int argc, char **argv)
{
    if (argc != 4)
        die("usage: abt mkfat OUT.img LIST");
    fat_timestamp();
    struct entries list = { 0 };
    read_list(argv[3], &list);
    struct fdir root = { 0 };
    for (size_t i = 0; i < list.n; i++) {
        char *p = xstrdup(list.v[i].dest);
        struct fdir *d = &root;
        char *s = p;
        for (;;) {
            while (*s == '/')
                s++;
            char *e = strchr(s, '/');
            if (!e)
                break;
            *e = 0;
            struct fnode *c = fdir_child(d, s, true);
            if (!c->dir)
                die("%s: parent is a file", list.v[i].dest);
            d = c->dir;
            s = e + 1;
        }
        struct fnode *c = fdir_child(d, s, false);
        if (c->dir)
            die("%s: is a directory", list.v[i].dest);
        free(c->data.p);
        c->data = read_file(list.v[i].src);
        free(p);
    }
    fdir_sort(&root);

    const uint32_t part_mib = 64;
    uint32_t total = part_mib * 1024 * 1024 / SECTOR;
    const uint32_t spc = 4, reserved = 4, nfats = 2, root_entries = 512;
    uint32_t root_secs = root_entries * 32 / SECTOR;
    uint32_t fatsz = 1, clusters = 0;
    for (;;) {
        uint32_t data_secs = total - reserved - nfats * fatsz - root_secs;
        clusters = data_secs / spc;
        uint32_t need = (clusters + 2) * 2;
        uint32_t nf = (need + SECTOR - 1) / SECTOR;
        if (nf == fatsz)
            break;
        fatsz = nf;
    }
    if (!(clusters >= 4085 && clusters < 65525))
        die("partition size not valid for FAT16");
    struct fat f = { 0 };
    f.clusters = clusters;
    f.next = 2;
    f.cluster_bytes = spc * SECTOR;
    f.fat = xmalloc((clusters + 2) * sizeof(uint16_t));
    memset(f.fat, 0, (clusters + 2) * sizeof(uint16_t));
    f.fat[0] = 0xFFF8;
    f.fat[1] = 0xFFFF;
    fat_assign(&f, &root, true);
    if (entry_count(&root, true) > root_entries)
        die("too many root entries");
    struct buf *root_blob = NULL;
    fat_emit_dirs(&f, &root, 0, true, &root_blob);

    size_t part_bytes = (size_t)total * SECTOR;
    uint8_t *part = xmalloc(part_bytes);
    memset(part, 0, part_bytes);
    uint8_t *bs = part;
    bs[0] = 0xEB; bs[1] = 0x3C; bs[2] = 0x90;
    memcpy(bs + 3, "AURORAOS", 8);
    put16(bs + 11, SECTOR);
    bs[13] = (uint8_t)spc;
    put16(bs + 14, reserved);
    bs[16] = (uint8_t)nfats;
    put16(bs + 17, root_entries);
    put16(bs + 19, 0);
    bs[21] = 0xF8;
    put16(bs + 22, fatsz);
    put16(bs + 24, 63);
    put16(bs + 26, 255);
    put32(bs + 28, PART_START);
    put32(bs + 32, total);
    bs[36] = 0x80;
    bs[37] = 0;
    bs[38] = 0x29;
    put32(bs + 39, 0x41555230);
    memcpy(bs + 43, "AURORA     ", 11);
    memcpy(bs + 54, "FAT16   ", 8);
    bs[510] = 0x55;
    bs[511] = 0xAA;
    for (uint32_t i = 0; i < nfats; i++) {
        uint8_t *fp = part + (size_t)(reserved + i * fatsz) * SECTOR;
        for (uint32_t c = 0; c < clusters + 2; c++)
            put16(fp + 2 * c, f.fat[c]);
    }
    size_t root_off = (size_t)(reserved + nfats * fatsz) * SECTOR;
    memcpy(part + root_off, root_blob->p, root_blob->len);
    size_t data_off = root_off + (size_t)root_secs * SECTOR;
    for (size_t i = 0; i < f.nblobs; i++) {
        size_t off = data_off + (size_t)(f.blobs[i].cluster - 2) * f.cluster_bytes;
        if (off + f.blobs[i].data->len > part_bytes)
            die("image overflow");
        memcpy(part + off, f.blobs[i].data->p, f.blobs[i].data->len);
    }
    uint8_t mbr[SECTOR];
    memset(mbr, 0, sizeof mbr);
    put32(mbr + 440, 0x41555230);
    uint8_t *pe = mbr + 446;
    pe[0] = 0x80;
    pe[1] = 0xFE; pe[2] = 0xFF; pe[3] = 0xFF;
    pe[4] = 0xEF;
    pe[5] = 0xFE; pe[6] = 0xFF; pe[7] = 0xFF;
    put32(pe + 8, PART_START);
    put32(pe + 12, total);
    mbr[510] = 0x55;
    mbr[511] = 0xAA;
    FILE *o = fopen(argv[2], "wb");
    if (!o)
        die("cannot create %s", argv[2]);
    fwrite(mbr, 1, SECTOR, o);
    uint8_t *gap = xmalloc((PART_START - 1) * SECTOR);
    memset(gap, 0, (PART_START - 1) * SECTOR);
    fwrite(gap, 1, (PART_START - 1) * SECTOR, o);
    if (fwrite(part, 1, part_bytes, o) != part_bytes || fclose(o))
        die("cannot write %s", argv[2]);
    return 0;
}

/* ---- licence extracts ------------------------------------------------------------- */

static const char *find_str(const char *hay, const char *needle)
{
    const char *p = strstr(hay, needle);
    if (!p)
        die("text not found: %s", needle);
    return p;
}

/* Python str.strip(): ASCII whitespace (the inputs are ASCII). */
static bool py_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }

static int cmd_license_lua(int argc, char **argv)
{
    if (argc != 4)
        die("usage: abt license-lua LUA_H OUT");
    struct buf b = read_file(argv[2]);
    buf_add(&b, "", 1);
    const char *notice = find_str((char *)b.p, "* Copyright (C) 1994");
    const char *end = find_str(notice, "*/");
    struct buf o = { 0 };
    buf_str(&o, "Lua 5.4.9 (https://www.lua.org), MIT license:\n\n");
    /* "\n".join(line.lstrip("*").strip() for line in notice.splitlines()) + "\n" */
    const char *s = notice;
    bool first = true;
    while (s < end) {
        const char *e = s;
        while (e < end && *e != '\n' && *e != '\r')
            e++;
        const char *a = s, *z = e;
        while (a < z && *a == '*')
            a++;
        while (a < z && py_space(*a))
            a++;
        while (z > a && py_space(z[-1]))
            z--;
        if (!first)
            buf_str(&o, "\n");
        buf_add(&o, a, (size_t)(z - a));
        first = false;
        if (e < end && *e == '\r' && e + 1 < end && e[1] == '\n')
            e++;
        if (e >= end)
            break;
        s = e + 1;
    }
    buf_str(&o, "\n");
    update_file(argv[3], o.p, o.len);
    return 0;
}

static int cmd_license_stb(int argc, char **argv)
{
    if (argc != 4 && argc != 6)
        die("usage: abt license-stb STB_H OUT [NAME VERSION]");
    struct buf b = read_file(argv[2]);
    buf_add(&b, "", 1);
    const char *key = "This software is available under 2 licenses";
    const char *p = NULL, *q = (char *)b.p;
    while ((q = strstr(q, key))) {
        p = q;
        q++;
    }
    if (!p)
        die("licence text not found in %s", argv[2]);
    struct buf o = { 0 };
    /* NAME VERSION: stb_image's extract (tools/media16.py licence_texts) */
    if (argc == 6)
        buf_printf(&o, "%s %s", argv[4], argv[5]);
    else
        buf_str(&o, "stb_truetype.h v1.26");
    buf_str(&o, " (https://github.com/nothings/stb), used under the public-domain\n"
                "(Unlicense) alternative below:\n\n");
    buf_str(&o, p);
    update_file(argv[3], o.p, o.len);
    return 0;
}

/* ---- newlib configuration (user/libc/newlib.cfg) ------------------------------------ */

struct cfg {
    struct strlist true_conds, libc_dirs, libm_dirs, exclude;
    struct strlist flag_files, flag_vals;
    struct strlist patch_kind, patch_file, patch_a, patch_b;
    struct strlist hdr_from, hdr_to;
};

/* Reads one "quoted string" with \n \t \\ \" escapes; returns the end. */
static char *unquote(char *s, char **out)
{
    while (*s == ' ' || *s == '\t')
        s++;
    if (*s != '"')
        die("newlib.cfg: expected a quoted string at: %.40s", s);
    s++;
    struct buf b = { 0 };
    while (*s && *s != '"') {
        char c = *s++;
        if (c == '\\') {
            c = *s++;
            switch (c) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case '\\': c = '\\'; break;
            case '"': c = '"'; break;
            default: die("newlib.cfg: bad escape \\%c", c);
            }
        }
        buf_add(&b, &c, 1);
    }
    if (*s != '"')
        die("newlib.cfg: unterminated string");
    buf_add(&b, "", 1);
    *out = (char *)b.p;
    return s + 1;
}

static void words(char *s, struct strlist *out)
{
    for (;;) {
        while (*s == ' ' || *s == '\t')
            s++;
        if (!*s)
            break;
        char *e = s;
        while (*e && *e != ' ' && *e != '\t')
            e++;
        char c = *e;
        *e = 0;
        sl_add(out, xstrdup(s));
        if (!c)
            break;
        s = e + 1;
    }
}

static void read_cfg(const char *path, struct cfg *c)
{
    memset(c, 0, sizeof *c);
    struct buf b = read_file(path);
    buf_add(&b, "", 1);
    char *s = (char *)b.p;
    while (*s) {
        char *e = strchr(s, '\n');
        if (e)
            *e = 0;
        size_t n = strlen(s);
        if (n && s[n - 1] == '\r')
            s[--n] = 0;
        char *kw = s;
        while (*kw == ' ')
            kw++;
        if (*kw && *kw != '#') {
            char *sp = kw;
            while (*sp && *sp != ' ')
                sp++;
            char save = *sp;
            *sp = 0;
            char *rest = save ? sp + 1 : sp;
            if (!strcmp(kw, "true"))
                words(rest, &c->true_conds);
            else if (!strcmp(kw, "libc"))
                words(rest, &c->libc_dirs);
            else if (!strcmp(kw, "libm"))
                words(rest, &c->libm_dirs);
            else if (!strcmp(kw, "exclude"))
                words(rest, &c->exclude);
            else if (!strcmp(kw, "flags")) {
                struct strlist w = { 0 };
                words(rest, &w);
                if (w.n < 2)
                    die("newlib.cfg: flags FILE FLAG...");
                for (size_t i = 1; i < w.n; i++) {
                    sl_add(&c->flag_files, w.v[0]);
                    sl_add(&c->flag_vals, w.v[i]);
                }
            } else if (!strcmp(kw, "header")) {
                struct strlist w = { 0 };
                words(rest, &w);
                if (w.n != 2)
                    die("newlib.cfg: header FROM TO");
                sl_add(&c->hdr_from, w.v[0]);
                sl_add(&c->hdr_to, w.v[1]);
            } else if (!strcmp(kw, "patch") || !strcmp(kw, "replace")) {
                struct strlist w = { 0 };
                char *q = rest;
                while (*q == ' ')
                    q++;
                char *fe = q;
                while (*fe && *fe != ' ')
                    fe++;
                if (!*fe)
                    die("newlib.cfg: %s FILE \"A\" \"B\"", kw);
                *fe = 0;
                char *a, *bb;
                char *r = unquote(fe + 1, &a);
                unquote(r, &bb);
                sl_add(&c->patch_kind, xstrdup(kw));
                sl_add(&c->patch_file, xstrdup(q));
                sl_add(&c->patch_a, a);
                sl_add(&c->patch_b, bb);
                (void)w;
            } else {
                die("newlib.cfg: unknown keyword %s", kw);
            }
        }
        if (!e)
            break;
        s = e + 1;
    }
}

static bool sl_has(const struct strlist *l, const char *s)
{
    for (size_t i = 0; i < l->n; i++)
        if (!strcmp(l->v[i], s))
            return true;
    return false;
}

/* Sources listed in newlib's Makefile.inc for one directory (same rules as
 * tools/userland.py makefile_sources: if/else/endif with the configured
 * conditionals, %D%/file.c tokens, first occurrence wins). */
static void makefile_sources(const char *dir, const struct cfg *c, struct strlist *out)
{
    char mk[4096];
    snprintf(mk, sizeof mk, "%s/Makefile.inc", dir);
    FILE *f = fopen(mk, "rb");
    if (!f)
        return;
    fclose(f);
    struct buf b = read_file(mk);
    buf_add(&b, "", 1);
    bool stack[64];
    int depth = 0;
    struct strlist found = { 0 };
    char *s = (char *)b.p;
    while (*s) {
        char *e = s;
        while (*e && *e != '\n' && *e != '\r')
            e++;
        char ch = *e;
        *e = 0;
        char *line = s;
        while (py_space(*line))
            line++;
        char *le = line + strlen(line);
        while (le > line && py_space(le[-1]))
            *--le = 0;
        if (!strncmp(line, "if ", 3)) {
            char *cond = line + 3;
            while (py_space(*cond))
                cond++;
            bool neg = *cond == '!';
            while (*cond == '!')
                cond++;
            bool val = sl_has(&c->true_conds, cond);
            if (depth < 64)
                stack[depth++] = val != neg;
        } else if (!strncmp(line, "else", 4)) {
            if (depth)
                stack[depth - 1] = !stack[depth - 1];
        } else if (!strncmp(line, "endif", 5)) {
            if (depth)
                depth--;
        } else {
            bool on = true;
            for (int i = 0; i < depth; i++)
                on = on && stack[i];
            if (on) {
                /* re.findall(r"%D%/([A-Za-z0-9_\-./]+\.(?:c|S))", line) */
                const char *p = line;
                while ((p = strstr(p, "%D%/"))) {
                    const char *t = p + 4, *q = t;
                    while (isalnum((unsigned char)*q) || *q == '_' || *q == '-' || *q == '.' || *q == '/')
                        q++;
                    /* greedy match, then backtrack to the last ".c"/".S" */
                    const char *end = NULL;
                    for (const char *r = q; r >= t + 2; r--)
                        if (r[-2] == '.' && (r[-1] == 'c' || r[-1] == 'S')) {
                            end = r;
                            break;
                        }
                    if (end && end > t + 2) {
                        char tok[512];
                        size_t n = (size_t)(end - t);
                        if (n < sizeof tok) {
                            memcpy(tok, t, n);
                            tok[n] = 0;
                            char full[4096];
                            snprintf(full, sizeof full, "%s/%s", dir, tok);
                            if (!sl_has(&found, full))
                                sl_add(&found, xstrdup(full));
                        }
                        p = end;
                    } else {
                        p = t;
                    }
                }
            }
        }
        if (!ch)
            break;
        if (ch == '\r' && e[1] == '\n')
            e++;
        s = e + 1;
    }
    for (size_t i = 0; i < found.n; i++)
        sl_add(out, found.v[i]);
    free(found.v);
    free(b.p);
}

static void mk_escape(struct buf *o, const char *s)
{
    for (; *s; s++) {
        if (*s == ' ' || *s == '#' || *s == '$')
            buf_add(o, "\\", 1);
        buf_add(o, s, 1);
    }
}

static int cmd_newlib_mk(int argc, char **argv)
{
    if (argc != 6 && argc != 7)
        die("usage: abt newlib-mk NEWLIB CFG OBJDIR OUT.mk [PREFIX]");
    const char *nl = argv[2], *objdir = argv[4];
    /* 1.2: PREFIX (default NEWLIB) names the variables, so the shared
     * libc's position-independent objects get a second list. */
    const char *pfx = argc == 7 ? argv[6] : "NEWLIB";
    struct cfg c;
    read_cfg(argv[3], &c);
    struct buf o = { 0 };
    buf_str(&o, "# Generated by abt newlib-mk from newlib's Makefile.inc files. Do not edit.\n");
    for (int lib = 0; lib < 2; lib++) {
        struct strlist *dirs = lib == 0 ? &c.libc_dirs : &c.libm_dirs;
        struct strlist objs = { 0 };
        for (size_t i = 0; i < dirs->n; i++) {
            char dir[4096];
            snprintf(dir, sizeof dir, "%s/newlib/%s/%s", nl, lib == 0 ? "libc" : "libm", dirs->v[i]);
            struct strlist srcs = { 0 };
            makefile_sources(dir, &c, &srcs);
            for (size_t k = 0; k < srcs.n; k++) {
                const char *src = srcs.v[k];
                char rel[4096];
                snprintf(rel, sizeof rel, "%s", src + strlen(nl) + strlen("/newlib/"));
                if (lib == 0 && sl_has(&c.exclude, rel))
                    continue;
                char obj[4096];
                snprintf(obj, sizeof obj, "%s/", objdir);
                size_t ol = strlen(obj);
                for (const char *r = rel; *r && ol + 4 < sizeof obj; r++)
                    obj[ol++] = *r == '/' ? '_' : *r;
                snprintf(obj + ol, sizeof obj - ol, ".o");
                char sdir[4096];
                snprintf(sdir, sizeof sdir, "%s", src);
                *strrchr(sdir, '/') = 0;
                sl_add(&objs, xstrdup(obj));
                mk_escape(&o, obj);
                buf_str(&o, ": ");
                mk_escape(&o, src);
                buf_printf(&o, " | $(NEWLIB_HEADERS)\n\t$(%s_CC) -I ", pfx);
                buf_str(&o, sdir);
                if (lib == 1)
                    buf_printf(&o, " -I %s/newlib/libm/common", nl);
                for (size_t f = 0; f < c.flag_files.n; f++)
                    if (!strcmp(c.flag_files.v[f], rel))
                        buf_printf(&o, " %s", c.flag_vals.v[f]);
                buf_str(&o, " -c $< -o $@\n");
            }
        }
        buf_printf(&o, lib == 0 ? "%s_LIBC_OBJS :=" : "%s_LIBM_OBJS :=", pfx);
        for (size_t i = 0; i < objs.n; i++) {
            buf_str(&o, " \\\n  ");
            mk_escape(&o, objs.v[i]);
        }
        buf_str(&o, "\n");
    }
    update_file(argv[5], o.p, o.len);
    return 0;
}

static void copy_tree(const char *from, const char *to)
{
    struct strlist files = { 0 };
    walk(from, "", &files, false);
    for (size_t i = 0; i < files.n; i++) {
        char s[4096], d[4096];
        snprintf(s, sizeof s, "%s/%s", from, files.v[i]);
        snprintf(d, sizeof d, "%s/%s", to, files.v[i]);
        char dir[4096];
        snprintf(dir, sizeof dir, "%s", d);
        *strrchr(dir, '/') = 0;
        mkdirs(dir);
        struct buf b = read_file(s);
        update_file(d, b.p, b.len);
        free(b.p);
    }
}

static size_t count_occ(const char *hay, const char *needle)
{
    size_t n = 0, nl = strlen(needle);
    for (const char *p = hay; (p = strstr(p, needle)); p += nl)
        n++;
    return n;
}

static int cmd_newlib_headers(int argc, char **argv)
{
    if (argc != 7)
        die("usage: abt newlib-headers NEWLIB CFG LIBC_INCLUDE ABI_H OUT_INCLUDE");
    struct cfg c;
    read_cfg(argv[3], &c);
    const char *out = argv[6];
    char src[4096];
    snprintf(src, sizeof src, "%s/newlib/libc/include", argv[2]);
    mkdirs(out);
    copy_tree(src, out);
    copy_tree(argv[4], out);
    char abi[4096];
    snprintf(abi, sizeof abi, "%s/aurora_abi.h", out);
    struct buf a = read_file(argv[5]);
    update_file(abi, a.p, a.len);
    for (size_t i = 0; i < c.hdr_from.n; i++) {
        char from[4096], to[4096];
        snprintf(from, sizeof from, "%s/newlib/%s", argv[2], c.hdr_from.v[i]);
        snprintf(to, sizeof to, "%s/%s", out, c.hdr_to.v[i]);
        struct buf h = read_file(from);
        update_file(to, h.p, h.len);
        free(h.p);
    }
    for (size_t i = 0; i < c.patch_kind.n; i++) {
        char p[4096];
        snprintf(p, sizeof p, "%s/%s", out, c.patch_file.v[i]);
        struct buf b = read_file(p);
        buf_add(&b, "", 1);
        const char *s = (char *)b.p, *old = c.patch_a.v[i];
        if (count_occ(s, old) != 1)
            die("newlib header %s anchor not found exactly once in %s", c.patch_kind.v[i], c.patch_file.v[i]);
        const char *at = strstr(s, old);
        struct buf o = { 0 };
        bool replace = !strcmp(c.patch_kind.v[i], "replace");
        buf_add(&o, s, (size_t)(at - s));
        if (!replace)
            buf_str(&o, old);
        buf_str(&o, c.patch_b.v[i]);
        buf_str(&o, at + strlen(old));
        update_file(p, o.p, o.len);
        free(o.p);
        free(b.p);
    }
    return 0;
}

/* ---- abt ls -------------------------------------------------------------------- */

static int cmd_ls(int argc, char **argv)
{
    if (argc < 4 || argc > 5)
        die("usage: abt ls DIR SUFFIX [EXCLUDED-COMPONENT]");
    struct strlist files = { 0 };
    walk(argv[2], "", &files, false);
    qsort(files.v, files.n, sizeof *files.v, path_cmp_q);
    size_t sl = strlen(argv[3]);
    for (size_t i = 0; i < files.n; i++) {
        const char *f = files.v[i];
        size_t n = strlen(f);
        if (n < sl || strcmp(f + n - sl, argv[3]))
            continue;
        if (argc == 5) {
            bool skip = false;
            const char *c = f;
            size_t xl = strlen(argv[4]);
            while (*c) {
                const char *e = strchr(c, '/');
                size_t cl = e ? (size_t)(e - c) : strlen(c);
                if (cl == xl && !memcmp(c, argv[4], xl))
                    skip = true;
                if (!e)
                    break;
                c = e + 1;
            }
            if (skip)
                continue;
        }
        printf("%s/%s\n", argv[2], f);
    }
    return 0;
}

/* ---- abt sha256 / cmp ------------------------------------------------------------- */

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

static int cmd_sha256(int argc, char **argv)
{
    for (int i = 2; i < argc; i++) {
        FILE *f = fopen(argv[i], "rb");
        if (!f)
            die("cannot open %s", argv[i]);
        struct sha256 s;
        sha256_init(&s);
        static uint8_t chunk[1 << 16];
        size_t n;
        while ((n = fread(chunk, 1, sizeof chunk, f)) > 0)
            sha256_update(&s, chunk, n);
        fclose(f);
        uint8_t d[32];
        sha256_final(&s, d);
        for (int k = 0; k < 32; k++)
            printf("%02x", d[k]);
        printf("  %s\n", argv[i]);
    }
    return 0;
}

static int cmd_cmp(int argc, char **argv)
{
    if (argc != 4)
        die("usage: abt cmp A B");
    struct buf a = read_file(argv[2]), b = read_file(argv[3]);
    if (a.len != b.len || (a.len && memcmp(a.p, b.p, a.len))) {
        size_t i = 0;
        while (i < a.len && i < b.len && a.p[i] == b.p[i])
            i++;
        printf("%s %s differ: first difference at byte %zu (sizes %zu, %zu)\n", argv[2], argv[3], i, a.len, b.len);
        return 1;
    }
    return 0;
}

/* ---- small file utilities (so build.mk needs no shell) ----------------------------- */

static int cmd_mkdir(int argc, char **argv)
{
    for (int i = 2; i < argc; i++) {
        mkdirs(argv[i]);
        if (!is_dir(argv[i]))
            die("cannot create directory %s", argv[i]);
    }
    return 0;
}

static void copy_file(const char *from, const char *to)
{
    struct buf b = read_file(from);
    update_file(to, b.p, b.len);
    free(b.p);
}

static int cmd_copy(int argc, char **argv)
{
    if (argc < 3)
        die("usage: abt copy DIR FILE...");
    for (int i = 3; i < argc; i++) {
        const char *base = strrchr(argv[i], '/');
        char to[4096];
        snprintf(to, sizeof to, "%s/%s", argv[2], base ? base + 1 : argv[i]);
        copy_file(argv[i], to);
    }
    return 0;
}

static int cmd_copyas(int argc, char **argv)
{
    if (argc != 4)
        die("usage: abt copyas FROM TO");
    copy_file(argv[2], argv[3]);
    return 0;
}

static int cmd_touch(int argc, char **argv)
{
    for (int i = 2; i < argc; i++) {
        FILE *f = fopen(argv[i], "ab");
        if (!f)
            die("cannot touch %s", argv[i]);
        fclose(f);
        /* rewrite so the modification time moves even if the file existed */
        struct buf b = read_file(argv[i]);
        write_file(argv[i], b.p, b.len);
        free(b.p);
    }
    return 0;
}

static int cmd_rm(int argc, char **argv)
{
    for (int i = 2; i < argc; i++)
        remove(argv[i]); /* missing files are fine */
    return 0;
}

/* abt pyconst FILE NAME: the string value of `NAME = "..."` in a Python
 * file (build.py's VERSION, so the version has one source). */
static int cmd_pyconst(int argc, char **argv)
{
    if (argc != 4)
        die("usage: abt pyconst FILE NAME");
    struct buf b = read_file(argv[2]);
    buf_add(&b, "", 1);
    char pat[256];
    snprintf(pat, sizeof pat, "\n%s = \"", argv[3]);
    const char *p = strstr((char *)b.p, pat);
    if (!p)
        die("%s not found in %s", argv[3], argv[2]);
    p += strlen(pat);
    const char *e = strchr(p, '"');
    if (!e)
        die("bad %s in %s", argv[3], argv[2]);
    printf("%.*s\n", (int)(e - p), p);
    return 0;
}

/* ---- integration additions (1.5, 1.6, 2.3 in the self-hosted build) ----------------- */

/* Splits a buffer (NUL-terminated) into lines, dropping "\r" before "\n". */
static void lines_of(char *text, struct strlist *out)
{
    char *s = text;
    while (*s) {
        char *e = strchr(s, '\n');
        if (e)
            *e = 0;
        size_t n = strlen(s);
        if (n && s[n - 1] == '\r')
            s[n - 1] = 0;
        sl_add(out, s);
        if (!e)
            break;
        s = e + 1;
    }
}

static char *trim(char *s)
{
    while (py_space(*s))
        s++;
    size_t n = strlen(s);
    while (n && py_space(s[n - 1]))
        s[--n] = 0;
    return s;
}

/* "XXXX" or "XXXX..YYYY" (hex) */
static void ucd_range(const char *f, uint32_t *lo, uint32_t *hi)
{
    char *end;
    *lo = *hi = (uint32_t)strtoul(f, &end, 16);
    if (end[0] == '.' && end[1] == '.')
        *hi = (uint32_t)strtoul(end + 2, &end, 16);
}

/* Up to `max` ";"-separated, trimmed fields of a data line (comment removed); returns the count. */
static int ucd_fields(char *line, char **f, int max)
{
    char *h = strchr(line, '#');
    if (h)
        *h = 0;
    char *s = trim(line);
    if (!*s)
        return 0;
    int n = 0;
    while (n < max) {
        char *e = strchr(s, ';');
        if (e)
            *e = 0;
        f[n++] = trim(s);
        if (!e)
            break;
        s = e + 1;
    }
    return n;
}

static const char *const BIDI_CLASSES[] = { "L", "R", "AL", "EN", "ES", "ET", "AN", "CS", "NSM", "BN", "B", "S",
                                           "WS", "ON", "LRE", "LRO", "RLE", "RLO", "PDF", "LRI", "RLI", "FSI",
                                           "PDI" };
static const char *const BIDI_LONG[][2] = {
    { "Left_To_Right", "L" }, { "Right_To_Left", "R" }, { "Arabic_Letter", "AL" }, { "European_Number", "EN" },
    { "European_Separator", "ES" }, { "European_Terminator", "ET" }, { "Arabic_Number", "AN" },
    { "Common_Separator", "CS" }, { "Nonspacing_Mark", "NSM" }, { "Boundary_Neutral", "BN" },
    { "Paragraph_Separator", "B" }, { "Segment_Separator", "S" }, { "White_Space", "WS" },
    { "Other_Neutral", "ON" }, { "Left_To_Right_Embedding", "LRE" }, { "Left_To_Right_Override", "LRO" },
    { "Right_To_Left_Embedding", "RLE" }, { "Right_To_Left_Override", "RLO" },
    { "Pop_Directional_Format", "PDF" }, { "Left_To_Right_Isolate", "LRI" }, { "Right_To_Left_Isolate", "RLI" },
    { "First_Strong_Isolate", "FSI" }, { "Pop_Directional_Isolate", "PDI" },
};

static uint8_t bidi_index(const char *v)
{
    for (size_t i = 0; i < sizeof BIDI_LONG / sizeof BIDI_LONG[0]; i++)
        if (!strcmp(v, BIDI_LONG[i][0]))
            v = BIDI_LONG[i][1];
    for (size_t i = 0; i < sizeof BIDI_CLASSES / sizeof BIDI_CLASSES[0]; i++)
        if (!strcmp(v, BIDI_CLASSES[i]))
            return (uint8_t)i;
    die("unknown bidi class %s", v);
    return 0;
}

struct u3 { uint32_t a, b, c; };
static int u3_cmp(const void *x, const void *y)
{
    const struct u3 *p = x, *q = y;
    if (p->a != q->a) return p->a < q->a ? -1 : 1;
    if (p->b != q->b) return p->b < q->b ? -1 : 1;
    return (p->c > q->c) - (p->c < q->c);
}

/* Pairs (or triples) from BidiBrackets.txt / BidiMirroring.txt, sorted. */
static struct u3 *ucd_pairs(const char *path, bool brackets, size_t *count)
{
    struct buf b = read_file(path);
    buf_add(&b, "", 1);
    struct strlist ls = { 0 };
    lines_of((char *)b.p, &ls);
    struct u3 *v = xmalloc((ls.n + 1) * sizeof *v);
    size_t n = 0;
    for (size_t i = 0; i < ls.n; i++) {
        char *f[3];
        int k = ucd_fields(ls.v[i], f, 3);
        if (!k)
            continue;
        if (k < (brackets ? 3 : 2))
            die("%s: bad line", path);
        v[n].a = (uint32_t)strtoul(f[0], NULL, 16);
        v[n].b = (uint32_t)strtoul(f[1], NULL, 16);
        v[n].c = brackets && !strcmp(f[2], "o");
        n++;
    }
    qsort(v, n, sizeof *v, u3_cmp);
    *count = n;
    return v;
}

/* abt unicode: tools/gen_unicode.py in C (same text, byte for byte). */
static int cmd_unicode(int argc, char **argv)
{
    if (argc != 6)
        die("usage: abt unicode DerivedBidiClass.txt BidiBrackets.txt BidiMirroring.txt OUT.c");
    uint8_t *cls = xmalloc(0x110001);
    memset(cls, bidi_index("L"), 0x110001);
    struct buf b = read_file(argv[2]);
    buf_add(&b, "", 1);
    struct strlist ls = { 0 };
    lines_of((char *)b.p, &ls);
    /* @missing defaults first, then the data lines */
    for (size_t i = 0; i < ls.n; i++) {
        const char *s = ls.v[i];
        if (*s++ != '#')
            continue;
        while (py_space(*s))
            s++;
        if (strncmp(s, "@missing:", 9))
            continue;
        s += 9;
        while (py_space(*s))
            s++;
        const char *r = s;
        while ((*s >= '0' && *s <= '9') || (*s >= 'A' && *s <= 'F') || *s == '.')
            s++;
        if (s == r)
            continue;
        char rng[64];
        snprintf(rng, sizeof rng, "%.*s", (int)(s - r), r);
        while (py_space(*s))
            s++;
        if (*s++ != ';')
            continue;
        while (py_space(*s))
            s++;
        const char *w = s;
        while (isalnum((unsigned char)*s) || *s == '_')
            s++;
        if (s == w)
            continue;
        char val[64];
        snprintf(val, sizeof val, "%.*s", (int)(s - w), w);
        uint32_t lo, hi;
        ucd_range(rng, &lo, &hi);
        memset(cls + lo, bidi_index(val), hi - lo + 1);
    }
    for (size_t i = 0; i < ls.n; i++) {
        char *f[2];
        char *line = xstrdup(ls.v[i]);
        if (ucd_fields(line, f, 2) == 2) {
            uint32_t lo, hi;
            ucd_range(f[0], &lo, &hi);
            memset(cls + lo, bidi_index(f[1]), hi - lo + 1);
        }
        free(line);
    }
    struct buf o = { 0 };
    buf_str(&o, "/* Generated by tools/gen_unicode.py from Unicode 17.0.0 data. Do not edit. */\n"
                "#include <stdint.h>\n"
                "const struct { uint32_t lo, hi; uint8_t cls; } bidi_ranges[] = {\n");
    unsigned nr = 0;
    uint32_t start = 0;
    for (uint32_t cp = 1; cp <= 0x110000; cp++) {
        if (cp == 0x110000 || cls[cp] != cls[start]) {
            buf_printf(&o, "    { 0x%X, 0x%X, %u },\n", start, cp - 1, cls[start]);
            nr++;
            start = cp;
        }
    }
    size_t nb, nm;
    struct u3 *br = ucd_pairs(argv[3], true, &nb), *mi = ucd_pairs(argv[4], false, &nm);
    buf_printf(&o, "};\nconst unsigned bidi_nranges = %u;\n"
                   "const struct { uint32_t cp, pair; uint8_t open; } bidi_brackets[] = {\n", nr);
    for (size_t i = 0; i < nb; i++)
        buf_printf(&o, "    { 0x%X, 0x%X, %u },\n", br[i].a, br[i].b, br[i].c);
    buf_printf(&o, "};\nconst unsigned bidi_nbrackets = %u;\n"
                   "const struct { uint32_t cp, mirror; } bidi_mirrors[] = {\n", (unsigned)nb);
    for (size_t i = 0; i < nm; i++)
        buf_printf(&o, "    { 0x%X, 0x%X },\n", mi[i].a, mi[i].b);
    buf_printf(&o, "};\nconst unsigned bidi_nmirrors = %u;\n", (unsigned)nm);
    update_file(argv[5], o.p, o.len);
    return 0;
}

/* abt license-dropbear: tools/dropbear_port.py license_text(). */
static int cmd_license_dropbear(int argc, char **argv)
{
    if (argc != 4)
        die("usage: abt license-dropbear DROPBEAR_DIR OUT");
    struct buf o = { 0 };
    char path[4096];
    buf_str(&o, "Dropbear SSH 2026.94 (https://matt.ucc.asn.au/dropbear/dropbear.html): dropbear, dbclient,\n"
                "dropbearkey, scp, dbselftest, with its bundled libtomcrypt and libtommath.\n\n");
    const char *parts[] = { "", "libtomcrypt", "libtommath" };
    for (int i = 0; i < 3; i++) {
        if (i)
            buf_printf(&o, "\n\n----- %s/LICENSE -----\n\n", parts[i]);
        snprintf(path, sizeof path, "%s/%s%sLICENSE", argv[2], parts[i], i ? "/" : "");
        struct buf b = read_file(path);
        buf_add(&o, b.p, b.len);
        free(b.p);
    }
    update_file(argv[3], o.p, o.len);
    return 0;
}

/* abt ifndef-wrap: every "#define X Y" line wrapped in #ifndef X (Dropbear's
 * src/ifndef_wrapper.sh; tools/dropbear_port.py guard_header()). */
static int cmd_ifndef_wrap(int argc, char **argv)
{
    if (argc != 4)
        die("usage: abt ifndef-wrap DEFAULT_OPTIONS_H OUT");
    struct buf b = read_file(argv[2]);
    buf_add(&b, "", 1);
    struct strlist ls = { 0 };
    lines_of((char *)b.p, &ls);
    if (ls.n && !*ls.v[ls.n - 1])
        ls.n--; /* splitlines(): no empty line after the last newline */
    struct buf o = { 0 };
    for (size_t i = 0; i < ls.n; i++) {
        const char *s = ls.v[i], *p = s;
        while (*p == ' ')
            p++;
        const char *name = NULL, *ne = NULL;
        if (!strncmp(p, "#define ", 8)) {
            name = ne = p + 8;
            while (*ne && *ne != ' ')
                ne++;
            if (ne == name || *ne != ' ')
                name = NULL;
        }
        if (name)
            buf_printf(&o, "#ifndef %.*s\n%s\n#endif\n", (int)(ne - name), name, s);
        else
            buf_printf(&o, "%s\n", s);
    }
    update_file(argv[3], o.p, o.len);
    return 0;
}

/* abt makeobjs: the objects of the first "OBJECTS =" line (continuations joined). */
static int cmd_makeobjs(int argc, char **argv)
{
    if (argc != 3)
        die("usage: abt makeobjs MAKEFILE.IN");
    struct buf b = read_file(argv[2]);
    buf_add(&b, "", 1);
    char *t = (char *)b.p, *w = t;
    for (char *r = t; *r; r++) {
        if (r[0] == '\\' && r[1] == '\n') {
            *w++ = ' ';
            r++;
        } else {
            *w++ = *r;
        }
    }
    *w = 0;
    struct strlist ls = { 0 };
    lines_of(t, &ls);
    for (size_t i = 0; i < ls.n; i++) {
        char *s = ls.v[i];
        if (strncmp(s, "OBJECTS", 7))
            continue;
        s += 7;
        while (py_space(*s))
            s++;
        if (*s != '=')
            continue;
        for (char *tok = strtok(s + 1, " \t\r\f\v"); tok; tok = strtok(NULL, " \t\r\f\v")) {
            size_t n = strlen(tok);
            if (n > 2 && !strcmp(tok + n - 2, ".o"))
                printf("%s\n", tok);
        }
        return 0;
    }
    die("no OBJECTS in %s", argv[2]);
    return 1;
}

/* abt echo OUT WORD...: the words, space-separated, and a newline (binary: make's
 * $(file) writes CRLF on Windows). */
static int cmd_echo(int argc, char **argv)
{
    if (argc < 3)
        die("usage: abt echo OUT WORD...");
    struct buf o = { 0 };
    for (int i = 3; i < argc; i++) {
        if (i > 3)
            buf_str(&o, " ");
        buf_str(&o, argv[i]);
    }
    buf_str(&o, "\n");
    update_file(argv[2], o.p, o.len);
    return 0;
}

/* abt release-number VERSION: major*10000 + minor*100 + patch (build.py RELEASE). */
static int cmd_release_number(int argc, char **argv)
{
    if (argc != 3)
        die("usage: abt release-number VERSION");
    long m[3] = { 0, 0, 0 };
    const char *s = argv[2];
    for (int i = 0; i < 3; i++) {
        char *e;
        m[i] = strtol(s, &e, 10);
        if (e == s)
            die("bad version %s", argv[2]);
        if (*e != '.')
            break;
        s = e + 1;
    }
    printf("%ld\n", m[0] * 10000 + m[1] * 100 + m[2]);
    return 0;
}

/* ---- abt strip: llvm-strip --strip-all for user programs ----------------------------- */

static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t get64(const uint8_t *p) { return get32(p) | (uint64_t)get32(p + 4) << 32; }

/* llvm's StringTableBuilder order: strings compared from their last byte
 * backwards, larger first, a string that runs out of bytes smallest (the
 * order multikeySort produces), so a string follows the strings it is a
 * suffix of. */
static int tail_cmp_q(const void *x, const void *y)
{
    const char *a = *(char *const *)x, *b = *(char *const *)y;
    size_t la = strlen(a), lb = strlen(b);
    for (size_t i = 0;; i++) {
        int ca = i < la ? (unsigned char)a[la - 1 - i] : -1, cb = i < lb ? (unsigned char)b[lb - 1 - i] : -1;
        if (ca != cb)
            return ca > cb ? -1 : 1;
        if (ca < 0)
            return 0;
    }
}

/* What `llvm-strip --strip-all` (LLVM 23) writes for a static PIE linked by
 * build.mk/build.py: the bytes up to the end of the last segment unchanged,
 * then a new section-name table (tail-merged, StringTableBuilder's ELF
 * layout), then the section headers (8-byte aligned) of every section that
 * is allocated, plus the name table.
 * shortcut: non-allocated sections inside a segment and links to removed
 * sections are refused, not handled; user programs have neither. */
static int cmd_strip(int argc, char **argv)
{
    if (argc != 4)
        die("usage: abt strip IN OUT");
    struct buf in = read_file(argv[2]);
    const uint8_t *d = in.p;
    if (in.len < 64 || memcmp(d, "\177ELF\2\1", 6))
        die("%s: not a little-endian ELF64 file", argv[2]);
    uint64_t phoff = get64(d + 0x20), shoff = get64(d + 0x28);
    unsigned phentsize = get16(d + 0x36), phnum = get16(d + 0x38), shentsize = get16(d + 0x3a);
    unsigned shnum = get16(d + 0x3c), shstrndx = get16(d + 0x3e);
    if (shentsize != 64 || shoff + (uint64_t)shnum * 64 > in.len || shstrndx >= shnum || !shnum)
        die("%s: bad section headers", argv[2]);
    uint64_t end = phoff + (uint64_t)phnum * phentsize;
    for (unsigned i = 0; i < phnum; i++) {
        const uint8_t *ph = d + phoff + (uint64_t)i * phentsize;
        uint64_t e = get64(ph + 8) + get64(ph + 32);
        if (e > end)
            end = e;
    }
    if (end > in.len)
        die("%s: segment beyond the end of the file", argv[2]);
    const uint8_t *sh = d + shoff;
    const char *names = (const char *)d + get64(sh + shstrndx * 64 + 24);
    unsigned *newidx = xmalloc(shnum * sizeof *newidx);
    unsigned nkeep = 0;
    for (unsigned i = 0; i < shnum; i++) {
        const uint8_t *s = sh + i * 64;
        bool keep = i == 0 || i == shstrndx || (get64(s + 8) & 2 /* SHF_ALLOC */);
        if (!keep && get32(s + 4) != 8 /* NOBITS */ && get64(s + 24) < end)
            die("%s: section %u (non-allocated) lies inside the segments", argv[2], i);
        newidx[i] = keep ? nkeep++ : 0;
        if (!keep)
            newidx[i] = ~0u;
    }
    for (unsigned i = 0; i < shnum; i++)
        if (newidx[i] != ~0u && get32(sh + i * 64 + 40) && newidx[get32(sh + i * 64 + 40)] == ~0u)
            die("%s: section %u links to a removed section", argv[2], i);
    /* the new name table */
    struct strlist sl = { 0 };
    for (unsigned i = 1; i < shnum; i++)
        if (newidx[i] != ~0u)
            sl_add(&sl, (char *)names + get32(sh + i * 64));
    qsort(sl.v, sl.n, sizeof *sl.v, tail_cmp_q);
    struct buf tab = { 0 };
    buf_add(&tab, "", 1);
    size_t *offs = xmalloc((sl.n + 1) * sizeof *offs);
    const char *prev = NULL;
    for (size_t i = 0; i < sl.n; i++) {
        size_t n = strlen(sl.v[i]);
        if (prev && strlen(prev) >= n && !strcmp(prev + strlen(prev) - n, sl.v[i])) {
            offs[i] = tab.len - n - 1;
            continue;
        }
        offs[i] = tab.len;
        buf_add(&tab, sl.v[i], n + 1);
        prev = sl.v[i];
    }
    struct buf o = { 0 };
    buf_add(&o, d, end);
    uint64_t tab_off = o.len;
    buf_add(&o, tab.p, tab.len);
    while (o.len % 8)
        buf_zero(&o, 1);
    uint64_t new_shoff = o.len;
    for (unsigned i = 0; i < shnum; i++) {
        if (newidx[i] == ~0u)
            continue;
        uint8_t h[64];
        memcpy(h, sh + i * 64, 64);
        if (i) {
            const char *nm = names + get32(h);
            for (size_t k = 0; k < sl.n; k++)
                if (sl.v[k] == nm)
                    put32(h, (uint32_t)offs[k]);
            if (get32(h + 40))
                put32(h + 40, newidx[get32(h + 40)]);
        }
        if (i == shstrndx) {
            put64(h + 24, tab_off);
            put64(h + 32, tab.len);
        }
        buf_add(&o, h, 64);
    }
    put64(o.p + 0x28, new_shoff);
    put16(o.p + 0x3c, nkeep);
    put16(o.p + 0x3e, newidx[shstrndx]);
    update_file(argv[3], o.p, o.len);
    return 0;
}

/* ---- abt syms: /system/symbols/<program>.sym (2.4 crash reporter) ------------------- */

struct sym {
    uint64_t addr;
    const char *name;
};

static int sym_cmp(const void *x, const void *y)
{
    const struct sym *a = x, *b = y;
    if (a->addr != b->addr)
        return a->addr < b->addr ? -1 : 1;
    return strcmp(a->name, b->name);
}

/* The defined symbols of .symtab in executable sections (functions and
 * labels; no section or file symbols), sorted by address then name, the
 * first name per address, one "hex-address name" line each. build.py uses
 * this too (it used llvm-nm before the merge with 1.1, D-INT-11). */
static int cmd_syms(int argc, char **argv)
{
    if (argc != 4)
        die("usage: abt syms IN OUT");
    struct buf in = read_file(argv[2]);
    const uint8_t *d = in.p;
    if (in.len < 64 || memcmp(d, "\177ELF\2\1", 6))
        die("%s: not a little-endian ELF64 file", argv[2]);
    uint64_t shoff = get64(d + 0x28);
    unsigned shentsize = get16(d + 0x3a), shnum = get16(d + 0x3c);
    if (shentsize != 64 || shoff > in.len || (uint64_t)shnum * 64 > in.len - shoff)
        die("%s: bad section headers", argv[2]);
    const uint8_t *sh = d + shoff;
    struct sym *v = NULL;
    size_t n = 0;
    for (unsigned i = 0; i < shnum; i++) {
        const uint8_t *s = sh + i * 64;
        if (get32(s + 4) != 2 /* SHT_SYMTAB */)
            continue;
        uint64_t off = get64(s + 24), size = get64(s + 32);
        unsigned link = get32(s + 40);
        if (off > in.len || size > in.len - off || link >= shnum)
            die("%s: bad symbol table", argv[2]);
        uint64_t stroff = get64(sh + link * 64 + 24), strsz = get64(sh + link * 64 + 32);
        if (stroff > in.len || strsz > in.len - stroff || !strsz || d[stroff + strsz - 1])
            die("%s: bad string table", argv[2]);
        v = xrealloc(v, (n + size / 24) * sizeof *v);
        for (uint64_t k = 24; k + 24 <= size; k += 24) { /* entry 0 is the null symbol */
            const uint8_t *e = d + off + k;
            unsigned type = e[4] & 15, shndx = get16(e + 6);
            uint32_t name = get32(e);
            if (type == 3 /* SECTION */ || type == 4 /* FILE */ || !shndx || shndx >= shnum || name >= strsz ||
                !d[stroff + name] || !(get64(sh + shndx * 64 + 8) & 4 /* SHF_EXECINSTR */))
                continue;
            v[n].addr = get64(e + 8);
            v[n++].name = (const char *)d + stroff + name;
        }
    }
    qsort(v, n, sizeof *v, sym_cmp);
    struct buf o = { 0 };
    for (size_t i = 0; i < n; i++)
        if (!i || v[i].addr != v[i - 1].addr) {
            buf_printf(&o, "%llx ", (unsigned long long)v[i].addr);
            buf_str(&o, v[i].name); /* C++ names can be longer than buf_printf's 4 KiB */
            buf_str(&o, "\n");
        }
    update_file(argv[3], o.p, o.len);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2)
        die("usage: abt COMMAND ... (see tools/native/abt.c)");
    const char *c = argv[1];
    if (!strcmp(c, "assets")) return cmd_assets(argc, argv);
    if (!strcmp(c, "wav")) return cmd_wav(argc, argv);
    if (!strcmp(c, "initramfs")) return cmd_initramfs(argc, argv);
    if (!strcmp(c, "mkfat")) return cmd_mkfat(argc, argv);
    if (!strcmp(c, "license-lua")) return cmd_license_lua(argc, argv);
    if (!strcmp(c, "license-stb")) return cmd_license_stb(argc, argv);
    if (!strcmp(c, "newlib-headers")) return cmd_newlib_headers(argc, argv);
    if (!strcmp(c, "newlib-mk")) return cmd_newlib_mk(argc, argv);
    if (!strcmp(c, "ls")) return cmd_ls(argc, argv);
    if (!strcmp(c, "sha256")) return cmd_sha256(argc, argv);
    if (!strcmp(c, "cmp")) return cmd_cmp(argc, argv);
    if (!strcmp(c, "mkdir")) return cmd_mkdir(argc, argv);
    if (!strcmp(c, "copy")) return cmd_copy(argc, argv);
    if (!strcmp(c, "copyas")) return cmd_copyas(argc, argv);
    if (!strcmp(c, "touch")) return cmd_touch(argc, argv);
    if (!strcmp(c, "rm")) return cmd_rm(argc, argv);
    if (!strcmp(c, "pyconst")) return cmd_pyconst(argc, argv);
    if (!strcmp(c, "license-dropbear")) return cmd_license_dropbear(argc, argv);
    if (!strcmp(c, "unicode")) return cmd_unicode(argc, argv);
    if (!strcmp(c, "ifndef-wrap")) return cmd_ifndef_wrap(argc, argv);
    if (!strcmp(c, "makeobjs")) return cmd_makeobjs(argc, argv);
    if (!strcmp(c, "release-number")) return cmd_release_number(argc, argv);
    if (!strcmp(c, "strip")) return cmd_strip(argc, argv);
    if (!strcmp(c, "syms")) return cmd_syms(argc, argv);
    if (!strcmp(c, "echo")) return cmd_echo(argc, argv);
    die("unknown command %s", c);
    return 2;
}
