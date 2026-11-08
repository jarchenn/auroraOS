/* FAT32 formatting, directory creation and file writing (see fs/fat32.h).
 * Portable. */
#include "fs/fat32.h"
#include "lib.h"

#define EOC 0x0FFFFFFFu
#define ATTR_DIR 0x10
#define ATTR_ARCH 0x20
#define ATTR_LFN 0x0F
#define FIXED_DATE ((uint16_t)(((2026 - 1980) << 9) | (11 << 5) | 7)) /* 2026-11-07 */

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

static int dread(const struct fat_dev *d, uint64_t lba, uint32_t n, void *b) { return d->read(d->ctx, lba, n, b) ? FAT_E_IO : 0; }
static int dwrite(const struct fat_dev *d, uint64_t lba, uint32_t n, const void *b) { return d->write(d->ctx, lba, n, b) ? FAT_E_IO : 0; }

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
    e[11] = 0x08;
    wr16(e + 24, FIXED_DATE);
    return dwrite(d, root, 1, e);
}

/* ---- mount, FAT access ------------------------------------------------------------ */

/* A cluster number that addresses a data cluster of this volume. */
static bool cluster_ok(const struct fat32 *fs, uint32_t c) { return c >= 2 && c < fs->clusters + 2; }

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
    fs->spc = s[13];
    fs->reserved = rd16(s + 14);
    fs->nfats = s[16];
    fs->fat_sectors = rd32(s + 36);
    fs->root_cluster = rd32(s + 44);
    uint32_t total = rd32(s + 32);
    /* Everything below comes from the volume and is checked before use
     * (merge 0.8+0.9, found by the fat32 fuzz target): the layout must fit
     * in 32 bits and in the device, the FAT must be large enough for every
     * cluster, and the root and FSInfo must lie inside the volume, so no
     * cluster number taken from the disk can address a sector outside it. */
    uint64_t data_start = (uint64_t)fs->reserved + (uint64_t)fs->nfats * fs->fat_sectors;
    if (!fs->reserved || !fs->nfats || !fs->fat_sectors || total > d->sectors || data_start >= total)
        return FAT_E_NOFS;
    fs->data_start = (uint32_t)data_start;
    fs->clusters = (total - fs->data_start) / fs->spc;
    if (fs->clusters < 65525 || fs->clusters > 0x0FFFFFF5u ||
        (uint64_t)fs->fat_sectors * 128 < (uint64_t)fs->clusters + 2 || !cluster_ok(fs, fs->root_cluster))
        return FAT_E_NOFS;
    fs->next_free = 3;
    fs->free_count = 0xFFFFFFFFu;
    uint32_t fsi_sec = rd16(s + 48), bk = rd16(s + 50);
    fs->fsinfo_sec = fsi_sec >= 1 && fsi_sec < fs->reserved ? fsi_sec : 0;
    fs->fsinfo_backup = fs->fsinfo_sec && bk && bk + fsi_sec < fs->reserved ? bk + fsi_sec : 0;
    uint8_t fsi[512];
    if (fs->fsinfo_sec && !dread(d, fs->fsinfo_sec, 1, fsi) && rd32(fsi) == 0x41615252) {
        uint32_t nf = rd32(fsi + 492);
        if (nf >= 2 && nf < fs->clusters + 2)
            fs->next_free = nf;
        fs->free_count = rd32(fsi + 488);
    }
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
    if (dread(&fs->dev, fs->reserved + sec, 1, fs->cache))
        return FAT_E_IO;
    fs->cache_sec = sec;
    fs->cache_valid = true;
    return 0;
}

static int fat_get(struct fat32 *fs, uint32_t c, uint32_t *v)
{
    if (!cluster_ok(fs, c))
        return FAT_E_IO; /* never index the FAT with a number from the disk unchecked */
    int r = cache_load(fs, c / 128);
    if (r)
        return r;
    *v = rd32(fs->cache + (c % 128) * 4) & 0x0FFFFFFFu;
    return 0;
}

static int fat_set(struct fat32 *fs, uint32_t c, uint32_t v)
{
    if (!cluster_ok(fs, c))
        return FAT_E_IO;
    int r = cache_load(fs, c / 128);
    if (r)
        return r;
    uint8_t *p = fs->cache + (c % 128) * 4;
    wr32(p, (rd32(p) & 0xF0000000u) | (v & 0x0FFFFFFFu));
    fs->cache_dirty = true;
    return 0;
}

static int alloc_cluster(struct fat32 *fs, uint32_t *out)
{
    uint32_t start = fs->next_free;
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
    for (uint32_t guard = 0; cluster_ok(fs, c) && guard < fs->clusters; guard++) {
        uint32_t next;
        int r = fat_get(fs, c, &next);
        if (r || (r = fat_set(fs, c, 0)))
            return r;
        if (fs->free_count != 0xFFFFFFFFu)
            fs->free_count++;
        c = next;
    }
    return 0;
}

static uint64_t clus_lba(const struct fat32 *fs, uint32_t c) { return fs->data_start + (uint64_t)(c - 2) * fs->spc; }

/* ---- names ---------------------------------------------------------------------- */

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

static bool name_eq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if (up(*a) != up(*b))
            return false;
    return *a == *b;
}

static void short_to_str(const uint8_t *e, char *out)
{
    int k = 0;
    for (int i = 0; i < 8 && e[i] != ' '; i++)
        out[k++] = (char)e[i];
    if (e[8] != ' ') {
        out[k++] = '.';
        for (int i = 8; i < 11 && e[i] != ' '; i++)
            out[k++] = (char)e[i];
    }
    out[k] = 0;
}

static const int lfn_off[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };

/* ---- directories ------------------------------------------------------------------ */

struct found {
    uint32_t cluster;   /* first cluster of the entry */
    uint32_t size;
    uint8_t attr;
    uint64_t ent_lba;   /* where the short entry lives */
    uint32_t ent_off;
};

/* Calls cb for every 32-byte slot of a directory, in order. */
typedef int (*slot_fn)(struct fat32 *fs, uint8_t *e, uint64_t lba, uint32_t off, void *arg);

static int walk_dir(struct fat32 *fs, uint32_t dir, slot_fn cb, void *arg, bool *dirty_out)
{
    uint8_t sec[512];
    uint32_t c = dir;
    for (uint32_t guard = 0; guard < fs->clusters && cluster_ok(fs, c); guard++) {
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

struct lookup {
    const char *name;
    char lfn[261];
    uint8_t lfn_sum;
    int lfn_ok;
    struct found f;
    bool hit;
};

static int lookup_cb(struct fat32 *fs, uint8_t *e, uint64_t lba, uint32_t off, void *arg)
{
    (void)fs;
    struct lookup *l = arg;
    if (e[0] == 0)
        return 3; /* end of directory */
    if (e[0] == 0xE5) {
        l->lfn_ok = 0;
        return 0;
    }
    if (e[11] == ATTR_LFN) {
        int seq = e[0] & 0x1F;
        if (e[0] & 0x40) {
            memset(l->lfn, 0, sizeof l->lfn);
            l->lfn_sum = e[13];
            l->lfn_ok = seq;
        }
        if (seq < 1 || seq > 20 || e[13] != l->lfn_sum) {
            l->lfn_ok = 0;
            return 0;
        }
        for (int i = 0; i < 13; i++) {
            uint16_t ch = rd16(e + lfn_off[i]);
            int at = (seq - 1) * 13 + i;
            if (at < 260 && ch != 0xFFFF && ch)
                l->lfn[at] = ch < 128 ? (char)ch : '?';
        }
        return 0;
    }
    if (e[11] & 0x08) { /* volume label */
        l->lfn_ok = 0;
        return 0;
    }
    char sn[13];
    short_to_str(e, sn);
    bool match = name_eq(sn, l->name) || (l->lfn_ok && lfn_sum(e) == l->lfn_sum && name_eq(l->lfn, l->name));
    l->lfn_ok = 0;
    if (!match)
        return 0;
    l->f.cluster = (uint32_t)rd16(e + 20) << 16 | rd16(e + 26);
    l->f.size = rd32(e + 28);
    l->f.attr = e[11];
    l->f.ent_lba = lba;
    l->f.ent_off = off;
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

/* Finds `count` consecutive free slots; extends the directory if needed. */
static int free_slots(struct fat32 *fs, uint32_t dir, int count, uint64_t *lbas, uint32_t *offs)
{
    uint8_t sec[512];
    int run = 0;
    uint32_t c = dir, last = dir;
    for (uint32_t guard = 0; guard < fs->clusters && cluster_ok(fs, c); guard++) {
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
    /* Extend the directory by one zeroed cluster (count <= 21 slots fits in
     * a 512-byte cluster only together with the run carried over). */
    if (!cluster_ok(fs, last))
        return FAT_E_IO; /* the directory itself is not a valid cluster */
    uint32_t nc;
    int r = alloc_cluster(fs, &nc);
    if (r || (r = fat_set(fs, last, nc)))
        return r;
    memset(sec, 0, sizeof sec);
    for (uint32_t s = 0; s < fs->spc; s++)
        if (dwrite(&fs->dev, clus_lba(fs, nc) + s, 1, sec))
            return FAT_E_IO;
    for (uint32_t s = 0; s < fs->spc && run < count; s++)
        for (uint32_t off = 0; off < 512 && run < count; off += 32) {
            lbas[run] = clus_lba(fs, nc) + s;
            offs[run] = off;
            run++;
        }
    if (run < count) /* a long name larger than one new cluster: retry once */
        return free_slots(fs, dir, count, lbas, offs);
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

/* Creates a directory entry (with long-name entries when needed). */
static int create_entry(struct fat32 *fs, uint32_t dir, const char *name, uint8_t attr, uint32_t cluster,
                        uint32_t size)
{
    size_t nl = strlen(name);
    if (!nl || nl > 255)
        return FAT_E_NAME;
    for (size_t i = 0; i < nl; i++)
        if ((unsigned char)name[i] < 32 || strchr("\"*/:<>?\\|", name[i]))
            return FAT_E_NAME;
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
        for (int n = 1; n < 100; n++) {
            uint8_t cand[11];
            memcpy(cand, sn, 11);
            int at = k > (n < 10 ? 6 : 5) ? (n < 10 ? 6 : 5) : k;
            cand[at] = '~';
            if (n < 10) {
                cand[at + 1] = (uint8_t)('0' + n);
            } else {
                cand[at + 1] = (uint8_t)('0' + n / 10);
                cand[at + 2] = (uint8_t)('0' + n % 10);
            }
            char str[13];
            short_to_str(cand, str);
            struct found f;
            if (find_in(fs, dir, str, &f) == FAT_E_NOENT) {
                memcpy(sn, cand, 11);
                break;
            }
            if (n == 99)
                return FAT_E_NAME;
        }
        nlfn = (int)((nl + 12) / 13);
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
            size_t at = (size_t)(seq - 1) * 13 + (size_t)k;
            uint16_t ch = at < nl ? (uint8_t)name[at] : at == nl ? 0 : 0xFFFF;
            wr16(e + lfn_off[k], ch);
        }
        if ((r = put_slot(fs, lbas[i], offs[i], e)))
            return r;
    }
    uint8_t e[32];
    memset(e, 0, sizeof e);
    memcpy(e, sn, 11);
    e[11] = attr;
    wr16(e + 14, 0);
    wr16(e + 16, FIXED_DATE);
    wr16(e + 18, FIXED_DATE);
    wr16(e + 20, (uint16_t)(cluster >> 16));
    wr16(e + 22, 0);
    wr16(e + 24, FIXED_DATE);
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
    for (;;) {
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
        cur = f.cluster;
        p = slash + 1;
    }
}

static int make_dir(struct fat32 *fs, uint32_t parent, const char *name)
{
    uint32_t c;
    int r = alloc_cluster(fs, &c);
    if (r)
        return r;
    uint8_t sec[512];
    memset(sec, 0, sizeof sec);
    for (uint32_t s = 1; s < fs->spc; s++)
        if (dwrite(&fs->dev, clus_lba(fs, c) + s, 1, sec))
            return FAT_E_IO;
    /* "." and ".." */
    memset(sec, ' ', 11);
    sec[11] = ATTR_DIR;
    wr16(sec + 20, (uint16_t)(c >> 16));
    wr16(sec + 26, (uint16_t)c);
    wr16(sec + 24, FIXED_DATE);
    sec[0] = '.';
    memset(sec + 32, ' ', 11);
    sec[32] = '.';
    sec[33] = '.';
    sec[32 + 11] = ATTR_DIR;
    uint32_t pc = parent == fs->root_cluster ? 0 : parent;
    wr16(sec + 32 + 20, (uint16_t)(pc >> 16));
    wr16(sec + 32 + 26, (uint16_t)pc);
    wr16(sec + 32 + 24, FIXED_DATE);
    if (dwrite(&fs->dev, clus_lba(fs, c), 1, sec))
        return FAT_E_IO;
    return create_entry(fs, parent, name, ATTR_DIR, c, 0);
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
        p += n;
    }
    return 0;
}

int fat32_write_file(struct fat32 *fs, const char *path, const void *data, uint32_t len)
{
    uint32_t dir;
    char leaf[256];
    int r = resolve_parent(fs, path, &dir, leaf, sizeof leaf);
    if (r)
        return r;
    struct found old;
    r = find_in(fs, dir, leaf, &old);
    if (r && r != FAT_E_NOENT)
        return r;
    bool exists = r == 0;
    if (exists && (old.attr & ATTR_DIR))
        return FAT_E_EXIST;
    if (exists && (r = free_chain(fs, old.cluster)))
        return r;
    /* Allocate and write the data. */
    uint32_t bpc = fs->spc * 512, first = 0, prev = 0;
    const uint8_t *src = data;
    uint8_t sec[512];
    for (uint32_t done = 0; done < len; done += bpc) {
        uint32_t c;
        if ((r = alloc_cluster(fs, &c)))
            return r;
        if (prev && (r = fat_set(fs, prev, c)))
            return r;
        if (!first)
            first = c;
        prev = c;
        for (uint32_t s = 0; s < fs->spc; s++) {
            uint32_t at = done + s * 512;
            if (at >= len)
                memset(sec, 0, sizeof sec);
            else if (len - at < 512) {
                memset(sec, 0, sizeof sec);
                memcpy(sec, src + at, len - at);
            } else {
                memcpy(sec, src + at, 512);
            }
            if (dwrite(&fs->dev, clus_lba(fs, c) + s, 1, sec))
                return FAT_E_IO;
        }
    }
    if (exists) {
        uint8_t ds[512];
        if (dread(&fs->dev, old.ent_lba, 1, ds))
            return FAT_E_IO;
        uint8_t *e = ds + old.ent_off;
        wr16(e + 20, (uint16_t)(first >> 16));
        wr16(e + 26, (uint16_t)first);
        wr32(e + 28, len);
        if (dwrite(&fs->dev, old.ent_lba, 1, ds))
            return FAT_E_IO;
        return 0;
    }
    return create_entry(fs, dir, leaf, ATTR_ARCH, first, len);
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
    uint8_t *dst = buf, sec[512];
    uint32_t c = f.cluster, done = 0;
    while (done < f.size) {
        if (!cluster_ok(fs, c))
            return FAT_E_IO;
        for (uint32_t s = 0; s < fs->spc && done < f.size; s++) {
            if (dread(&fs->dev, clus_lba(fs, c) + s, 1, sec))
                return FAT_E_IO;
            uint32_t n = f.size - done < 512 ? f.size - done : 512;
            memcpy(dst + done, sec, n);
            done += n;
        }
        if ((r = fat_get(fs, c, &c)))
            return r;
    }
    *len = f.size;
    return 0;
}

int fat32_sync(struct fat32 *fs)
{
    int r = cache_flush(fs);
    if (r)
        return r;
    if (!fs->fsinfo_sec)
        return 0;
    uint8_t s[512];
    if (dread(&fs->dev, fs->fsinfo_sec, 1, s))
        return FAT_E_IO;
    if (rd32(s) == 0x41615252) {
        wr32(s + 488, fs->free_count);
        wr32(s + 492, fs->next_free);
        if (dwrite(&fs->dev, fs->fsinfo_sec, 1, s) ||
            (fs->fsinfo_backup && dwrite(&fs->dev, fs->fsinfo_backup, 1, s)))
            return FAT_E_IO;
    }
    return 0;
}
