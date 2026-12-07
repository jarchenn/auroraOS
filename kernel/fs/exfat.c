/* exFAT read-write (see fs/exfat.h). Portable. */
#include "fs/exfat.h"
#include "kalloc.h"
#include "lib.h"

#define SECTOR 512u
#define EOC 0xFFFFFFFFu
#define T_BITMAP 0x81
#define T_UPCASE 0x82
#define T_LABEL 0x83
#define T_FILE 0x85
#define T_STREAM 0xC0
#define T_NAME 0xC1
#define ATTR_RO 0x01
#define ATTR_DIR 0x10
#define ATTR_ARCH 0x20
#define F_ALLOC 0x01
#define F_NOFAT 0x02
#define MAX_SET 19 /* file + stream + 17 name entries (255 characters) */
#define DIR_MAX (256u * 1024u * 1024u)
#define RUN_SECTORS 64u

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32; }
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void wr64(uint8_t *p, uint64_t v) { wr32(p, (uint32_t)v); wr32(p + 4, (uint32_t)(v >> 32)); }

static int dread(struct exfat *fs, uint64_t lba, uint32_t n, void *b) { return fs->dev.read(fs->dev.ctx, lba, n, b) ? FAT_E_IO : 0; }
static int dwrite(struct exfat *fs, uint64_t lba, uint32_t n, const void *b) { return fs->dev.write(fs->dev.ctx, lba, n, b) ? FAT_E_IO : 0; }

static uint32_t clus_bytes(const struct exfat *fs) { return SECTOR << fs->spc_shift; }
static uint64_t clus_lba(const struct exfat *fs, uint32_t c) { return fs->heap_off + ((uint64_t)(c - 2) << fs->spc_shift); }
static bool valid_clus(const struct exfat *fs, uint32_t c) { return c >= 2 && c < fs->clusters + 2; }

uint32_t exfat_boot_checksum(const uint8_t *s, uint32_t bps)
{
    uint32_t chk = 0;
    for (uint32_t i = 0; i < bps * 11; i++) {
        if (i == 106 || i == 107 || i == 112)
            continue;
        chk = ((chk & 1) ? 0x80000000u : 0) + (chk >> 1) + s[i];
    }
    return chk;
}

static uint16_t set_checksum(const uint8_t (*e)[32], int count)
{
    uint16_t chk = 0;
    for (int k = 0; k < count; k++)
        for (int i = 0; i < 32; i++) {
            if (k == 0 && (i == 2 || i == 3))
                continue;
            chk = (uint16_t)(((chk & 1) ? 0x8000 : 0) + (chk >> 1) + e[k][i]);
        }
    return chk;
}

static uint16_t upc(const struct exfat *fs, uint16_t c) { return fs->upcase ? fs->upcase[c] : (c >= 'a' && c <= 'z') ? (uint16_t)(c - 32) : c; }

uint16_t exfat_name_hash(const struct exfat *fs, const uint16_t *name, int n)
{
    uint16_t h = 0;
    for (int i = 0; i < n; i++) {
        uint16_t c = upc(fs, name[i]);
        h = (uint16_t)(((h & 1) ? 0x8000 : 0) + (h >> 1) + (c & 0xFF));
        h = (uint16_t)(((h & 1) ? 0x8000 : 0) + (h >> 1) + (c >> 8));
    }
    return h;
}

/* ---- FAT and bitmap --------------------------------------------------------------- */

static int cache_flush(struct exfat *fs)
{
    if (!fs->cache_valid || !fs->cache_dirty)
        return 0;
    if (dwrite(fs, fs->fat_off + fs->cache_sec, 1, fs->cache))
        return FAT_E_IO;
    fs->cache_dirty = false;
    return 0;
}

static int fat_get(struct exfat *fs, uint32_t c, uint32_t *v)
{
    if (!valid_clus(fs, c)) {
        *v = EOC;
        return 0;
    }
    uint32_t sec = c / 128;
    if (!fs->cache_valid || fs->cache_sec != sec) {
        int r = cache_flush(fs);
        if (r)
            return r;
        if (dread(fs, fs->fat_off + sec, 1, fs->cache)) {
            fs->cache_valid = false;
            return FAT_E_IO;
        }
        fs->cache_sec = sec;
        fs->cache_valid = true;
    }
    *v = rd32(fs->cache + (c % 128) * 4);
    return 0;
}

static int fat_set(struct exfat *fs, uint32_t c, uint32_t v)
{
    if (!valid_clus(fs, c))
        return FAT_E_IO;
    uint32_t dummy;
    int r = fat_get(fs, c, &dummy);
    if (r)
        return r;
    wr32(fs->cache + (c % 128) * 4, v);
    fs->cache_dirty = true;
    return 0;
}

static bool bm_get(const struct exfat *fs, uint32_t c) { return (fs->bitmap[(c - 2) / 8] >> ((c - 2) % 8)) & 1; }
static void bm_set(struct exfat *fs, uint32_t c, bool on)
{
    uint32_t i = c - 2;
    if (on)
        fs->bitmap[i / 8] |= (uint8_t)(1u << (i % 8));
    else
        fs->bitmap[i / 8] &= (uint8_t)~(1u << (i % 8));
    uint32_t sec = i / 8 / SECTOR;
    fs->bitmap_dirty[sec / 8] |= (uint8_t)(1u << (sec % 8));
}

static int alloc_cluster(struct exfat *fs, uint32_t *out)
{
    uint32_t start = valid_clus(fs, fs->next_free) ? fs->next_free : 2;
    for (uint32_t n = 0; n < fs->clusters; n++) {
        uint32_t c = 2 + (start - 2 + n) % fs->clusters;
        if (!bm_get(fs, c)) {
            bm_set(fs, c, true);
            fs->next_free = c + 1;
            fs->used++;
            *out = c;
            return 0;
        }
    }
    return FAT_E_FULL;
}

struct xstream {
    uint32_t first;
    uint64_t size; /* bytes (DataLength); for the root: unknown, 0 */
    bool nofat;
    bool root;
};

/* Next cluster of a stream; EOC at its end. */
static int next_clus(struct exfat *fs, const struct xstream *st, uint32_t c, uint32_t idx, uint32_t *out)
{
    if (st->nofat) {
        uint64_t n = (st->size + clus_bytes(fs) - 1) / clus_bytes(fs);
        *out = (uint64_t)idx + 1 < n ? c + 1 : EOC;
        return 0;
    }
    return fat_get(fs, c, out);
}

static int free_stream(struct exfat *fs, const struct xstream *st)
{
    if (!st->first)
        return 0;
    uint64_t n = (st->size + clus_bytes(fs) - 1) / clus_bytes(fs);
    uint32_t c = st->first;
    for (uint64_t i = 0; i < n && valid_clus(fs, c); i++) {
        uint32_t next;
        int r = next_clus(fs, st, c, (uint32_t)i, &next);
        if (r)
            return r;
        if (bm_get(fs, c)) {
            bm_set(fs, c, false);
            if (fs->used)
                fs->used--;
        }
        if (!st->nofat && (r = fat_set(fs, c, 0)))
            return r;
        c = next;
    }
    return 0;
}

/* ---- directory iteration --------------------------------------------------------- */

struct diter {
    struct exfat *fs;
    struct xstream st;
    uint32_t clus, cidx, sec, off;
    uint64_t lba;
    uint8_t buf[SECTOR];
    bool loaded;
    uint64_t pos, limit;
};

static void it_init(struct diter *it, struct exfat *fs, const struct xstream *st)
{
    memset(it, 0, sizeof *it);
    it->fs = fs;
    it->st = *st;
    it->clus = st->first;
    it->limit = st->root || !st->size ? DIR_MAX : st->size;
    if (it->limit > DIR_MAX)
        it->limit = DIR_MAX;
}

/* 0: *e points at the next entry; 1: end of the directory's space. */
static int it_next(struct diter *it, uint8_t **e, uint64_t *lba, uint32_t *off)
{
    struct exfat *fs = it->fs;
    if (it->pos >= it->limit || !valid_clus(fs, it->clus))
        return 1;
    if (!it->loaded) {
        it->lba = clus_lba(fs, it->clus) + it->sec;
        if (dread(fs, it->lba, 1, it->buf))
            return FAT_E_IO;
        it->loaded = true;
    }
    *e = it->buf + it->off;
    *lba = it->lba;
    *off = it->off;
    it->pos += 32;
    it->off += 32;
    if (it->off == SECTOR) {
        it->off = 0;
        it->loaded = false;
        if (++it->sec == (1u << fs->spc_shift)) {
            it->sec = 0;
            uint32_t next;
            int r = next_clus(fs, &it->st, it->clus, it->cidx, &next);
            if (r)
                return r;
            it->clus = next;
            it->cidx++;
        }
    }
    return 0;
}

static int put_slot(struct exfat *fs, uint64_t lba, uint32_t off, const uint8_t *e)
{
    uint8_t sec[SECTOR];
    if (dread(fs, lba, 1, sec))
        return FAT_E_IO;
    memcpy(sec + off, e, 32);
    return dwrite(fs, lba, 1, sec);
}

/* A located file entry set. */
struct xset {
    int count;
    uint64_t lba[MAX_SET];
    uint32_t off[MAX_SET];
    uint8_t raw[MAX_SET][32];
    uint8_t attr;
    struct xstream st;
    uint64_t valid;
    uint16_t name[256];
    int namelen;
};

/* Reads the set whose primary entry `first` was just returned by it. */
static int read_set(struct diter *it, const uint8_t *first, uint64_t lba, uint32_t off, struct xset *s)
{
    memset(s, 0, sizeof *s);
    int sc = first[1];
    if (sc < 2 || sc > MAX_SET - 1)
        return FAT_E_CORRUPT;
    s->count = sc + 1;
    memcpy(s->raw[0], first, 32);
    s->lba[0] = lba;
    s->off[0] = off;
    for (int i = 1; i < s->count; i++) {
        uint8_t *e;
        int r = it_next(it, &e, &s->lba[i], &s->off[i]);
        if (r < 0)
            return r;
        if (r)
            return FAT_E_CORRUPT;
        memcpy(s->raw[i], e, 32);
    }
    if (set_checksum((const uint8_t(*)[32])s->raw, s->count) != rd16(s->raw[0] + 2))
        return FAT_E_CORRUPT;
    const uint8_t *st = s->raw[1];
    if (st[0] != T_STREAM)
        return FAT_E_CORRUPT;
    s->attr = (uint8_t)rd16(s->raw[0] + 4);
    s->namelen = st[3];
    s->st.nofat = (st[1] & F_NOFAT) != 0;
    s->valid = rd64(st + 8);
    s->st.first = rd32(st + 20);
    s->st.size = rd64(st + 24);
    if (!(st[1] & F_ALLOC)) {
        s->st.first = 0;
        s->st.size = 0;
        s->valid = 0;
    }
    if (s->namelen < 1 || s->valid > s->st.size || (s->st.size && !valid_clus(it->fs, s->st.first)))
        return FAT_E_CORRUPT;
    int need = (s->namelen + 14) / 15, got = 0;
    for (int i = 2; i < s->count && got < need; i++) {
        if (s->raw[i][0] != T_NAME)
            return FAT_E_CORRUPT;
        for (int k = 0; k < 15 && got * 15 + k < s->namelen; k++)
            s->name[got * 15 + k] = rd16(s->raw[i] + 2 + 2 * k);
        got++;
    }
    if (got < need)
        return FAT_E_CORRUPT;
    return 0;
}

static bool name_match(const struct exfat *fs, const struct xset *s, const uint16_t *u, int n)
{
    if (s->namelen != n)
        return false;
    for (int i = 0; i < n; i++)
        if (upc(fs, s->name[i]) != upc(fs, u[i]))
            return false;
    return true;
}

/* Finds `name` (UTF-16) in a directory. */
static int find_in(struct exfat *fs, const struct xstream *dir, const uint16_t *u, int n, struct xset *out)
{
    struct diter it;
    it_init(&it, fs, dir);
    for (;;) {
        uint8_t *e;
        uint64_t lba;
        uint32_t off;
        int r = it_next(&it, &e, &lba, &off);
        if (r < 0)
            return r;
        if (r || e[0] == 0)
            return FAT_E_NOENT;
        if (e[0] != T_FILE)
            continue;
        uint8_t first[32];
        memcpy(first, e, 32);
        r = read_set(&it, first, lba, off, out);
        if (r == FAT_E_IO)
            return r;
        if (r)
            continue; /* a damaged set is skipped */
        if (name_match(fs, out, u, n))
            return 0;
    }
}

/* A directory with the entry set that describes it (none for the root). */
struct xdir {
    struct xstream st;
    bool has_set;
    struct xset set;
};

static int to_u16(const char *name, uint16_t *u)
{
    int n = fat_utf8_to_utf16(name, u, 255);
    return n > 0 ? n : -1;
}

static void root_dir(struct exfat *fs, struct xdir *d)
{
    memset(d, 0, sizeof *d);
    d->st.first = fs->root;
    d->st.root = true;
}

/* Resolves the parent directory of path; leaf receives the last name. */
static int resolve_parent(struct exfat *fs, const char *path, struct xdir *dir, char *leaf, size_t cap)
{
    root_dir(fs, dir);
    const char *p = path;
    while (*p == '/')
        p++;
    for (int depth = 0;; depth++) {
        if (depth > 64)
            return FAT_E_NAME;
        const char *slash = strchr(p, '/');
        size_t n = slash ? (size_t)(slash - p) : strlen(p);
        if (!n || n >= cap)
            return FAT_E_NAME;
        if (!slash || !slash[1]) {
            memcpy(leaf, p, n);
            leaf[n] = 0;
            return 0;
        }
        char comp[256 * 3 + 1];
        if (n >= sizeof comp)
            return FAT_E_NAME;
        memcpy(comp, p, n);
        comp[n] = 0;
        uint16_t u[256];
        int un = to_u16(comp, u);
        if (un < 0)
            return FAT_E_NAME;
        struct xset s;
        int r = find_in(fs, &dir->st, u, un, &s);
        if (r)
            return r;
        if (!(s.attr & ATTR_DIR))
            return FAT_E_EXIST;
        memset(dir, 0, sizeof *dir);
        dir->st = s.st;
        dir->has_set = true;
        dir->set = s;
        p = slash + 1;
    }
}

static int lookup(struct exfat *fs, const char *path, struct xdir *parent, struct xset *s)
{
    char leaf[256 * 3 + 1];
    int r = resolve_parent(fs, path, parent, leaf, sizeof leaf);
    if (r)
        return r;
    uint16_t u[256];
    int n = to_u16(leaf, u);
    if (n < 0)
        return FAT_E_NAME;
    return find_in(fs, &parent->st, u, n, s);
}

/* Rewrites an entry set after its fields changed (new checksum). */
static int write_set(struct exfat *fs, struct xset *s)
{
    wr16(s->raw[0] + 2, set_checksum((const uint8_t(*)[32])s->raw, s->count));
    for (int i = 0; i < s->count; i++) {
        /* entries sharing a sector are written in one read-modify-write each */
        int r = put_slot(fs, s->lba[i], s->off[i], s->raw[i]);
        if (r)
            return r;
    }
    return 0;
}

static void ts_now(const struct exfat *fs, uint32_t *ts)
{
    /* DOS date << 16 | DOS time, from fs->now (UTC) */
    int64_t t = fs->now > 315532800 ? fs->now : 1794009600; /* 2026-11-07 */
    int64_t days = t / 86400, secs = t % 86400;
    int64_t z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097, doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, y = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    int64_t d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
    if (y > 2107)
        y = 2107;
    uint32_t date = (uint32_t)(((y - 1980) << 9) | (m << 5) | d);
    uint32_t tm = (uint32_t)(((secs / 3600) << 11) | (((secs / 60) % 60) << 5) | ((secs % 60) / 2));
    *ts = date << 16 | tm;
}

/* Updates the stream fields of a directory's set (size, chain flag). */
static int update_dir_stream(struct exfat *fs, struct xdir *d)
{
    if (!d->has_set)
        return 0;
    uint8_t *st = d->set.raw[1];
    st[1] = (uint8_t)((st[1] & ~F_NOFAT) | F_ALLOC | (d->st.nofat ? F_NOFAT : 0));
    wr32(st + 20, d->st.first);
    wr64(st + 24, d->st.size);
    wr64(st + 8, d->st.size);
    return write_set(fs, &d->set);
}

static int zero_cluster(struct exfat *fs, uint32_t c)
{
    uint8_t z[SECTOR];
    memset(z, 0, sizeof z);
    for (uint32_t s = 0; s < (1u << fs->spc_shift); s++)
        if (dwrite(fs, clus_lba(fs, c) + s, 1, z))
            return FAT_E_IO;
    return 0;
}

/* Appends one zeroed cluster to a directory. */
static int extend_dir(struct exfat *fs, struct xdir *d)
{
    /* find the last cluster */
    uint32_t c = d->st.first, last = 0, n = 0;
    for (uint32_t guard = 0; valid_clus(fs, c) && guard < DIR_MAX / clus_bytes(fs); guard++, n++) {
        last = c;
        uint32_t next;
        int r = next_clus(fs, &d->st, c, n, &next);
        if (r)
            return r;
        c = next;
    }
    if (!last || (uint64_t)(n + 1) * clus_bytes(fs) > DIR_MAX)
        return FAT_E_FULL;
    uint32_t nc;
    int r = alloc_cluster(fs, &nc);
    if (r || (r = zero_cluster(fs, nc)))
        return r;
    if (d->st.nofat && nc != last + 1) {
        /* no longer contiguous: give the existing clusters a FAT chain */
        for (uint32_t i = 0; i + 1 < n; i++)
            if ((r = fat_set(fs, d->st.first + i, d->st.first + i + 1)))
                return r;
        d->st.nofat = false;
    }
    if (!d->st.nofat) {
        if ((r = fat_set(fs, last, nc)) || (r = fat_set(fs, nc, EOC)))
            return r;
    }
    d->st.size = (uint64_t)(n + 1) * clus_bytes(fs);
    if ((r = cache_flush(fs)))
        return r;
    return update_dir_stream(fs, d);
}

/* Finds `count` consecutive unused slots (extending the directory). */
static int free_slots(struct exfat *fs, struct xdir *d, int count, uint64_t *lbas, uint32_t *offs)
{
    for (int attempt = 0; attempt < 3; attempt++) {
        struct diter it;
        it_init(&it, fs, &d->st);
        int run = 0;
        for (;;) {
            uint8_t *e;
            uint64_t lba;
            uint32_t off;
            int r = it_next(&it, &e, &lba, &off);
            if (r < 0)
                return r;
            if (r)
                break;
            if (!(e[0] & 0x80)) {
                lbas[run] = lba;
                offs[run] = off;
                if (++run == count)
                    return 0;
            } else {
                run = 0;
            }
        }
        int r = extend_dir(fs, d);
        if (r)
            return r;
    }
    return FAT_E_FULL;
}

/* Builds and writes a new entry set in d. */
static int create_set(struct exfat *fs, struct xdir *d, const uint16_t *u, int n, uint8_t attr,
                      const struct xstream *st, uint64_t valid, const uint8_t *times /* 20 bytes or NULL */)
{
    struct xset s;
    memset(&s, 0, sizeof s);
    int nnames = (n + 14) / 15;
    s.count = 2 + nnames;
    int r = free_slots(fs, d, s.count, s.lba, s.off);
    if (r)
        return r;
    uint8_t *f = s.raw[0];
    f[0] = T_FILE;
    f[1] = (uint8_t)(s.count - 1);
    wr16(f + 4, attr);
    if (times) {
        memcpy(f + 8, times, 20);
    } else {
        uint32_t ts;
        ts_now(fs, &ts);
        wr32(f + 8, ts);
        wr32(f + 12, ts);
        wr32(f + 16, ts);
        f[22] = f[23] = f[24] = 0x80; /* UTC */
    }
    uint8_t *x = s.raw[1];
    x[0] = T_STREAM;
    x[1] = (uint8_t)(F_ALLOC | (st->nofat ? F_NOFAT : 0));
    x[3] = (uint8_t)n;
    wr16(x + 4, exfat_name_hash(fs, u, n));
    wr64(x + 8, valid);
    wr32(x + 20, st->first);
    wr64(x + 24, st->size);
    for (int i = 0; i < nnames; i++) {
        uint8_t *m = s.raw[2 + i];
        m[0] = T_NAME;
        for (int k = 0; k < 15; k++) {
            int at = i * 15 + k;
            wr16(m + 2 + 2 * k, at < n ? u[at] : 0);
        }
    }
    return write_set(fs, &s);
}

static int delete_set(struct exfat *fs, struct xset *s)
{
    for (int i = 0; i < s->count; i++)
        s->raw[i][0] &= 0x7F;
    for (int i = 0; i < s->count; i++) {
        int r = put_slot(fs, s->lba[i], s->off[i], s->raw[i]);
        if (r)
            return r;
    }
    return 0;
}

/* ---- mount --------------------------------------------------------------------------- */

static int load_stream(struct exfat *fs, const struct xstream *st, uint8_t *dst, uint64_t len)
{
    uint32_t cb = clus_bytes(fs);
    uint64_t done = 0;
    uint32_t c = st->first, idx = 0;
    uint8_t sec[SECTOR];
    while (done < len) {
        if (!valid_clus(fs, c) || idx > fs->clusters)
            return FAT_E_CORRUPT;
        uint32_t start = c, n = 1, next;
        int r = next_clus(fs, st, c, idx, &next);
        if (r)
            return r;
        while (next == c + 1 && (uint64_t)(n + 1) * cb <= len - done && (n << fs->spc_shift) < RUN_SECTORS) {
            c = next;
            idx++;
            n++;
            if ((r = next_clus(fs, st, c, idx, &next)))
                return r;
        }
        uint64_t want = len - done < (uint64_t)n * cb ? len - done : (uint64_t)n * cb;
        uint32_t full = (uint32_t)(want / SECTOR);
        if (full && dread(fs, clus_lba(fs, start), full, dst + done))
            return FAT_E_IO;
        if (want % SECTOR) {
            if (dread(fs, clus_lba(fs, start) + full, 1, sec))
                return FAT_E_IO;
            memcpy(dst + done + (uint64_t)full * SECTOR, sec, (size_t)(want % SECTOR));
        }
        done += want;
        c = next;
        idx++;
    }
    return 0;
}

static uint32_t table_checksum(const uint8_t *t, uint64_t n)
{
    uint32_t chk = 0;
    for (uint64_t i = 0; i < n; i++)
        chk = ((chk & 1) ? 0x80000000u : 0) + (chk >> 1) + t[i];
    return chk;
}

int exfat_mount(struct exfat *fs, const struct fat_dev *d)
{
    memset(fs, 0, sizeof *fs);
    fs->dev = *d;
    uint8_t *boot = kmalloc(12 * SECTOR);
    if (!boot)
        return FAT_E_IO;
    int r = dread(fs, 0, 12, boot);
    if (r) {
        kfree(boot);
        return r;
    }
    const uint8_t *s = boot;
    bool ok = !memcmp(s + 3, "EXFAT   ", 8) && s[510] == 0x55 && s[511] == 0xAA && s[108] == 9 && s[109] <= 16 &&
              s[110] == 1 && rd16(s + 104) >> 8 == 1;
    for (int i = 11; ok && i < 64; i++)
        ok = s[i] == 0;
    if (ok) {
        uint32_t chk = exfat_boot_checksum(boot, SECTOR);
        for (int i = 0; ok && i < 128; i++)
            ok = rd32(boot + 11 * SECTOR + 4 * i) == chk;
    }
    if (!ok) {
        kfree(boot);
        return FAT_E_NOFS;
    }
    uint64_t vol = rd64(s + 72);
    fs->spc_shift = s[109];
    fs->fat_off = rd32(s + 80);
    fs->fat_len = rd32(s + 84);
    fs->heap_off = rd32(s + 88);
    fs->clusters = rd32(s + 92);
    fs->root = rd32(s + 96);
    fs->volume_serial = rd32(s + 100);
    kfree(boot);
    if (vol > d->sectors || fs->fat_off < 24 || (uint64_t)fs->fat_off + fs->fat_len > fs->heap_off ||
        fs->heap_off >= vol || fs->clusters == 0 || fs->clusters > 0xFFFFFFF5u ||
        fs->heap_off + ((uint64_t)fs->clusters << fs->spc_shift) > vol ||
        (uint64_t)fs->fat_len * 128 < (uint64_t)fs->clusters + 2 || !valid_clus(fs, fs->root) ||
        (SECTOR << fs->spc_shift) > 32u * 1024 * 1024)
        return FAT_E_NOFS;
    /* The root directory: bitmap, up-case table, label. */
    struct xstream root = { fs->root, 0, false, true };
    struct diter it;
    it_init(&it, fs, &root);
    bool have_bitmap = false;
    struct xstream up = { 0, 0, false, false };
    uint32_t up_chk = 0;
    for (int n = 0; n < 4096; n++) {
        uint8_t *e;
        uint64_t lba;
        uint32_t off;
        r = it_next(&it, &e, &lba, &off);
        if (r < 0)
            return r;
        if (r || e[0] == 0)
            break;
        if (e[0] == T_BITMAP && !(e[1] & 1) && !have_bitmap) {
            fs->bitmap_cluster = rd32(e + 20);
            fs->bitmap_bytes = rd64(e + 24);
            have_bitmap = true;
        } else if (e[0] == T_UPCASE && !up.first) {
            up_chk = rd32(e + 4);
            up.first = rd32(e + 20);
            up.size = rd64(e + 24);
        } else if (e[0] == T_LABEL) {
            uint16_t u[11];
            int cnt = e[1] > 11 ? 11 : e[1];
            for (int i = 0; i < cnt; i++)
                u[i] = rd16(e + 2 + 2 * i);
            if (!fat_utf16_to_utf8(u, cnt, fs->label, sizeof fs->label))
                fs->label[0] = 0;
        }
    }
    if (!have_bitmap || fs->bitmap_bytes < (fs->clusters + 7) / 8 || fs->bitmap_bytes > 512u * 1024 * 1024 ||
        !valid_clus(fs, fs->bitmap_cluster))
        return FAT_E_NOFS;
    uint64_t bmbytes = (fs->clusters + 7) / 8;
    uint64_t bmsecs = (bmbytes + SECTOR - 1) / SECTOR;
    if (bmbytes > 32u * 1024 * 1024) /* 256 Mi clusters: more than Aurora caches */
        return FAT_E_NOFS;
    fs->bitmap = kzalloc((size_t)(bmsecs * SECTOR));
    fs->bitmap_dirty = kzalloc((size_t)((bmsecs + 7) / 8));
    fs->upcase = kmalloc(65536 * sizeof(uint16_t));
    if (!fs->bitmap || !fs->bitmap_dirty || !fs->upcase) {
        exfat_unmount(fs);
        return FAT_E_IO;
    }
    struct xstream bms = { fs->bitmap_cluster, bmbytes, false, false };
    if ((r = load_stream(fs, &bms, fs->bitmap, bmbytes))) {
        exfat_unmount(fs);
        return r == FAT_E_CORRUPT ? FAT_E_NOFS : r;
    }
    for (uint32_t i = 0; i < 65536; i++)
        fs->upcase[i] = (uint16_t)i;
    if (up.first && up.size >= 2 && up.size <= 2 * 65536 * 2 && valid_clus(fs, up.first)) {
        uint8_t *t = kmalloc((size_t)up.size);
        if (!t) {
            exfat_unmount(fs);
            return FAT_E_IO;
        }
        r = load_stream(fs, &up, t, up.size);
        if (r == 0 && table_checksum(t, up.size) == up_chk) {
            uint32_t idx = 0;
            for (uint64_t i = 0; i + 1 < up.size && idx < 65536; i += 2) {
                uint16_t v = rd16(t + i);
                if (v == 0xFFFF && i + 3 < up.size) {
                    idx += rd16(t + i + 2);
                    i += 2;
                } else {
                    fs->upcase[idx++] = v;
                }
            }
        } else {
            /* unusable table: ASCII folding only */
            for (uint32_t i = 'a'; i <= 'z'; i++)
                fs->upcase[i] = (uint16_t)(i - 32);
        }
        kfree(t);
        if (r == FAT_E_IO) {
            exfat_unmount(fs);
            return r;
        }
    } else {
        for (uint32_t i = 'a'; i <= 'z'; i++)
            fs->upcase[i] = (uint16_t)(i - 32);
    }
    for (uint32_t c = 2; c < fs->clusters + 2; c++)
        fs->used += bm_get(fs, c);
    fs->next_free = 2;
    return 0;
}

void exfat_unmount(struct exfat *fs)
{
    if (fs->bitmap)
        kfree(fs->bitmap);
    if (fs->bitmap_dirty)
        kfree(fs->bitmap_dirty);
    if (fs->upcase)
        kfree(fs->upcase);
    fs->bitmap = fs->bitmap_dirty = NULL;
    fs->upcase = NULL;
}

/* Writes dirty bitmap sectors back (the bitmap's clusters, in order). */
static int flush_bitmap(struct exfat *fs)
{
    uint64_t bmbytes = (fs->clusters + 7) / 8;
    uint64_t bmsecs = (bmbytes + SECTOR - 1) / SECTOR;
    uint32_t spc = 1u << fs->spc_shift;
    uint32_t c = fs->bitmap_cluster;
    struct xstream bms = { fs->bitmap_cluster, bmbytes, false, false };
    for (uint64_t sec = 0; sec < bmsecs; sec++) {
        if (sec && sec % spc == 0) {
            uint32_t next;
            int r = next_clus(fs, &bms, c, (uint32_t)(sec / spc - 1), &next);
            if (r)
                return r;
            c = next;
        }
        if (!(fs->bitmap_dirty[sec / 8] & (1u << (sec % 8))))
            continue;
        if (!valid_clus(fs, c))
            return FAT_E_CORRUPT;
        if (dwrite(fs, clus_lba(fs, c) + sec % spc, 1, fs->bitmap + sec * SECTOR))
            return FAT_E_IO;
        fs->bitmap_dirty[sec / 8] &= (uint8_t)~(1u << (sec % 8));
    }
    return 0;
}

int exfat_sync(struct exfat *fs)
{
    int r = cache_flush(fs);
    if (!r)
        r = flush_bitmap(fs);
    if (!r && fs->dev.flush && fs->dev.flush(fs->dev.ctx))
        r = FAT_E_IO;
    return r;
}

/* ---- files ------------------------------------------------------------------------- */

static int64_t unix_of(uint32_t ts) { return fat_unix_time((uint16_t)(ts >> 16), (uint16_t)ts); }

static void dirent_of(const struct xset *s, struct fat32_dirent *d)
{
    memset(d, 0, sizeof *d);
    if (!fat_utf16_to_utf8(s->name, s->namelen, d->name, sizeof d->name))
        str_copy(d->name, "?", sizeof d->name);
    d->is_dir = (s->attr & ATTR_DIR) != 0;
    d->size = d->is_dir ? 0 : (s->st.size > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)s->st.size);
    d->attr = s->attr;
    d->mtime = unix_of(rd32(s->raw[0] + 12));
}

static int dir_stream(struct exfat *fs, const char *dir, struct xstream *st)
{
    const char *p = dir;
    while (*p == '/')
        p++;
    if (!*p) {
        *st = (struct xstream){ fs->root, 0, false, true };
        return 0;
    }
    struct xdir parent;
    struct xset s;
    int r = lookup(fs, dir, &parent, &s);
    if (r)
        return r;
    if (!(s.attr & ATTR_DIR))
        return FAT_E_EXIST;
    *st = s.st;
    return 0;
}

int exfat_list(struct exfat *fs, const char *dir, fat32_list_ex_fn cb, void *arg)
{
    struct xstream st;
    int r = dir_stream(fs, dir, &st);
    if (r)
        return r;
    struct diter it;
    it_init(&it, fs, &st);
    struct xset *s = kmalloc(sizeof *s);
    struct fat32_dirent *d = kmalloc(sizeof *d);
    if (!s || !d) {
        if (s) kfree(s);
        if (d) kfree(d);
        return FAT_E_IO;
    }
    for (;;) {
        uint8_t *e;
        uint64_t lba;
        uint32_t off;
        r = it_next(&it, &e, &lba, &off);
        if (r < 0)
            break;
        if (r || e[0] == 0) {
            r = 0;
            break;
        }
        if (e[0] != T_FILE)
            continue;
        uint8_t first[32];
        memcpy(first, e, 32);
        r = read_set(&it, first, lba, off, s);
        if (r == FAT_E_IO)
            break;
        if (r) {
            r = 0;
            continue;
        }
        dirent_of(s, d);
        r = cb(arg, d);
        if (r)
            break;
    }
    kfree(s);
    kfree(d);
    return r;
}

int exfat_stat(struct exfat *fs, const char *path, struct fat32_dirent *out)
{
    const char *p = path;
    while (*p == '/')
        p++;
    if (!*p) {
        memset(out, 0, sizeof *out);
        out->is_dir = true;
        return 0;
    }
    struct xdir parent;
    struct xset s;
    int r = lookup(fs, path, &parent, &s);
    if (r)
        return r;
    dirent_of(&s, out);
    return 0;
}

int exfat_read_file(struct exfat *fs, const char *path, void *buf, uint32_t cap, uint32_t *len)
{
    struct xdir parent;
    struct xset s;
    int r = lookup(fs, path, &parent, &s);
    if (r)
        return r;
    if (s.attr & ATTR_DIR)
        return FAT_E_EXIST;
    if (s.st.size > cap)
        return FAT_E_TOOBIG;
    if ((r = load_stream(fs, &s.st, buf, s.valid)))
        return r == FAT_E_CORRUPT ? FAT_E_IO : r;
    memset((uint8_t *)buf + s.valid, 0, (size_t)(s.st.size - s.valid));
    *len = (uint32_t)s.st.size;
    return 0;
}

/* Allocates a FAT chain for len bytes and writes the data. */
static int write_chain(struct exfat *fs, const uint8_t *src, uint32_t len, uint32_t *first)
{
    uint32_t cb = clus_bytes(fs), spc = 1u << fs->spc_shift;
    uint32_t prev = 0;
    *first = 0;
    uint8_t sec[SECTOR];
    for (uint32_t done = 0; done < len; done += cb) {
        uint32_t c;
        int r = alloc_cluster(fs, &c);
        if (!r && prev)
            r = fat_set(fs, prev, c);
        if (!r)
            r = fat_set(fs, c, EOC);
        if (r) {
            if (*first) {
                struct xstream st = { *first, done, false, false };
                free_stream(fs, &st);
            }
            *first = 0;
            return r;
        }
        if (!*first)
            *first = c;
        prev = c;
        uint32_t chunk = len - done < cb ? len - done : cb;
        uint32_t full = chunk / SECTOR;
        for (uint32_t s = 0; s < full;) {
            uint32_t n = full - s < RUN_SECTORS ? full - s : RUN_SECTORS;
            if (dwrite(fs, clus_lba(fs, c) + s, n, src + done + s * SECTOR))
                return FAT_E_IO;
            s += n;
        }
        for (uint32_t s = full; s < spc; s++) {
            memset(sec, 0, sizeof sec);
            uint32_t at = s * SECTOR;
            if (at < chunk)
                memcpy(sec, src + done + at, chunk - at);
            if (dwrite(fs, clus_lba(fs, c) + s, 1, sec))
                return FAT_E_IO;
            if (at >= chunk)
                break; /* the rest of the cluster beyond ValidDataLength is never read */
        }
    }
    return 0;
}

static int barrier(struct exfat *fs)
{
    int r = cache_flush(fs);
    if (!r)
        r = flush_bitmap(fs);
    if (!r && fs->dev.flush && fs->dev.flush(fs->dev.ctx))
        r = FAT_E_IO;
    return r;
}

int exfat_write_file(struct exfat *fs, const char *path, const void *data, uint32_t len)
{
    struct xdir parent;
    char leaf[256 * 3 + 1];
    int r = resolve_parent(fs, path, &parent, leaf, sizeof leaf);
    if (r)
        return r;
    if (!fat32_name_ok(leaf))
        return FAT_E_NAME;
    uint16_t u[256];
    int n = to_u16(leaf, u);
    if (n < 0)
        return FAT_E_NAME;
    struct xset *old = kmalloc(sizeof *old);
    if (!old)
        return FAT_E_IO;
    r = find_in(fs, &parent.st, u, n, old);
    if (r && r != FAT_E_NOENT) {
        kfree(old);
        return r;
    }
    bool exists = r == 0;
    if (exists && (old->attr & ATTR_DIR)) {
        kfree(old);
        return FAT_E_EXIST;
    }
    if (exists && (old->attr & ATTR_RO)) {
        kfree(old);
        return FAT_E_ROFILE;
    }
    uint32_t first = 0;
    r = write_chain(fs, data, len, &first);
    /* the data and its allocation are on the disk before an entry names it */
    if (!r)
        r = barrier(fs);
    if (!r) {
        struct xstream st = { first, len, false, false };
        if (exists) {
            struct xstream oldst = old->st;
            uint8_t *x = old->raw[1];
            x[1] = F_ALLOC;
            wr32(x + 20, first);
            wr64(x + 24, len);
            wr64(x + 8, len);
            uint32_t ts;
            ts_now(fs, &ts);
            wr32(old->raw[0] + 12, ts);
            wr32(old->raw[0] + 16, ts);
            old->raw[0][23] = 0x80;
            wr16(old->raw[0] + 4, (uint16_t)(old->attr | ATTR_ARCH));
            r = write_set(fs, old);
            if (!r)
                r = free_stream(fs, &oldst);
        } else {
            r = create_set(fs, &parent, u, n, ATTR_ARCH, &st, len, NULL);
        }
    }
    kfree(old);
    if (!r)
        r = barrier(fs);
    return r;
}

int exfat_mkdir(struct exfat *fs, const char *path)
{
    struct xdir parent;
    char leaf[256 * 3 + 1];
    int r = resolve_parent(fs, path, &parent, leaf, sizeof leaf);
    if (r)
        return r;
    if (!fat32_name_ok(leaf))
        return FAT_E_NAME;
    uint16_t u[256];
    int n = to_u16(leaf, u);
    if (n < 0)
        return FAT_E_NAME;
    struct xset s;
    r = find_in(fs, &parent.st, u, n, &s);
    if (r == 0)
        return FAT_E_EXIST;
    if (r != FAT_E_NOENT)
        return r;
    uint32_t c;
    if ((r = alloc_cluster(fs, &c)) || (r = zero_cluster(fs, c)) || (r = fat_set(fs, c, EOC)) || (r = barrier(fs)))
        return r;
    struct xstream st = { c, clus_bytes(fs), false, false };
    r = create_set(fs, &parent, u, n, ATTR_DIR, &st, st.size, NULL);
    return r ? r : barrier(fs);
}

int exfat_remove(struct exfat *fs, const char *path)
{
    struct xdir parent;
    struct xset s;
    int r = lookup(fs, path, &parent, &s);
    if (r)
        return r;
    if (s.attr & ATTR_DIR) {
        struct diter it;
        it_init(&it, fs, &s.st);
        for (;;) {
            uint8_t *e;
            uint64_t lba;
            uint32_t off;
            int q = it_next(&it, &e, &lba, &off);
            if (q < 0)
                return q;
            if (q || e[0] == 0)
                break;
            if (e[0] == T_FILE)
                return FAT_E_NOTEMPTY;
        }
    }
    if ((r = delete_set(fs, &s)) || (r = free_stream(fs, &s.st)))
        return r;
    return barrier(fs);
}

int exfat_rename(struct exfat *fs, const char *from, const char *to)
{
    struct xdir sparent, tparent;
    struct xset *s = kmalloc(sizeof *s);
    if (!s)
        return FAT_E_IO;
    int r = lookup(fs, from, &sparent, s);
    char leaf[256 * 3 + 1];
    uint16_t u[256];
    int n = -1;
    if (!r)
        r = resolve_parent(fs, to, &tparent, leaf, sizeof leaf);
    if (!r && !fat32_name_ok(leaf))
        r = FAT_E_NAME;
    if (!r && (n = to_u16(leaf, u)) < 0)
        r = FAT_E_NAME;
    if (!r) {
        struct xset *t = kmalloc(sizeof *t);
        if (!t) {
            r = FAT_E_IO;
        } else {
            int q = find_in(fs, &tparent.st, u, n, t);
            if (q == 0 && (t->lba[0] != s->lba[0] || t->off[0] != s->off[0]))
                r = FAT_E_EXIST;
            else if (q && q != FAT_E_NOENT)
                r = q;
            kfree(t);
        }
    }
    if (!r && (s->attr & ATTR_DIR)) {
        /* not into itself: tparent's chain of sets must not contain s */
        if (tparent.has_set && tparent.st.first == s->st.first)
            r = FAT_E_NAME;
        /* deeper descendants: resolve each prefix of `to` */
        char pref[1024];
        size_t tl = strlen(to);
        for (size_t i = 1; !r && i < tl && i < sizeof pref; i++)
            if (to[i] == '/') {
                memcpy(pref, to, i);
                pref[i] = 0;
                struct xdir pp;
                struct xset q;
                if (lookup(fs, pref, &pp, &q) == 0 && q.st.first == s->st.first)
                    r = FAT_E_NAME;
            }
    }
    if (!r) {
        uint8_t times[20];
        memcpy(times, s->raw[0] + 8, 20);
        r = create_set(fs, &tparent, u, n, s->attr, &s->st, s->valid, times);
        /* the old set's sectors may have been rewritten: entries never
         * move, so its positions are still right; reload their bytes */
        if (!r) {
            uint8_t sec[SECTOR];
            for (int i = 0; !r && i < s->count; i++) {
                if (dread(fs, s->lba[i], 1, sec))
                    r = FAT_E_IO;
                else
                    memcpy(s->raw[i], sec + s->off[i], 32);
            }
        }
        if (!r)
            r = delete_set(fs, s);
        if (!r)
            r = barrier(fs);
    }
    kfree(s);
    return r;
}

/* ---- format --------------------------------------------------------------------------- */

int exfat_format(struct fat_dev *d, const char *label, uint32_t serial)
{
    uint64_t total = d->sectors;
    if (total < 4096 || total > 0xFFFFFFFFull)
        return FAT_E_SMALL;
    uint32_t spc_shift = total * SECTOR <= 256ull * 1024 * 1024 ? 3 : 6;
    uint32_t spc = 1u << spc_shift;
    uint32_t fat_off = 128, fat_len = 0, heap_off = 0, clusters = 0;
    for (int it = 0; it < 8; it++) {
        heap_off = (fat_off + fat_len + spc - 1) / spc * spc;
        clusters = (uint32_t)((total - heap_off) / spc);
        uint32_t need = (uint32_t)(((uint64_t)clusters + 2) * 4 + SECTOR - 1) / SECTOR;
        if (need <= fat_len)
            break;
        fat_len = need;
    }
    heap_off = (fat_off + fat_len + spc - 1) / spc * spc;
    clusters = (uint32_t)((total - heap_off) / spc);
    if (clusters < 16)
        return FAT_E_SMALL;
    uint32_t cb = SECTOR * spc;
    uint32_t bm_bytes = (clusters + 7) / 8, bm_clus = (bm_bytes + cb - 1) / cb;
    /* up-case table: identity except a-z (compressed form) */
    uint8_t up[60];
    int k = 0;
    wr16(up + k, 0xFFFF); k += 2;
    wr16(up + k, 'a'); k += 2;
    for (int c = 'A'; c <= 'Z'; c++) {
        wr16(up + k, (uint16_t)c);
        k += 2;
    }
    wr16(up + k, 0xFFFF); k += 2;
    wr16(up + k, (uint16_t)(65536 - 'z' - 1)); k += 2;
    uint32_t up_clus_n = 1;
    uint32_t c_bm = 2, c_up = 2 + bm_clus, c_root = c_up + up_clus_n;
    uint32_t used = c_root + 1 - 2;
    uint8_t *sec = kzalloc(12 * SECTOR);
    if (!sec)
        return FAT_E_IO;
    uint8_t *b = sec;
    b[0] = 0xEB; b[1] = 0x76; b[2] = 0x90;
    memcpy(b + 3, "EXFAT   ", 8);
    wr64(b + 72, total);
    wr32(b + 80, fat_off);
    wr32(b + 84, fat_len);
    wr32(b + 88, heap_off);
    wr32(b + 92, clusters);
    wr32(b + 96, c_root);
    wr32(b + 100, serial);
    wr16(b + 104, 0x0100);
    b[108] = 9;
    b[109] = (uint8_t)spc_shift;
    b[110] = 1;
    b[111] = 0x80;
    b[112] = 0xFF;
    b[510] = 0x55;
    b[511] = 0xAA;
    for (int i = 1; i <= 8; i++)
        wr32(sec + i * SECTOR + SECTOR - 4, 0xAA550000u);
    uint32_t chk = exfat_boot_checksum(sec, SECTOR);
    for (int i = 0; i < 128; i++)
        wr32(sec + 11 * SECTOR + 4 * i, chk);
    int r = dwrite(&(struct exfat){ .dev = *d }, 0, 12, sec);
    if (!r)
        r = dwrite(&(struct exfat){ .dev = *d }, 12, 12, sec);
    kfree(sec);
    if (r)
        return r;
    struct exfat fs;
    memset(&fs, 0, sizeof fs);
    fs.dev = *d;
    fs.spc_shift = spc_shift;
    fs.fat_off = fat_off;
    fs.fat_len = fat_len;
    fs.heap_off = heap_off;
    fs.clusters = clusters;
    uint8_t z[SECTOR];
    memset(z, 0, sizeof z);
    for (uint32_t i = 0; i < fat_len; i++)
        if ((r = dwrite(&fs, fat_off + i, 1, z)))
            return r;
    if ((r = fat_set(&fs, 0 + 2, 0)) != 0) /* prime the cache */
        return r;
    wr32(fs.cache, 0xFFFFFFF8u);
    wr32(fs.cache + 4, 0xFFFFFFFFu);
    fs.cache_dirty = true;
    for (uint32_t i = 0; i < bm_clus; i++)
        fat_set(&fs, c_bm + i, i + 1 < bm_clus ? c_bm + i + 1 : EOC);
    fat_set(&fs, c_up, EOC);
    fat_set(&fs, c_root, EOC);
    if ((r = cache_flush(&fs)))
        return r;
    /* bitmap */
    uint8_t *bm = kzalloc((size_t)bm_clus * cb);
    if (!bm)
        return FAT_E_IO;
    for (uint32_t i = 0; i < used; i++)
        bm[i / 8] |= (uint8_t)(1u << (i % 8));
    for (uint32_t i = 0; i < bm_clus * spc && !r; i++)
        r = dwrite(&fs, clus_lba(&fs, c_bm) + i, 1, bm + (size_t)i * SECTOR);
    kfree(bm);
    if (r)
        return r;
    /* up-case table cluster, root directory cluster */
    uint8_t u[SECTOR];
    for (uint32_t i = 0; i < spc && !r; i++) {
        memset(u, 0, sizeof u);
        if (i == 0)
            memcpy(u, up, (size_t)k);
        r = dwrite(&fs, clus_lba(&fs, c_up) + i, 1, u);
    }
    for (uint32_t i = 0; i < spc && !r; i++)
        r = dwrite(&fs, clus_lba(&fs, c_root) + i, 1, z);
    if (r)
        return r;
    uint8_t root[SECTOR];
    memset(root, 0, sizeof root);
    uint8_t *e = root;
    e[0] = T_LABEL;
    int ln = 0;
    for (; label && label[ln] && ln < 11; ln++)
        wr16(e + 2 + 2 * ln, (uint8_t)label[ln]);
    e[1] = (uint8_t)ln;
    if (!ln)
        e[0] = 0x03; /* label entry present but unused */
    e = root + 32;
    e[0] = T_BITMAP;
    wr32(e + 20, c_bm);
    wr64(e + 24, bm_bytes);
    e = root + 64;
    e[0] = T_UPCASE;
    wr32(e + 4, table_checksum(up, (uint64_t)k));
    wr32(e + 20, c_up);
    wr64(e + 24, (uint64_t)k);
    r = dwrite(&fs, clus_lba(&fs, c_root), 1, root);
    if (!r && d->flush && d->flush(d->ctx))
        r = FAT_E_IO;
    return r;
}
