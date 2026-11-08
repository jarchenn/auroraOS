/* FAT32 formatting, directories and files (see fs/fat32.h). Portable.
 * 1.7: long names are UTF-16 on disk and UTF-8 in the API; directories can
 * be removed and entries renamed or moved; timestamps come from fs->now;
 * data moves in runs of consecutive clusters; everything read from the
 * volume is treated as untrusted (tests/host/test_media_fuzz.c). */
#include "fs/fat32.h"
#include "lib.h"

#define EOC 0x0FFFFFFFu
#define ATTR_RO 0x01
#define ATTR_HIDDEN 0x02
#define ATTR_SYS 0x04
#define ATTR_VOL 0x08
#define ATTR_DIR 0x10
#define ATTR_ARCH 0x20
#define ATTR_LFN 0x0F
#define FIXED_DATE ((uint16_t)(((2026 - 1980) << 9) | (11 << 5) | 7)) /* 2026-11-07 */
#define RUN_SECTORS 64u      /* sectors per device request (32 KiB) */
#define DIR_MAX_BYTES (2u * 1024u * 1024u) /* 65536 entries (the FAT limit) */

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

static int dread(const struct fat_dev *d, uint64_t lba, uint32_t n, void *b) { return d->read(d->ctx, lba, n, b) ? FAT_E_IO : 0; }
static int dwrite(const struct fat_dev *d, uint64_t lba, uint32_t n, const void *b) { return d->write(d->ctx, lba, n, b) ? FAT_E_IO : 0; }

/* ---- UTF-8 / UTF-16 ------------------------------------------------------------- */

/* UTF-8 -> UTF-16; returns the number of units or -1 (invalid, too long). */
int fat_utf8_to_utf16(const char *s, uint16_t *out, int cap)
{
    int n = 0;
    const uint8_t *p = (const uint8_t *)s;
    while (*p) {
        uint32_t cp;
        int extra;
        if (*p < 0x80) {
            cp = *p;
            extra = 0;
        } else if ((*p & 0xE0) == 0xC0) {
            cp = *p & 0x1F;
            extra = 1;
        } else if ((*p & 0xF0) == 0xE0) {
            cp = *p & 0x0F;
            extra = 2;
        } else if ((*p & 0xF8) == 0xF0) {
            cp = *p & 0x07;
            extra = 3;
        } else {
            return -1;
        }
        p++;
        for (int i = 0; i < extra; i++, p++) {
            if ((*p & 0xC0) != 0x80)
                return -1;
            cp = cp << 6 | (*p & 0x3F);
        }
        if ((extra == 1 && cp < 0x80) || (extra == 2 && cp < 0x800) || (extra == 3 && cp < 0x10000) ||
            cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
            return -1; /* overlong, out of range or a surrogate */
        if (cp >= 0x10000) {
            if (n + 2 > cap)
                return -1;
            cp -= 0x10000;
            out[n++] = (uint16_t)(0xD800 | (cp >> 10));
            out[n++] = (uint16_t)(0xDC00 | (cp & 0x3FF));
        } else {
            if (n + 1 > cap)
                return -1;
            out[n++] = (uint16_t)cp;
        }
    }
    return n;
}

/* UTF-16 -> UTF-8 (NUL-terminated); unpaired surrogates become '?'.
 * Returns false when it does not fit. */
bool fat_utf16_to_utf8(const uint16_t *u, int n, char *out, size_t cap)
{
    size_t k = 0;
    for (int i = 0; i < n; i++) {
        uint32_t cp = u[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < n && u[i + 1] >= 0xDC00 && u[i + 1] <= 0xDFFF) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (u[i + 1] - 0xDC00);
            i++;
        } else if (cp >= 0xD800 && cp <= 0xDFFF) {
            cp = '?';
        }
        uint8_t b[4];
        int m;
        if (cp < 0x80) {
            b[0] = (uint8_t)cp;
            m = 1;
        } else if (cp < 0x800) {
            b[0] = (uint8_t)(0xC0 | cp >> 6);
            b[1] = (uint8_t)(0x80 | (cp & 0x3F));
            m = 2;
        } else if (cp < 0x10000) {
            b[0] = (uint8_t)(0xE0 | cp >> 12);
            b[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
            b[2] = (uint8_t)(0x80 | (cp & 0x3F));
            m = 3;
        } else {
            b[0] = (uint8_t)(0xF0 | cp >> 18);
            b[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
            b[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
            b[3] = (uint8_t)(0x80 | (cp & 0x3F));
            m = 4;
        }
        if (k + (size_t)m + 1 > cap)
            return false;
        memcpy(out + k, b, (size_t)m);
        k += (size_t)m;
    }
    if (k + 1 > cap)
        return false;
    out[k] = 0;
    return true;
}

/* ---- time ------------------------------------------------------------------------- */

static void dos_time(int64_t t, uint16_t *date, uint16_t *time)
{
    if (t <= 315532800) { /* before 1980 (or unset): the fixed build date */
        *date = FIXED_DATE;
        *time = 0;
        return;
    }
    int64_t days = t / 86400, secs = t % 86400;
    /* civil from days (Howard Hinnant's algorithm) */
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int64_t d = doy - (153 * mp + 2) / 5 + 1;
    int64_t m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
    if (y > 2107)
        y = 2107;
    *date = (uint16_t)(((y - 1980) << 9) | (m << 5) | d);
    *time = (uint16_t)(((secs / 3600) << 11) | (((secs / 60) % 60) << 5) | ((secs % 60) / 2));
}

int64_t fat_unix_time(uint16_t date, uint16_t time)
{
    int64_t y = 1980 + (date >> 9), m = (date >> 5) & 15, d = date & 31;
    if (m < 1 || m > 12 || d < 1)
        return 0;
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = era * 146097 + doe - 719468;
    return days * 86400 + (time >> 11) * 3600 + ((time >> 5) & 63) * 60 + (time & 31) * 2;
}

/* ---- format ------------------------------------------------------------------- */

int fat32_format(struct fat_dev *d, const char *label, uint32_t volume_id, uint32_t hidden)
{
    uint64_t total = d->sectors;
    if (total > 0xFFFFFFFFull)
        total = 0xFFFFFFFFull;
    uint32_t spc = total <= 532480 ? 1 : total <= 16777216 ? 8 : total <= 33554432 ? 16 : 32;
    uint32_t reserved = 32, nfats = 2, fatsz = 1;
    uint32_t clusters = 0;
    for (int it = 0; it < 8; it++) {
        clusters = (uint32_t)((total - reserved - nfats * fatsz) / spc);
        uint32_t need = (uint32_t)(((uint64_t)clusters + 2) * 4 + 511) / 512;
        if (need <= fatsz) /* a larger FAT than needed is fine; avoids oscillating */
            break;
        fatsz = need;
    }
    clusters = (uint32_t)((total - reserved - nfats * fatsz) / spc);
    if (clusters < 65525 || clusters > 0x0FFFFFF5u)
        return FAT_E_SMALL;
    uint8_t s[512];
    memset(s, 0, sizeof s);
    s[0] = 0xEB; s[1] = 0x58; s[2] = 0x90;
    memcpy(s + 3, "AURORA  ", 8);
    wr16(s + 11, 512);
    s[13] = (uint8_t)spc;
    wr16(s + 14, (uint16_t)reserved);
    s[16] = (uint8_t)nfats;
    s[21] = 0xF8;
    wr16(s + 24, 32);
    wr16(s + 26, 64);
    wr32(s + 28, hidden);
    wr32(s + 32, (uint32_t)total);
    wr32(s + 36, fatsz);
    wr32(s + 44, 2);  /* root cluster */
    wr16(s + 48, 1);  /* FSInfo */
    wr16(s + 50, 6);  /* backup boot sector */
    s[64] = 0x80;
    s[66] = 0x29;
    wr32(s + 67, volume_id);
    char lab[11];
    memset(lab, ' ', 11);
    for (int i = 0; i < 11 && label && label[i]; i++)
        lab[i] = (label[i] >= 'a' && label[i] <= 'z') ? (char)(label[i] - 32) : label[i];
    memcpy(s + 71, lab, 11);
    memcpy(s + 82, "FAT32   ", 8);
    s[510] = 0x55;
    s[511] = 0xAA;
    uint8_t fsi[512];
    memset(fsi, 0, sizeof fsi);
    wr32(fsi, 0x41615252);
    wr32(fsi + 484, 0x61417272);
    wr32(fsi + 488, clusters - 1); /* cluster 2 holds the root */
    wr32(fsi + 492, 3);
    wr32(fsi + 508, 0xAA550000);
    int r;
    if ((r = dwrite(d, 0, 1, s)) || (r = dwrite(d, 6, 1, s)) || (r = dwrite(d, 1, 1, fsi)) || (r = dwrite(d, 7, 1, fsi)))
        return r;
    uint8_t z[512];
    memset(z, 0, sizeof z);
    for (uint32_t i = 2; i < reserved; i++)
        if (i != 6 && i != 7 && (r = dwrite(d, i, 1, z)))
            return r;
    /* FATs: zero, then the three reserved/root entries. */
    for (uint32_t f = 0; f < nfats; f++)
        for (uint32_t i = 0; i < fatsz; i++) {
            if (i == 0) {
                uint8_t first[512];
                memset(first, 0, sizeof first);
                wr32(first, 0x0FFFFFF8);
                wr32(first + 4, 0x0FFFFFFF);
                wr32(first + 8, EOC);
                r = dwrite(d, reserved + f * fatsz, 1, first);
            } else {
                r = dwrite(d, reserved + f * fatsz + i, 1, z);
            }
            if (r)
                return r;
        }
    uint32_t root = reserved + nfats * fatsz;
    for (uint32_t i = 0; i < spc; i++)
        if ((r = dwrite(d, root + i, 1, z)))
            return r;
    /* Volume label entry in the root. */
    uint8_t e[512];
    memset(e, 0, sizeof e);
    memcpy(e, lab, 11);
    e[11] = ATTR_VOL;
    wr16(e + 24, FIXED_DATE);
    return dwrite(d, root, 1, e);
}

/* ---- mount, FAT access ------------------------------------------------------------ */

int fat32_mount(struct fat32 *fs, const struct fat_dev *d)
{
    memset(fs, 0, sizeof *fs);
    fs->dev = *d;
    uint8_t s[512];
    if (dread(d, 0, 1, s))
        return FAT_E_IO;
    if (s[510] != 0x55 || s[511] != 0xAA || rd16(s + 11) != 512 || !s[13] || rd16(s + 17) != 0 ||
        rd16(s + 22) != 0 || memcmp(s + 82, "FAT32", 5))
        return FAT_E_NOFS;
    if (s[13] & (s[13] - 1)) /* sectors per cluster: a power of two */
        return FAT_E_NOFS;
    fs->spc = s[13];
    fs->reserved = rd16(s + 14);
    fs->nfats = s[16];
    fs->fat_sectors = rd32(s + 36);
    fs->root_cluster = rd32(s + 44);
    if (!fs->reserved || !fs->nfats || fs->nfats > 4 || !fs->fat_sectors || fs->fat_sectors > 0x01000000u)
        return FAT_E_NOFS;
    uint64_t data_start = (uint64_t)fs->reserved + (uint64_t)fs->nfats * fs->fat_sectors;
    uint32_t total = rd32(s + 32);
    if (total > d->sectors || total <= data_start)
        return FAT_E_NOFS;
    fs->data_start = (uint32_t)data_start;
    fs->clusters = (uint32_t)((total - data_start) / fs->spc);
    if (fs->clusters > 0x0FFFFFF5u)
        fs->clusters = 0x0FFFFFF5u;
    /* The FAT must hold an entry for every cluster. */
    if ((uint64_t)fs->fat_sectors * 128 < (uint64_t)fs->clusters + 2)
        fs->clusters = fs->fat_sectors * 128 - 2;
    if (fs->clusters < 65525 || fs->root_cluster < 2 || fs->root_cluster >= fs->clusters + 2)
        return FAT_E_NOFS;
    fs->next_free = 3;
    fs->free_count = 0xFFFFFFFFu;
    uint16_t fsi_sec = rd16(s + 48);
    uint8_t fsi[512];
    if (fsi_sec && fsi_sec < fs->reserved && !dread(d, fsi_sec, 1, fsi) && rd32(fsi) == 0x41615252) {
        uint32_t nf = rd32(fsi + 492);
        if (nf >= 2 && nf < fs->clusters + 2)
            fs->next_free = nf;
        uint32_t fc = rd32(fsi + 488);
        if (fc <= fs->clusters)
            fs->free_count = fc;
    }
    fs->fsinfo_sec = fsi_sec && fsi_sec < fs->reserved ? fsi_sec : 0;
    memcpy(fs->label, s + 71, 11);
    fs->label[11] = 0;
    fs->volume_id = rd32(s + 67);
    return FAT_OK;
}

static int cache_flush(struct fat32 *fs)
{
    if (!fs->cache_valid || !fs->cache_dirty)
        return 0;
    for (uint32_t f = 0; f < fs->nfats; f++)
        if (dwrite(&fs->dev, fs->reserved + f * fs->fat_sectors + fs->cache_sec, 1, fs->cache))
            return FAT_E_IO;
    fs->cache_dirty = false;
    return 0;
}

static int cache_load(struct fat32 *fs, uint32_t sec)
{
    if (fs->cache_valid && fs->cache_sec == sec)
        return 0;
    int r = cache_flush(fs);
    if (r)
        return r;
    if (dread(&fs->dev, fs->reserved + sec, 1, fs->cache)) {
        fs->cache_valid = false;
        return FAT_E_IO;
    }
    fs->cache_sec = sec;
    fs->cache_valid = true;
    return 0;
}

static int fat_get(struct fat32 *fs, uint32_t c, uint32_t *v)
{
    if (c >= fs->clusters + 2) {
        *v = EOC;
        return 0;
    }
    int r = cache_load(fs, c / 128);
    if (r)
        return r;
    *v = rd32(fs->cache + (c % 128) * 4) & 0x0FFFFFFFu;
    return 0;
}

static int fat_set(struct fat32 *fs, uint32_t c, uint32_t v)
{
    if (c < 2 || c >= fs->clusters + 2)
        return FAT_E_IO;
    int r = cache_load(fs, c / 128);
    if (r)
        return r;
    uint8_t *p = fs->cache + (c % 128) * 4;
    wr32(p, (rd32(p) & 0xF0000000u) | (v & 0x0FFFFFFFu));
    fs->cache_dirty = true;
    return 0;
}

static bool valid_clus(const struct fat32 *fs, uint32_t c) { return c >= 2 && c < fs->clusters + 2; }

static int alloc_cluster(struct fat32 *fs, uint32_t *out)
{
    uint32_t start = valid_clus(fs, fs->next_free) ? fs->next_free : 2;
    for (uint32_t n = 0; n < fs->clusters; n++) {
        uint32_t c = 2 + (start - 2 + n) % fs->clusters;
        uint32_t v;
        int r = fat_get(fs, c, &v);
        if (r)
            return r;
        if (v == 0) {
            if ((r = fat_set(fs, c, EOC)))
                return r;
            fs->next_free = c + 1 < fs->clusters + 2 ? c + 1 : 2;
            if (fs->free_count != 0xFFFFFFFFu && fs->free_count)
                fs->free_count--;
            *out = c;
            return 0;
        }
    }
    return FAT_E_FULL;
}

static int free_chain(struct fat32 *fs, uint32_t c)
{
    for (uint32_t guard = 0; valid_clus(fs, c) && guard < fs->clusters; guard++) {
        uint32_t next;
        int r = fat_get(fs, c, &next);
        if (r)
            return r;
        if (next == 0)
            return 0; /* already free: a damaged chain, stop */
        if ((r = fat_set(fs, c, 0)))
            return r;
        if (fs->free_count != 0xFFFFFFFFu)
            fs->free_count++;
        c = next;
    }
    return 0;
}

static uint64_t clus_lba(const struct fat32 *fs, uint32_t c) { return fs->data_start + (uint64_t)(c - 2) * fs->spc; }
static uint32_t dir_max_clusters(const struct fat32 *fs) { return DIR_MAX_BYTES / (fs->spc * 512) + 1; }

/* ---- names ---------------------------------------------------------------------- */

static uint16_t up16(uint16_t c) { return (c >= 'a' && c <= 'z') ? (uint16_t)(c - 32) : c; }
static char up(char c) { return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c; }

static bool short_char(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || (c && strchr("$%'-_@~`!(){}^#&", c));
}

/* true if `name` is a valid upper-case 8.3 name; fills the 11-byte form */
static bool as_short(const char *name, uint8_t out[11])
{
    memset(out, ' ', 11);
    const char *dot = strrchr(name, '.');
    size_t bl = dot ? (size_t)(dot - name) : strlen(name);
    size_t el = dot ? strlen(dot + 1) : 0;
    if (bl == 0 || bl > 8 || el > 3 || (dot && el == 0))
        return false;
    for (size_t i = 0; i < bl; i++) {
        if (!short_char(name[i]))
            return false;
        out[i] = (uint8_t)name[i];
    }
    for (size_t i = 0; i < el; i++) {
        if (!short_char(dot[1 + i]))
            return false;
        out[8 + i] = (uint8_t)dot[1 + i];
    }
    return true;
}

static uint8_t lfn_sum(const uint8_t s[11])
{
    uint8_t sum = 0;
    for (int i = 0; i < 11; i++)
        sum = (uint8_t)(((sum & 1) << 7) + (sum >> 1) + s[i]);
    return sum;
}

/* Compares a UTF-16 name with a UTF-8 one, ASCII case-insensitively. */
static bool name16_eq(const uint16_t *a, int an, const char *b)
{
    uint16_t bu[260];
    int bn = fat_utf8_to_utf16(b, bu, 260);
    if (bn != an)
        return false;
    for (int i = 0; i < an; i++)
        if (up16(a[i]) != up16(bu[i]))
            return false;
    return true;
}

static bool name_eq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if (up(*a) != up(*b))
            return false;
    return *a == *b;
}

/* e: the 11 name bytes; nt: the entry's NT case byte (offset 12) or 0. */
static void short_to_str_nt(const uint8_t *e, uint8_t nt, char *out)
{
    int k = 0;
    bool lower_base = nt & 0x08, lower_ext = nt & 0x10; /* NT case bits */
    for (int i = 0; i < 8 && e[i] != ' '; i++) {
        char c = (char)(i == 0 && e[0] == 0x05 ? 0xE5 : e[i]);
        if ((uint8_t)c < 0x20 || (uint8_t)c >= 0x7F)
            c = '_';
        out[k++] = lower_base && c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
    }
    if (e[8] != ' ') {
        out[k++] = '.';
        for (int i = 8; i < 11 && e[i] != ' '; i++) {
            char c = (char)e[i];
            if ((uint8_t)c < 0x20 || (uint8_t)c >= 0x7F)
                c = '_';
            out[k++] = lower_ext && c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
        }
    }
    out[k] = 0;
}

static void short_to_str(const uint8_t *e, char *out) { short_to_str_nt(e, e[12], out); }

static const int lfn_off[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };

/* ---- directories ------------------------------------------------------------------ */

struct found {
    uint32_t cluster;   /* first cluster of the entry */
    uint32_t size;
    uint8_t attr;
    uint16_t wdate, wtime;
    uint64_t ent_lba;   /* where the short entry lives */
    uint32_t ent_off;
    int nlfn;           /* long-name slots in front of it (1.0e: remove) */
    uint64_t lfn_lba[20];
    uint32_t lfn_off[20];
};

/* Calls cb for every 32-byte slot of a directory, in order. */
typedef int (*slot_fn)(struct fat32 *fs, uint8_t *e, uint64_t lba, uint32_t off, void *arg);

static int walk_dir(struct fat32 *fs, uint32_t dir, slot_fn cb, void *arg, bool *dirty_out)
{
    uint8_t sec[512];
    uint32_t c = dir;
    uint32_t limit = dir_max_clusters(fs);
    for (uint32_t guard = 0; guard < limit && valid_clus(fs, c); guard++) {
        for (uint32_t s = 0; s < fs->spc; s++) {
            uint64_t lba = clus_lba(fs, c) + s;
            if (dread(&fs->dev, lba, 1, sec))
                return FAT_E_IO;
            for (uint32_t off = 0; off < 512; off += 32) {
                int r = cb(fs, sec + off, lba, off, arg);
                if (r == 2) { /* entry modified: write back and stop */
                    if (dwrite(&fs->dev, lba, 1, sec))
                        return FAT_E_IO;
                    if (dirty_out)
                        *dirty_out = true;
                    return 1;
                }
                if (r)
                    return r;
            }
        }
        uint32_t next;
        int r = fat_get(fs, c, &next);
        if (r)
            return r;
        c = next;
    }
    return 0;
}

/* Long-name accumulation shared by lookups and listings. */
struct lfnacc {
    uint16_t name[260];
    int len;           /* units, valid when ok */
    uint8_t sum;
    int expect;        /* next sequence number expected */
    bool ok;
    int run;
    uint64_t run_lba[20];
    uint32_t run_off[20];
};

static void lfn_reset(struct lfnacc *l)
{
    l->ok = false;
    l->run = 0;
    l->expect = 0;
}

static void lfn_slot(struct lfnacc *l, const uint8_t *e, uint64_t lba, uint32_t off)
{
    int seq = e[0] & 0x1F;
    if (e[0] & 0x40) {
        memset(l->name, 0, sizeof l->name);
        l->sum = e[13];
        l->ok = seq >= 1 && seq <= 20;
        l->expect = seq;
        l->len = seq * 13;
        l->run = 0;
    }
    if (l->run < 20) {
        l->run_lba[l->run] = lba;
        l->run_off[l->run] = off;
        l->run++;
    }
    if (!l->ok || seq != l->expect || e[13] != l->sum) {
        l->ok = false;
        return;
    }
    for (int i = 0; i < 13; i++) {
        uint16_t ch = rd16(e + lfn_off[i]);
        int at = (seq - 1) * 13 + i;
        if (at >= 260)
            continue;
        if (ch == 0 && at < l->len)
            l->len = at;
        l->name[at] = ch;
    }
    l->expect--;
}

/* After a short entry: is the accumulated long name valid for it? */
static bool lfn_valid(struct lfnacc *l, const uint8_t *e)
{
    if (!l->ok || l->expect != 0 || lfn_sum(e) != l->sum)
        return false;
    while (l->len > 0 && l->name[l->len - 1] == 0xFFFF)
        l->len--;
    return l->len > 0 && l->len <= 255;
}

struct lookup {
    const char *name;
    struct lfnacc lfn;
    struct found f;
    bool hit;
};

static void fill_found(struct found *f, const uint8_t *e, uint64_t lba, uint32_t off)
{
    f->cluster = (uint32_t)rd16(e + 20) << 16 | rd16(e + 26);
    f->size = rd32(e + 28);
    f->attr = e[11];
    f->wtime = rd16(e + 22);
    f->wdate = rd16(e + 24);
    f->ent_lba = lba;
    f->ent_off = off;
}

static int lookup_cb(struct fat32 *fs, uint8_t *e, uint64_t lba, uint32_t off, void *arg)
{
    (void)fs;
    struct lookup *l = arg;
    if (e[0] == 0)
        return 3; /* end of directory */
    if (e[0] == 0xE5) {
        lfn_reset(&l->lfn);
        return 0;
    }
    if (e[11] == ATTR_LFN) {
        lfn_slot(&l->lfn, e, lba, off);
        return 0;
    }
    if (e[11] & ATTR_VOL) { /* volume label */
        lfn_reset(&l->lfn);
        return 0;
    }
    char sn[13];
    short_to_str(e, sn);
    bool lv = lfn_valid(&l->lfn, e);
    bool match = name_eq(sn, l->name) || (lv && name16_eq(l->lfn.name, l->lfn.len, l->name));
    int run = l->lfn.run;
    lfn_reset(&l->lfn);
    if (!match)
        return 0;
    l->f.nlfn = lv ? run : 0;
    for (int i = 0; i < l->f.nlfn; i++) {
        l->f.lfn_lba[i] = l->lfn.run_lba[i];
        l->f.lfn_off[i] = l->lfn.run_off[i];
    }
    fill_found(&l->f, e, lba, off);
    l->hit = true;
    return 3;
}

static int find_in(struct fat32 *fs, uint32_t dir, const char *name, struct found *out)
{
    struct lookup l;
    memset(&l, 0, sizeof l);
    l.name = name;
    int r = walk_dir(fs, dir, lookup_cb, &l, NULL);
    if (r < 0)
        return r;
    if (!l.hit)
        return FAT_E_NOENT;
    *out = l.f;
    return 0;
}

static int zero_cluster(struct fat32 *fs, uint32_t c)
{
    uint8_t z[512];
    memset(z, 0, sizeof z);
    for (uint32_t s = 0; s < fs->spc; s++)
        if (dwrite(&fs->dev, clus_lba(fs, c) + s, 1, z))
            return FAT_E_IO;
    return 0;
}

/* Finds `count` consecutive free slots; extends the directory if needed. */
static int free_slots(struct fat32 *fs, uint32_t dir, int count, uint64_t *lbas, uint32_t *offs)
{
    uint8_t sec[512];
    int run = 0;
    uint32_t c = dir, last = dir, nclus = 0;
    uint32_t limit = dir_max_clusters(fs);
    for (uint32_t guard = 0; guard < limit && valid_clus(fs, c); guard++, nclus++) {
        for (uint32_t s = 0; s < fs->spc; s++) {
            uint64_t lba = clus_lba(fs, c) + s;
            if (dread(&fs->dev, lba, 1, sec))
                return FAT_E_IO;
            for (uint32_t off = 0; off < 512; off += 32) {
                if (sec[off] == 0 || sec[off] == 0xE5) {
                    lbas[run] = lba;
                    offs[run] = off;
                    if (++run == count)
                        return 0;
                } else {
                    run = 0;
                }
            }
        }
        last = c;
        uint32_t next;
        int r = fat_get(fs, c, &next);
        if (r)
            return r;
        c = next;
    }
    if (nclus + 1 >= limit)
        return FAT_E_FULL; /* the directory is at the FAT size limit */
    /* Extend the directory by zeroed clusters until the run fits. */
    while (run < count) {
        uint32_t nc;
        int r = alloc_cluster(fs, &nc);
        if (r || (r = zero_cluster(fs, nc)) || (r = fat_set(fs, last, nc)))
            return r;
        last = nc;
        for (uint32_t s = 0; s < fs->spc && run < count; s++)
            for (uint32_t off = 0; off < 512 && run < count; off += 32) {
                lbas[run] = clus_lba(fs, nc) + s;
                offs[run] = off;
                run++;
            }
    }
    return 0;
}

static int put_slot(struct fat32 *fs, uint64_t lba, uint32_t off, const uint8_t *e)
{
    uint8_t sec[512];
    if (dread(&fs->dev, lba, 1, sec))
        return FAT_E_IO;
    memcpy(sec + off, e, 32);
    return dwrite(&fs->dev, lba, 1, sec);
}

bool fat32_name_ok(const char *name)
{
    size_t nl = strlen(name);
    if (!nl || nl > 255 || !strcmp(name, ".") || !strcmp(name, ".."))
        return false;
    for (size_t i = 0; i < nl; i++)
        if ((unsigned char)name[i] < 32 || name[i] == 0x7F || strchr("\"*/:<>?\\|", name[i]))
            return false;
    uint16_t u[260];
    int n = fat_utf8_to_utf16(name, u, 260);
    return n > 0 && n <= 255;
}

/* Creates a directory entry (with long-name entries when needed). `tmpl`
 * (optional) supplies the 32-byte short entry's times and attributes. */
static int create_entry(struct fat32 *fs, uint32_t dir, const char *name, uint8_t attr, uint32_t cluster,
                        uint32_t size, const uint8_t *tmpl)
{
    if (!fat32_name_ok(name))
        return FAT_E_NAME;
    uint16_t u[260];
    int nl = fat_utf8_to_utf16(name, u, 260);
    uint8_t sn[11];
    bool plain = as_short(name, sn);
    int nlfn = 0;
    if (!plain) {
        /* Basis name: up to 6 valid characters, "~N", the extension's first 3. */
        memset(sn, ' ', 11);
        const char *dot = strrchr(name, '.');
        int k = 0;
        for (const char *p = name; *p && p != dot && k < 6; p++)
            if (short_char(up(*p)))
                sn[k++] = (uint8_t)up(*p);
        if (!k)
            sn[k++] = '_';
        int e = 0;
        if (dot)
            for (const char *p = dot + 1; *p && e < 3; p++)
                if (short_char(up(*p)))
                    sn[8 + e++] = (uint8_t)up(*p);
        /* "~1".."~4", then (like Windows) two basis characters, four hex
         * digits of a hash of the long name, "~1": a lookup per candidate
         * stays cheap in large directories. */
        uint32_t h = crc32(name, strlen(name));
        for (int n = 1; n < 1000; n++) {
            uint8_t cand[11];
            memcpy(cand, sn, 11);
            if (n <= 4) {
                int at = k > 6 ? 6 : k;
                cand[at] = '~';
                cand[at + 1] = (uint8_t)('0' + n);
            } else {
                static const char hex[] = "0123456789ABCDEF";
                uint32_t v = (h + (uint32_t)n * 2654435761u) >> 8;
                int at = k > 2 ? 2 : k;
                for (int q = 0; q < 4; q++)
                    cand[at + q] = (uint8_t)hex[(v >> (12 - 4 * q)) & 15];
                cand[at + 4] = '~';
                cand[at + 5] = '1';
                for (int q = at + 6; q < 8; q++)
                    cand[q] = ' ';
            }
            char str[13];
            short_to_str_nt(cand, 0, str);
            struct found f;
            int fr = find_in(fs, dir, str, &f);
            if (fr == FAT_E_NOENT) {
                memcpy(sn, cand, 11);
                break;
            }
            if (fr < 0 && fr != FAT_E_NOENT)
                return fr;
            if (n == 999)
                return FAT_E_NAME;
        }
        nlfn = (nl + 12) / 13;
    }
    uint64_t lbas[22];
    uint32_t offs[22];
    int r = free_slots(fs, dir, nlfn + 1, lbas, offs);
    if (r)
        return r;
    uint8_t sum = lfn_sum(sn);
    for (int i = 0; i < nlfn; i++) {
        int seq = nlfn - i; /* stored last part first */
        uint8_t e[32];
        memset(e, 0, sizeof e);
        e[0] = (uint8_t)(seq | (i == 0 ? 0x40 : 0));
        e[11] = ATTR_LFN;
        e[13] = sum;
        for (int k = 0; k < 13; k++) {
            int at = (seq - 1) * 13 + k;
            uint16_t ch = at < nl ? u[at] : at == nl ? 0 : 0xFFFF;
            wr16(e + lfn_off[k], ch);
        }
        if ((r = put_slot(fs, lbas[i], offs[i], e)))
            return r;
    }
    uint8_t e[32];
    memset(e, 0, sizeof e);
    if (tmpl)
        memcpy(e, tmpl, 32);
    memcpy(e, sn, 11);
    e[11] = attr;
    e[12] = 0; /* no NT case bits: the long name carries the case */
    if (!tmpl) {
        uint16_t d, t;
        dos_time(fs->now, &d, &t);
        wr16(e + 14, t);
        wr16(e + 16, d);
        wr16(e + 18, d);
        wr16(e + 22, t);
        wr16(e + 24, d);
    }
    wr16(e + 20, (uint16_t)(cluster >> 16));
    wr16(e + 26, (uint16_t)cluster);
    wr32(e + 28, size);
    return put_slot(fs, lbas[nlfn], offs[nlfn], e);
}

/* Resolves the directory part of `path`; *leaf points at the last name. */
static int resolve_parent(struct fat32 *fs, const char *path, uint32_t *dir, char *leaf, size_t cap)
{
    uint32_t cur = fs->root_cluster;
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
            *dir = cur;
            return 0;
        }
        char comp[256];
        memcpy(comp, p, n);
        comp[n] = 0;
        struct found f;
        int r = find_in(fs, cur, comp, &f);
        if (r)
            return r;
        if (!(f.attr & ATTR_DIR))
            return FAT_E_EXIST;
        cur = f.cluster ? f.cluster : fs->root_cluster; /* ".." of a root child is 0 */
        if (!valid_clus(fs, cur))
            return FAT_E_IO;
        p = slash + 1;
    }
}

static int make_dir(struct fat32 *fs, uint32_t parent, const char *name)
{
    if (!fat32_name_ok(name))
        return FAT_E_NAME;
    uint32_t c;
    int r = alloc_cluster(fs, &c);
    if (r)
        return r;
    uint8_t sec[512];
    memset(sec, 0, sizeof sec);
    for (uint32_t s = 1; s < fs->spc; s++)
        if (dwrite(&fs->dev, clus_lba(fs, c) + s, 1, sec))
            return FAT_E_IO;
    uint16_t d, t;
    dos_time(fs->now, &d, &t);
    /* "." and ".." */
    memset(sec, ' ', 11);
    sec[11] = ATTR_DIR;
    wr16(sec + 20, (uint16_t)(c >> 16));
    wr16(sec + 26, (uint16_t)c);
    wr16(sec + 22, t);
    wr16(sec + 24, d);
    sec[0] = '.';
    memset(sec + 32, ' ', 11);
    sec[32] = '.';
    sec[33] = '.';
    sec[32 + 11] = ATTR_DIR;
    uint32_t pc = parent == fs->root_cluster ? 0 : parent;
    wr16(sec + 32 + 20, (uint16_t)(pc >> 16));
    wr16(sec + 32 + 26, (uint16_t)pc);
    wr16(sec + 32 + 22, t);
    wr16(sec + 32 + 24, d);
    if (dwrite(&fs->dev, clus_lba(fs, c), 1, sec))
        return FAT_E_IO;
    /* The FAT entry of the new cluster before the entry that names it. */
    if ((r = cache_flush(fs)))
        return r;
    return create_entry(fs, parent, name, ATTR_DIR, c, 0, NULL);
}

int fat32_mkdir_p(struct fat32 *fs, const char *path)
{
    uint32_t cur = fs->root_cluster;
    const char *p = path;
    while (*p) {
        while (*p == '/')
            p++;
        if (!*p)
            break;
        const char *slash = strchr(p, '/');
        size_t n = slash ? (size_t)(slash - p) : strlen(p);
        char comp[256];
        if (n >= sizeof comp)
            return FAT_E_NAME;
        memcpy(comp, p, n);
        comp[n] = 0;
        struct found f;
        int r = find_in(fs, cur, comp, &f);
        if (r == FAT_E_NOENT) {
            if ((r = make_dir(fs, cur, comp)))
                return r;
            r = find_in(fs, cur, comp, &f);
        }
        if (r)
            return r;
        if (!(f.attr & ATTR_DIR))
            return FAT_E_EXIST;
        cur = f.cluster;
        if (!valid_clus(fs, cur))
            return FAT_E_IO;
        p += n;
    }
    return 0;
}

/* Writes `n` sectors of data starting at cluster run `first` (consecutive
 * clusters), padding the last sector. */
static int write_run(struct fat32 *fs, uint32_t first, uint32_t nclus, const uint8_t *src, uint32_t len)
{
    uint64_t lba = clus_lba(fs, first);
    uint32_t total = nclus * fs->spc, full = len / 512;
    if (full > total)
        full = total;
    uint32_t done = 0;
    while (done < full) {
        uint32_t n = full - done < RUN_SECTORS ? full - done : RUN_SECTORS;
        if (dwrite(&fs->dev, lba + done, n, src + (size_t)done * 512))
            return FAT_E_IO;
        done += n;
    }
    uint8_t sec[512];
    for (; done < total; done++) {
        memset(sec, 0, sizeof sec);
        uint64_t at = (uint64_t)done * 512;
        if (at < len)
            memcpy(sec, src + at, len - at < 512 ? len - at : 512);
        if (dwrite(&fs->dev, lba + done, 1, sec))
            return FAT_E_IO;
    }
    return 0;
}

/* Allocates a chain for `len` bytes and writes the data; *first = 0 for
 * an empty file. On failure the clusters taken are released. */
static int write_chain(struct fat32 *fs, const uint8_t *src, uint32_t len, uint32_t *first)
{
    uint32_t bpc = fs->spc * 512;
    uint32_t prev = 0, run_start = 0, run_len = 0, run_off = 0;
    *first = 0;
    int r = 0;
    for (uint32_t done = 0; done < len; done += bpc) {
        uint32_t c;
        if ((r = alloc_cluster(fs, &c)))
            break;
        if (prev && (r = fat_set(fs, prev, c)))
            break;
        if (!*first)
            *first = c;
        if (run_len && c == run_start + run_len && run_len * fs->spc < RUN_SECTORS) {
            run_len++;
        } else {
            if (run_len && (r = write_run(fs, run_start, run_len, src + run_off, len - run_off < run_len * bpc ? len - run_off : run_len * bpc)))
                break;
            run_start = c;
            run_len = 1;
            run_off = done;
        }
        prev = c;
    }
    if (!r && run_len)
        r = write_run(fs, run_start, run_len, src + run_off, len - run_off);
    if (r && *first) {
        free_chain(fs, *first);
        *first = 0;
    }
    return r;
}

int fat32_write_file(struct fat32 *fs, const char *path, const void *data, uint32_t len)
{
    uint32_t dir;
    char leaf[256];
    int r = resolve_parent(fs, path, &dir, leaf, sizeof leaf);
    if (r)
        return r;
    if (!fat32_name_ok(leaf)) /* before any cluster is taken */
        return FAT_E_NAME;
    struct found old;
    r = find_in(fs, dir, leaf, &old);
    if (r && r != FAT_E_NOENT)
        return r;
    bool exists = r == 0;
    if (exists && (old.attr & ATTR_DIR))
        return FAT_E_EXIST;
    if (exists && (old.attr & ATTR_RO))
        return FAT_E_ROFILE;
    if (exists && (r = free_chain(fs, old.cluster)))
        return r;
    uint32_t first = 0;
    if ((r = write_chain(fs, data, len, &first)))
        return r;
    /* The chain must be on the disk before an entry names it (1.0e: a cut
     * between the two otherwise leaves an entry over "free" clusters that a
     * later allocation hands out again; found by test_espboot). */
    if ((r = cache_flush(fs)))
        return r;
    if (fs->dev.flush && fs->dev.flush(fs->dev.ctx))
        return FAT_E_IO;
    if (exists) {
        uint8_t ds[512];
        if (dread(&fs->dev, old.ent_lba, 1, ds))
            return FAT_E_IO;
        uint8_t *e = ds + old.ent_off;
        wr16(e + 20, (uint16_t)(first >> 16));
        wr16(e + 26, (uint16_t)first);
        wr32(e + 28, len);
        if (fs->now > 315532800) {
            uint16_t d, t;
            dos_time(fs->now, &d, &t);
            wr16(e + 22, t);
            wr16(e + 24, d);
            wr16(e + 18, d);
            e[11] |= ATTR_ARCH;
        }
        if (dwrite(&fs->dev, old.ent_lba, 1, ds))
            return FAT_E_IO;
        return 0;
    }
    return create_entry(fs, dir, leaf, ATTR_ARCH, first, len, NULL);
}

/* Reads a chain into dst (size bytes), in runs of consecutive clusters. */
static int read_chain(struct fat32 *fs, uint32_t c, uint8_t *dst, uint32_t size)
{
    uint32_t bpc = fs->spc * 512, done = 0;
    uint8_t sec[512];
    uint32_t guard = 0;
    while (done < size) {
        if (!valid_clus(fs, c) || guard++ > fs->clusters)
            return FAT_E_CORRUPT;
        /* extend the run while the chain is consecutive */
        uint32_t start = c, n = 1, next;
        int r = fat_get(fs, c, &next);
        if (r)
            return r;
        while (next == c + 1 && (uint64_t)(n + 1) * bpc <= (uint64_t)(size - done) && n * fs->spc < RUN_SECTORS) {
            c = next;
            n++;
            if ((r = fat_get(fs, c, &next)))
                return r;
        }
        uint32_t want = size - done < n * bpc ? size - done : n * bpc;
        uint32_t full = want / 512;
        if (full && dread(&fs->dev, clus_lba(fs, start), full, dst + done))
            return FAT_E_IO;
        if (want % 512) {
            if (dread(&fs->dev, clus_lba(fs, start) + full, 1, sec))
                return FAT_E_IO;
            memcpy(dst + done + full * 512, sec, want % 512);
        }
        done += want;
        c = next;
    }
    return 0;
}

int fat32_read_file(struct fat32 *fs, const char *path, void *buf, uint32_t cap, uint32_t *len)
{
    uint32_t dir;
    char leaf[256];
    int r = resolve_parent(fs, path, &dir, leaf, sizeof leaf);
    if (r)
        return r;
    struct found f;
    if ((r = find_in(fs, dir, leaf, &f)))
        return r;
    if (f.attr & ATTR_DIR)
        return FAT_E_EXIST;
    if (f.size > cap)
        return FAT_E_TOOBIG;
    if ((r = read_chain(fs, f.cluster, buf, f.size)))
        return r == FAT_E_CORRUPT ? FAT_E_IO : r;
    *len = f.size;
    return 0;
}

int fat32_sync(struct fat32 *fs)
{
    int r = cache_flush(fs);
    if (r)
        return r;
    uint8_t s[512];
    uint32_t fsi = fs->fsinfo_sec ? fs->fsinfo_sec : 1;
    if (dread(&fs->dev, fsi, 1, s))
        return FAT_E_IO;
    if (rd32(s) == 0x41615252) {
        wr32(s + 488, fs->free_count);
        wr32(s + 492, fs->next_free);
        if (dwrite(&fs->dev, fsi, 1, s) || (fsi == 1 && dwrite(&fs->dev, 7, 1, s)))
            return FAT_E_IO;
    }
    return 0;
}

/* ---- 1.0e: upgrade support -------------------------------------------------------- */

int fat32_barrier(struct fat32 *fs)
{
    int r = fat32_sync(fs);
    if (r)
        return r;
    if (fs->dev.flush && fs->dev.flush(fs->dev.ctx))
        return FAT_E_IO;
    return 0;
}

static int lookup_path(struct fat32 *fs, const char *path, struct found *f)
{
    uint32_t dir;
    char leaf[256];
    int r = resolve_parent(fs, path, &dir, leaf, sizeof leaf);
    if (r)
        return r;
    return find_in(fs, dir, leaf, f);
}

int fat32_stat(struct fat32 *fs, const char *path, uint32_t *size, uint32_t *cluster, bool *is_dir)
{
    struct found f;
    int r = lookup_path(fs, path, &f);
    if (r)
        return r;
    if (size)
        *size = f.size;
    if (cluster)
        *cluster = f.cluster;
    if (is_dir)
        *is_dir = (f.attr & ATTR_DIR) != 0;
    return 0;
}

static int mark_deleted(struct fat32 *fs, uint64_t lba, uint32_t off)
{
    uint8_t sec[512];
    if (dread(&fs->dev, lba, 1, sec))
        return FAT_E_IO;
    sec[off] = 0xE5;
    return dwrite(&fs->dev, lba, 1, sec);
}

static int remove_found(struct fat32 *fs, const struct found *f, bool free_data)
{
    /* The short entry first: one sector write makes the file disappear. */
    int r = mark_deleted(fs, f->ent_lba, f->ent_off);
    for (int i = 0; !r && i < f->nlfn; i++)
        r = mark_deleted(fs, f->lfn_lba[i], f->lfn_off[i]);
    if (!r && free_data && f->cluster)
        r = free_chain(fs, f->cluster);
    return r;
}

int fat32_remove(struct fat32 *fs, const char *path, bool free_data)
{
    struct found f;
    int r = lookup_path(fs, path, &f);
    if (r)
        return r;
    if (f.attr & ATTR_DIR)
        return FAT_E_EXIST;
    return remove_found(fs, &f, free_data);
}

struct lister {
    fat32_list_ex_fn cb;
    void *arg;
    int result;
    struct lfnacc lfn;
};

static int list_cb(struct fat32 *fs, uint8_t *e, uint64_t lba, uint32_t off, void *arg)
{
    (void)fs;
    struct lister *l = arg;
    if (e[0] == 0)
        return 3;
    if (e[0] == 0xE5) {
        lfn_reset(&l->lfn);
        return 0;
    }
    if (e[11] == ATTR_LFN) {
        lfn_slot(&l->lfn, e, lba, off);
        return 0;
    }
    bool use_lfn = lfn_valid(&l->lfn, e);
    lfn_reset(&l->lfn);
    if (e[11] & ATTR_VOL)
        return 0;
    struct fat32_dirent d;
    memset(&d, 0, sizeof d);
    char sn[13];
    short_to_str(e, sn);
    if (!strcmp(sn, ".") || !strcmp(sn, ".."))
        return 0;
    if (!use_lfn || !fat_utf16_to_utf8(l->lfn.name, l->lfn.len, d.name, sizeof d.name))
        str_copy(d.name, sn, sizeof d.name);
    d.is_dir = (e[11] & ATTR_DIR) != 0;
    d.size = d.is_dir ? 0 : rd32(e + 28);
    d.attr = e[11];
    d.mtime = fat_unix_time(rd16(e + 24), rd16(e + 22));
    int r = l->cb(l->arg, &d);
    if (r) {
        l->result = r;
        return 3;
    }
    return 0;
}

static int dir_cluster(struct fat32 *fs, const char *dir, uint32_t *c)
{
    *c = fs->root_cluster;
    const char *p = dir;
    while (*p == '/')
        p++;
    if (!*p)
        return 0;
    struct found f;
    int r = lookup_path(fs, dir, &f);
    if (r)
        return r;
    if (!(f.attr & ATTR_DIR))
        return FAT_E_EXIST;
    *c = f.cluster ? f.cluster : fs->root_cluster;
    return valid_clus(fs, *c) ? 0 : FAT_E_IO;
}

int fat32_list_ex(struct fat32 *fs, const char *dir, fat32_list_ex_fn cb, void *arg)
{
    uint32_t c;
    int r = dir_cluster(fs, dir, &c);
    if (r)
        return r;
    struct lister l;
    memset(&l, 0, sizeof l);
    l.cb = cb;
    l.arg = arg;
    r = walk_dir(fs, c, list_cb, &l, NULL);
    if (r < 0)
        return r;
    return l.result;
}

struct oldlist {
    fat32_list_fn cb;
    void *arg;
};
static int old_cb(void *arg, const struct fat32_dirent *d)
{
    struct oldlist *o = arg;
    return o->cb(o->arg, d->name, d->is_dir, d->size);
}

int fat32_list(struct fat32 *fs, const char *dir, fat32_list_fn cb, void *arg)
{
    struct oldlist o = { cb, arg };
    return fat32_list_ex(fs, dir, old_cb, &o);
}

/* Points the entry `f` at a new chain and size: one sector write. */
static int switch_entry(struct fat32 *fs, const struct found *f, uint32_t cluster, uint32_t size)
{
    uint8_t ds[512];
    if (dread(&fs->dev, f->ent_lba, 1, ds))
        return FAT_E_IO;
    uint8_t *e = ds + f->ent_off;
    wr16(e + 20, (uint16_t)(cluster >> 16));
    wr16(e + 26, (uint16_t)cluster);
    wr32(e + 28, size);
    return dwrite(&fs->dev, f->ent_lba, 1, ds);
}

int fat32_replace_file(struct fat32 *fs, const char *path, const void *data, uint32_t len)
{
    char tmp[300];
    size_t pl = strlen(path);
    if (pl + 5 >= sizeof tmp)
        return FAT_E_NAME;
    memcpy(tmp, path, pl);
    memcpy(tmp + pl, ".new", 5);
    struct found cur, stale;
    int r = lookup_path(fs, path, &cur);
    if (r && r != FAT_E_NOENT)
        return r;
    bool exists = r == 0;
    if (exists && (cur.attr & ATTR_DIR))
        return FAT_E_EXIST;
    /* A leftover temporary from an interrupted replace. If the cut came
     * after the switch, it shares its chain with `path`: drop the entry
     * only. */
    r = lookup_path(fs, tmp, &stale);
    if (r == 0) {
        bool shared = exists && stale.cluster && stale.cluster == cur.cluster;
        if ((r = remove_found(fs, &stale, !shared)) || (r = fat32_barrier(fs)))
            return r;
    } else if (r != FAT_E_NOENT) {
        return r;
    }
    if (!exists) {
        /* Nothing to protect: the entry is created after its data. */
        if ((r = fat32_write_file(fs, path, data, len)))
            return r;
        return fat32_barrier(fs);
    }
    if ((r = fat32_write_file(fs, tmp, data, len)) || (r = fat32_barrier(fs)))
        return r;
    struct found nw;
    if ((r = lookup_path(fs, tmp, &nw)))
        return r;
    /* Commit: the entry of `path` now names the new chain. The directory
     * sector may also hold the temporary's entry, so re-read it. */
    if ((r = lookup_path(fs, path, &cur)))
        return r;
    uint32_t old = cur.cluster;
    if ((r = switch_entry(fs, &cur, nw.cluster, nw.size)) || (r = fat32_barrier(fs)))
        return r;
    if ((r = remove_found(fs, &nw, false)))
        return r;
    if (old && old != nw.cluster && (r = free_chain(fs, old)))
        return r;
    return fat32_barrier(fs);
}

uint32_t fat32_map_bytes(const struct fat32 *fs) { return (fs->clusters + 2 + 7) / 8; }

static void map_set(uint8_t *m, uint32_t c) { m[c / 8] |= (uint8_t)(1u << (c % 8)); }
static bool map_get(const uint8_t *m, uint32_t c) { return (m[c / 8] >> (c % 8)) & 1; }

static int mark_chain(struct fat32 *fs, uint8_t *map, uint32_t c)
{
    for (uint32_t guard = 0; valid_clus(fs, c) && guard < fs->clusters; guard++) {
        if (map_get(map, c))
            return 0; /* already seen (a shared chain, or a loop) */
        map_set(map, c);
        int r = fat_get(fs, c, &c);
        if (r)
            return r;
    }
    return 0;
}

static int mark_dir(struct fat32 *fs, uint8_t *map, uint32_t dir, int depth)
{
    if (depth > 16)
        return 0;
    int r = mark_chain(fs, map, dir);
    if (r)
        return r;
    uint8_t sec[512];
    uint32_t c = dir;
    uint32_t limit = dir_max_clusters(fs);
    for (uint32_t guard = 0; guard < limit && valid_clus(fs, c); guard++) {
        for (uint32_t s = 0; s < fs->spc; s++) {
            if (dread(&fs->dev, clus_lba(fs, c) + s, 1, sec))
                return FAT_E_IO;
            for (uint32_t off = 0; off < 512; off += 32) {
                const uint8_t *e = sec + off;
                if (e[0] == 0)
                    return 0;
                if (e[0] == 0xE5 || e[11] == ATTR_LFN || (e[11] & ATTR_VOL) || e[0] == '.')
                    continue;
                uint32_t fc = (uint32_t)rd16(e + 20) << 16 | rd16(e + 26);
                if (e[11] & ATTR_DIR) {
                    if (valid_clus(fs, fc) && !map_get(map, fc)) {
                        uint8_t keep[512];
                        memcpy(keep, sec, sizeof keep);
                        if ((r = mark_dir(fs, map, fc, depth + 1)))
                            return r;
                        memcpy(sec, keep, sizeof keep);
                    }
                } else if ((r = mark_chain(fs, map, fc))) {
                    return r;
                }
            }
        }
        uint32_t next;
        if ((r = fat_get(fs, c, &next)))
            return r;
        c = next;
    }
    return 0;
}

int fat32_reclaim(struct fat32 *fs, uint8_t *map, uint32_t mapbytes, uint32_t *freed)
{
    if (mapbytes < fat32_map_bytes(fs))
        return FAT_E_TOOBIG;
    memset(map, 0, fat32_map_bytes(fs));
    int r = mark_dir(fs, map, fs->root_cluster, 0);
    if (r)
        return r;
    uint32_t n = 0, nfree = 0;
    for (uint32_t c = 2; c < fs->clusters + 2; c++) {
        uint32_t v;
        if ((r = fat_get(fs, c, &v)))
            return r;
        if (v != 0 && v != 0x0FFFFFF7u && !map_get(map, c)) {
            if ((r = fat_set(fs, c, 0)))
                return r;
            n++;
            v = 0;
        }
        if (v == 0)
            nfree++;
    }
    fs->free_count = nfree;
    if (freed)
        *freed = n;
    return fat32_barrier(fs);
}

/* ---- 1.7: general use (removable media) ---------------------------------------------- */

int fat32_stat_ex(struct fat32 *fs, const char *path, struct fat32_dirent *out)
{
    const char *p = path;
    while (*p == '/')
        p++;
    memset(out, 0, sizeof *out);
    if (!*p) {
        out->is_dir = true;
        return 0;
    }
    struct found f;
    int r = lookup_path(fs, path, &f);
    if (r)
        return r;
    out->is_dir = (f.attr & ATTR_DIR) != 0;
    out->size = out->is_dir ? 0 : f.size;
    out->attr = f.attr;
    out->mtime = fat_unix_time(f.wdate, f.wtime);
    const char *slash = strrchr(path, '/');
    str_copy(out->name, slash ? slash + 1 : path, sizeof out->name);
    return 0;
}

int fat32_mkdir(struct fat32 *fs, const char *path)
{
    uint32_t dir;
    char leaf[256];
    int r = resolve_parent(fs, path, &dir, leaf, sizeof leaf);
    if (r)
        return r;
    struct found f;
    r = find_in(fs, dir, leaf, &f);
    if (r == 0)
        return FAT_E_EXIST;
    if (r != FAT_E_NOENT)
        return r;
    r = make_dir(fs, dir, leaf);
    return r ? r : cache_flush(fs);
}

struct emptyck {
    bool empty;
};
static int empty_cb(struct fat32 *fs, uint8_t *e, uint64_t lba, uint32_t off, void *arg)
{
    (void)fs;
    (void)lba;
    (void)off;
    struct emptyck *k = arg;
    if (e[0] == 0)
        return 3;
    if (e[0] == 0xE5 || e[11] == ATTR_LFN || (e[11] & ATTR_VOL))
        return 0;
    if (e[0] == '.' && (e[1] == ' ' || (e[1] == '.' && e[2] == ' ')))
        return 0;
    k->empty = false;
    return 3;
}

int fat32_rmdir(struct fat32 *fs, const char *path)
{
    struct found f;
    int r = lookup_path(fs, path, &f);
    if (r)
        return r;
    if (!(f.attr & ATTR_DIR))
        return FAT_E_EXIST;
    if (!valid_clus(fs, f.cluster) || f.cluster == fs->root_cluster)
        return FAT_E_IO;
    struct emptyck k = { true };
    r = walk_dir(fs, f.cluster, empty_cb, &k, NULL);
    if (r < 0)
        return r;
    if (!k.empty)
        return FAT_E_NOTEMPTY;
    if ((r = remove_found(fs, &f, true)))
        return r;
    return cache_flush(fs);
}

int fat32_rename(struct fat32 *fs, const char *from, const char *to)
{
    struct found src, dst;
    int r = lookup_path(fs, from, &src);
    if (r)
        return r;
    uint32_t todir, fromdir;
    char leaf[256], fleaf[256];
    if ((r = resolve_parent(fs, to, &todir, leaf, sizeof leaf)))
        return r;
    if ((r = resolve_parent(fs, from, &fromdir, fleaf, sizeof fleaf)))
        return r;
    if (!fat32_name_ok(leaf))
        return FAT_E_NAME;
    r = find_in(fs, todir, leaf, &dst);
    if (r == 0) {
        /* Only a change of case of the same entry is allowed over itself. */
        if (dst.ent_lba != src.ent_lba || dst.ent_off != src.ent_off)
            return FAT_E_EXIST;
    } else if (r != FAT_E_NOENT) {
        return r;
    }
    bool is_dir = (src.attr & ATTR_DIR) != 0;
    if (is_dir) {
        /* not into itself or a descendant: walk up from todir via ".." */
        uint32_t c = todir;
        for (int depth = 0; depth < 64 && c != fs->root_cluster; depth++) {
            if (c == src.cluster)
                return FAT_E_NAME;
            struct found up_;
            if (find_in(fs, c, "..", &up_))
                break;
            c = up_.cluster ? up_.cluster : fs->root_cluster;
        }
    }
    uint8_t tmpl[32];
    uint8_t sec[512];
    if (dread(&fs->dev, src.ent_lba, 1, sec))
        return FAT_E_IO;
    memcpy(tmpl, sec + src.ent_off, 32);
    /* The new entry first, then the old one goes: a cut in between leaves
     * two names for the same data, never none. */
    if ((r = create_entry(fs, todir, leaf, src.attr, src.cluster, src.size, tmpl)))
        return r;
    /* Entries never move, so `src` still names the old slots (also for a
     * change of case only, where a lookup could find the new entry). */
    if ((r = remove_found(fs, &src, false)))
        return r;
    if (is_dir && todir != fromdir && valid_clus(fs, src.cluster)) {
        /* ".." of the moved directory names its new parent */
        uint8_t ds[512];
        uint64_t lba = clus_lba(fs, src.cluster);
        if (dread(&fs->dev, lba, 1, ds))
            return FAT_E_IO;
        if (ds[32] == '.' && ds[33] == '.') {
            uint32_t pc = todir == fs->root_cluster ? 0 : todir;
            wr16(ds + 32 + 20, (uint16_t)(pc >> 16));
            wr16(ds + 32 + 26, (uint16_t)pc);
            if (dwrite(&fs->dev, lba, 1, ds))
                return FAT_E_IO;
        }
    }
    return cache_flush(fs);
}

/* FSInfo's free count is only a hint, and other systems leave it stale
 * (found with pyfatfs in tools/storage2_test.py): count the FAT. */
int fat32_count_free(struct fat32 *fs)
{
    uint32_t nfree = 0;
    for (uint32_t c = 2; c < fs->clusters + 2; c++) {
        uint32_t v;
        int r = fat_get(fs, c, &v);
        if (r)
            return r;
        nfree += v == 0;
    }
    fs->free_count = nfree;
    return 0;
}

/* Volume label: the root directory's label entry, else the boot sector's. */
struct labelck {
    char *out;
    bool hit;
};
static int label_cb(struct fat32 *fs, uint8_t *e, uint64_t lba, uint32_t off, void *arg)
{
    (void)fs;
    (void)lba;
    (void)off;
    struct labelck *k = arg;
    if (e[0] == 0)
        return 3;
    if (e[0] != 0xE5 && e[11] != ATTR_LFN && (e[11] & (ATTR_VOL | ATTR_DIR)) == ATTR_VOL) {
        memcpy(k->out, e, 11);
        k->out[11] = 0;
        k->hit = true;
        return 3;
    }
    return 0;
}

void fat32_label(struct fat32 *fs, char out[12])
{
    struct labelck k = { out, false };
    if (walk_dir(fs, fs->root_cluster, label_cb, &k, NULL) < 0 || !k.hit)
        memcpy(out, fs->label, 12);
    for (int i = 10; i >= 0 && (out[i] == ' ' || out[i] == 0); i--)
        out[i] = 0;
    out[11] = 0;
    if (!strcmp(out, "NO NAME"))
        out[0] = 0;
}
