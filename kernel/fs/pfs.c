/* Aurora persistent filesystem core (see fs/pfs.h for the design). */
#include "fs/pfs.h"
#include "kalloc.h"
#include "lib.h"

#define SB_MAGIC "AURPFS01"
#define CAT_MAGIC 0x4C544143u /* "CATL" */
#define AUX_MAGIC 0x33585541u /* "AUX3" */
#define ENTRY_HDR 16u
#define ENTRY_META 20u /* v2: u16 mode, u16 0, u32 uid, u32 gid, u64 mtime */
#define CAT_FLAG_META 1u
#define AUX_HDR 20u
#define AUX_QUOTA 16u
#define AUX_SNAP 80u

/* Superblock (first 64 bytes of a superblock block, rest zero):
 *   0  char[8] magic   8 u32 version   12 u32 block_size
 *  16 u64 generation  24 u64 total_blocks
 *  32 u32 cat_start   36 u32 cat_blocks  40 u32 cat_bytes  44 u32 cat_crc
 *  48 u32 entry_count 52 u32 aux_start   56 u32 aux_bytes  60 u32 sb_crc (bytes 0..59)
 * (52/56 were reserved, written as zero, before format 3.)
 * Catalog: u32 magic, u32 count, then entries:
 *   u8 type, u8 flags, u16 path_len, u32 size, u32 start, u32 crc, path bytes,
 *   and when flags & 1 (written by 0.6 and later) ENTRY_META bytes of metadata.
 * Catalogs without the flag (0.3-0.5) load with default metadata and gain
 * it on the next commit. 1.0e: the superblock version is the format
 * version (PFS_VERSION, see fs/pfs.h); commits write it, mount accepts
 * PFS_VERSION_MIN..PFS_VERSION and refuses anything newer without writing.
 * 1.7 aux table (format 3), present when aux_bytes != 0:
 *   0 u32 magic "AUX3"  4 u32 crc (of the table with this field zero)
 *   8 u32 nquota  12 u32 nsnap  16 u32 next_snap_id
 *   nquota x { u32 uid, u32 0, u64 limit_bytes }
 *   nsnap  x { u32 id, u32 0, u64 generation, i64 time, u32 cat_start,
 *              u32 cat_blocks, u32 cat_bytes, u32 cat_crc, u32 count,
 *              u32 0, char name[32] } */

static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t get64(const uint8_t *p) { return (uint64_t)get32(p) | (uint64_t)get32(p + 4) << 32; }

static bool bit(const uint8_t *m, uint64_t b) { return (m[b / 8] >> (b % 8)) & 1; }
static void setbit(uint8_t *m, uint64_t b) { m[b / 8] |= (uint8_t)(1u << (b % 8)); }

const char *pfs_strerror(int err)
{
    switch (err) {
    case PFS_OK: return "ok";
    case PFS_E_IO: return "disk I/O error";
    case PFS_E_NOSPC: return "disk full";
    case PFS_E_CORRUPT: return "filesystem corrupt";
    case PFS_E_TOOMANY: return "too many files";
    case PFS_E_SMALL: return "disk too small";
    case PFS_E_NOMEM: return "out of memory";
    case PFS_E_VERSION: return "written by a newer Aurora (format version unknown)";
    case PFS_E_EXIST: return "name already exists";
    case PFS_E_NOENT: return "no such snapshot";
    case PFS_E_NAME: return "invalid name";
    default: return "unknown error";
    }
}

static uint32_t blocks_for(uint64_t bytes) { return (uint32_t)((bytes + PFS_BLOCK - 1) / PFS_BLOCK); }
static size_t mapbytes(const struct pfs *fs) { return (size_t)((fs->nblocks + 7) / 8); }

/* Finds `count` contiguous blocks free in both bitmaps and marks them pending. */
static int alloc_extent(struct pfs *fs, uint32_t count, uint32_t *start)
{
    if (count == 0) {
        *start = 0;
        return PFS_OK;
    }
    uint64_t run = 0;
    for (uint64_t b = 2; b < fs->nblocks; b++) {
        run = (bit(fs->committed, b) || bit(fs->pending, b)) ? 0 : run + 1;
        if (run == count) {
            uint64_t first = b + 1 - count;
            for (uint64_t k = first; k <= b; k++)
                setbit(fs->pending, k);
            *start = (uint32_t)first;
            return PFS_OK;
        }
    }
    return PFS_E_NOSPC;
}

static int write_bytes(struct pfs *fs, uint32_t start, const uint8_t *data, uint64_t len)
{
    for (uint32_t i = 0; i < blocks_for(len); i++) {
        uint64_t off = (uint64_t)i * PFS_BLOCK;
        uint64_t n = MIN((uint64_t)PFS_BLOCK, len - off);
        memset(fs->buf, 0, PFS_BLOCK);
        memcpy(fs->buf, data + off, n);
        if (fs->dev->write(fs->dev->ctx, start + i, fs->buf))
            return PFS_E_IO;
        fs->stats.blocks_written++;
    }
    return PFS_OK;
}

static int read_bytes(struct pfs *fs, uint32_t start, uint8_t *data, uint64_t len)
{
    for (uint32_t i = 0; i < blocks_for(len); i++) {
        uint64_t off = (uint64_t)i * PFS_BLOCK;
        if ((uint64_t)start + i >= fs->nblocks)
            return PFS_E_CORRUPT;
        if (fs->dev->read(fs->dev->ctx, start + i, fs->buf))
            return PFS_E_IO;
        memcpy(data + off, fs->buf, MIN((uint64_t)PFS_BLOCK, len - off));
    }
    return PFS_OK;
}

static void encode_sb(struct pfs *fs, uint8_t *b, uint64_t gen, uint32_t cs, uint32_t cb, uint32_t cbytes, uint32_t ccrc,
                      uint32_t count, uint32_t aux_start, uint32_t aux_bytes)
{
    memset(b, 0, PFS_BLOCK);
    memcpy(b, SB_MAGIC, 8);
    put32(b + 8, PFS_VERSION);
    put32(b + 12, PFS_BLOCK);
    put64(b + 16, gen);
    put64(b + 24, fs->nblocks);
    put32(b + 32, cs);
    put32(b + 36, cb);
    put32(b + 40, cbytes);
    put32(b + 44, ccrc);
    put32(b + 48, count);
    put32(b + 52, aux_start);
    put32(b + 56, aux_bytes);
    put32(b + 60, crc32(b, 60));
}

struct sb {
    bool valid;
    bool newer; /* intact superblock of a format version above PFS_VERSION */
    uint32_t version;
    uint64_t gen;
    uint32_t cat_start, cat_blocks, cat_bytes, cat_crc, count;
    uint32_t aux_start, aux_bytes;
};

static struct sb decode_sb(uint64_t nblocks, const uint8_t *b)
{
    struct sb s;
    memset(&s, 0, sizeof s);
    if (memcmp(b, SB_MAGIC, 8) || crc32(b, 60) != get32(b + 60))
        return s;
    s.version = get32(b + 8);
    if (s.version > PFS_VERSION) {
        s.newer = true;
        return s;
    }
    if (s.version < PFS_VERSION_MIN || get32(b + 12) != PFS_BLOCK)
        return s;
    s.gen = get64(b + 16);
    s.cat_start = get32(b + 32);
    s.cat_blocks = get32(b + 36);
    s.cat_bytes = get32(b + 40);
    s.cat_crc = get32(b + 44);
    s.count = get32(b + 48);
    if (s.version >= 3) {
        s.aux_start = get32(b + 52);
        s.aux_bytes = get32(b + 56);
    }
    uint64_t total = get64(b + 24);
    if (total != nblocks || s.count > PFS_MAX_ENTRIES || s.cat_blocks != blocks_for(s.cat_bytes) ||
        s.cat_start < 2 || (uint64_t)s.cat_start + s.cat_blocks > nblocks || s.cat_bytes < 8)
        return s;
    if (s.aux_bytes && (s.aux_start < 2 || s.aux_bytes < AUX_HDR || s.aux_bytes > 64u * 1024u ||
                        (uint64_t)s.aux_start + blocks_for(s.aux_bytes) > nblocks))
        return s;
    if (!s.aux_bytes)
        s.aux_start = 0;
    s.valid = true;
    return s;
}

/* ---- catalogs ----------------------------------------------------------------- */

typedef int (*cat_fn)(void *ctx, struct pfs_entry *e);

/* Walks a catalog already read into memory and validated (CRC, magic,
 * count). Calls fn for each entry with its extent checked against the
 * disk size. PFS_E_CORRUPT for a malformed entry; a negative value from
 * fn stops the walk and is returned. */
static int walk_catalog(uint64_t nblocks, const uint8_t *cat, uint32_t bytes, uint32_t count, struct pfs_entry *ent,
                        cat_fn fn, void *ctx)
{
    size_t off = 8;
    for (uint32_t i = 0; i < count; i++) {
        if (off + ENTRY_HDR > bytes)
            return PFS_E_CORRUPT;
        memset(ent, 0, sizeof *ent);
        ent->type = cat[off];
        uint8_t eflags = cat[off + 1];
        uint32_t pl = (uint32_t)cat[off + 2] | (uint32_t)cat[off + 3] << 8;
        ent->size = get32(cat + off + 4);
        ent->start = get32(cat + off + 8);
        ent->crc = get32(cat + off + 12);
        if ((ent->type != 1 && ent->type != 2) || pl == 0 || pl > PFS_MAX_PATH || off + ENTRY_HDR + pl > bytes ||
            ent->size > PFS_MAX_FILE)
            return PFS_E_CORRUPT;
        memcpy(ent->path, cat + off + ENTRY_HDR, pl);
        ent->path[pl] = '\0';
        if (strlen(ent->path) != pl)
            return PFS_E_CORRUPT; /* a NUL inside the path */
        off += ENTRY_HDR + pl;
        ent->mode = ent->type == 2 ? 0755 : 0644;
        if (eflags & CAT_FLAG_META) {
            if (off + ENTRY_META > bytes)
                return PFS_E_CORRUPT;
            ent->mode = (uint16_t)((cat[off] | cat[off + 1] << 8) & 07777);
            ent->uid = get32(cat + off + 4);
            ent->gid = get32(cat + off + 8);
            ent->mtime = (int64_t)get64(cat + off + 12);
            off += ENTRY_META;
        }
        if (ent->type == 1) {
            ent->nblocks = blocks_for(ent->size);
            if (ent->size && (ent->start < 2 || (uint64_t)ent->start + ent->nblocks > nblocks))
                return PFS_E_CORRUPT;
        } else {
            ent->size = 0;
        }
        int r = fn(ctx, ent);
        if (r < 0)
            return r;
    }
    return PFS_OK;
}

/* Reads and validates a catalog; *out is kmalloc'ed. */
static int load_catalog(struct pfs *fs, uint32_t start, uint32_t nb, uint32_t bytes, uint32_t crc, uint32_t count,
                        uint8_t **out)
{
    *out = NULL;
    if (bytes < 8 || nb != blocks_for(bytes) || start < 2 || (uint64_t)start + nb > fs->nblocks ||
        count > PFS_MAX_ENTRIES)
        return PFS_E_CORRUPT;
    uint8_t *cat = kmalloc(bytes);
    if (!cat)
        return PFS_E_NOMEM;
    int r = read_bytes(fs, start, cat, bytes);
    if (r == PFS_OK && (crc32(cat, bytes) != crc || get32(cat) != CAT_MAGIC || get32(cat + 4) != count))
        r = PFS_E_CORRUPT;
    if (r != PFS_OK) {
        kfree(cat);
        return r;
    }
    *out = cat;
    return PFS_OK;
}

static size_t catalog_size(const struct pfs_entry *e, size_t n)
{
    size_t sz = 8;
    for (size_t i = 0; i < n; i++)
        sz += ENTRY_HDR + strlen(e[i].path) + ENTRY_META;
    return sz;
}

/* ---- aux table ------------------------------------------------------------------ */

static size_t aux_size(const struct pfs *fs) { return AUX_HDR + fs->nquotas * AUX_QUOTA + fs->nsnaps * AUX_SNAP; }

static void encode_aux(const struct pfs *fs, uint8_t *a)
{
    size_t sz = aux_size(fs);
    memset(a, 0, sz);
    put32(a, AUX_MAGIC);
    put32(a + 8, fs->nquotas);
    put32(a + 12, fs->nsnaps);
    put32(a + 16, fs->next_snap_id);
    uint8_t *p = a + AUX_HDR;
    for (uint32_t i = 0; i < fs->nquotas; i++, p += AUX_QUOTA) {
        put32(p, fs->quotas[i].uid);
        put64(p + 8, fs->quotas[i].limit);
    }
    for (uint32_t i = 0; i < fs->nsnaps; i++, p += AUX_SNAP) {
        const struct pfs_snapshot *s = &fs->snaps[i];
        put32(p, s->id);
        put64(p + 8, s->generation);
        put64(p + 16, (uint64_t)s->time);
        put32(p + 24, s->cat_start);
        put32(p + 28, s->cat_blocks);
        put32(p + 32, s->cat_bytes);
        put32(p + 36, s->cat_crc);
        put32(p + 40, s->count);
        memcpy(p + 48, s->name, PFS_SNAP_NAME);
    }
    put32(a + 4, crc32(a, sz));
}

bool pfs_snapshot_name_ok(const char *name)
{
    size_t n = strlen(name);
    if (n == 0 || n >= PFS_SNAP_NAME || !strcmp(name, ".") || !strcmp(name, ".."))
        return false;
    for (size_t i = 0; i < n; i++) {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
              c == '-'))
            return false;
    }
    return true;
}

/* Parses an aux table into quotas/snaps (no allocation). */
static int decode_aux(uint64_t nblocks, const uint8_t *a, uint32_t bytes, struct pfs_quota *q, uint32_t *nq,
                      struct pfs_snapshot *sn, uint32_t *ns, uint32_t *next_id)
{
    if (bytes < AUX_HDR || get32(a) != AUX_MAGIC)
        return PFS_E_CORRUPT;
    uint32_t want = get32(a + 4);
    uint32_t c = crc32_update(0, a, 4);
    static const uint8_t zero4[4] = { 0, 0, 0, 0 };
    c = crc32_update(c, zero4, 4);
    c = crc32_update(c, a + 8, bytes - 8);
    if (c != want)
        return PFS_E_CORRUPT;
    uint32_t nquota = get32(a + 8), nsnap = get32(a + 12);
    if (nquota > PFS_MAX_QUOTAS || nsnap > PFS_MAX_SNAPSHOTS ||
        AUX_HDR + (uint64_t)nquota * AUX_QUOTA + (uint64_t)nsnap * AUX_SNAP != bytes)
        return PFS_E_CORRUPT;
    *next_id = get32(a + 16);
    const uint8_t *p = a + AUX_HDR;
    for (uint32_t i = 0; i < nquota; i++, p += AUX_QUOTA) {
        q[i].uid = get32(p);
        q[i].limit = get64(p + 8);
    }
    for (uint32_t i = 0; i < nsnap; i++, p += AUX_SNAP) {
        struct pfs_snapshot *s = &sn[i];
        memset(s, 0, sizeof *s);
        s->id = get32(p);
        s->generation = get64(p + 8);
        s->time = (int64_t)get64(p + 16);
        s->cat_start = get32(p + 24);
        s->cat_blocks = get32(p + 28);
        s->cat_bytes = get32(p + 32);
        s->cat_crc = get32(p + 36);
        s->count = get32(p + 40);
        memcpy(s->name, p + 48, PFS_SNAP_NAME);
        s->name[PFS_SNAP_NAME - 1] = 0;
        if (!pfs_snapshot_name_ok(s->name) || s->cat_start < 2 || s->cat_blocks != blocks_for(s->cat_bytes) ||
            (uint64_t)s->cat_start + s->cat_blocks > nblocks)
            return PFS_E_CORRUPT;
    }
    *nq = nquota;
    *ns = nsnap;
    return PFS_OK;
}

/* Marks a catalog's own blocks and its file extents in `map`. */
struct markctx {
    uint8_t *map;
};
static int mark_cb(void *ctx, struct pfs_entry *e)
{
    struct markctx *m = ctx;
    if (e->type == 1)
        for (uint32_t q = 0; q < e->nblocks; q++)
            setbit(m->map, (uint64_t)e->start + q);
    return 0;
}

/* Rebuilds fs->snapmap from the snapshots' catalogs on disk. */
static int rebuild_snapmap(struct pfs *fs)
{
    memset(fs->snapmap, 0, mapbytes(fs));
    struct pfs_entry *ent = kmalloc(sizeof *ent);
    if (!ent)
        return PFS_E_NOMEM;
    int rc = PFS_OK;
    for (uint32_t i = 0; i < fs->nsnaps; i++) {
        struct pfs_snapshot *s = &fs->snaps[i];
        for (uint32_t k = 0; k < s->cat_blocks; k++)
            setbit(fs->snapmap, (uint64_t)s->cat_start + k);
        uint8_t *cat;
        int r = load_catalog(fs, s->cat_start, s->cat_blocks, s->cat_bytes, s->cat_crc, s->count, &cat);
        if (r == PFS_E_IO || r == PFS_E_NOMEM) {
            rc = r;
            break;
        }
        if (r == PFS_OK) {
            struct markctx m = { fs->snapmap };
            r = walk_catalog(fs->nblocks, cat, s->cat_bytes, s->count, ent, mark_cb, &m);
            kfree(cat);
        }
        s->damaged = r != PFS_OK;
    }
    kfree(ent);
    return rc;
}

/* ---- commit ------------------------------------------------------------------- */

int pfs_commit(struct pfs *fs, struct pfs_entry *e, size_t n)
{
    if (n > PFS_MAX_ENTRIES)
        return PFS_E_TOOMANY;
    size_t mb = mapbytes(fs);
    memcpy(fs->pending, fs->snapmap, mb); /* blocks held by snapshots */
    setbit(fs->pending, 0);
    setbit(fs->pending, 1);
    /* Keep the extents of clean files; remember where dirty files will go. */
    uint32_t *new_start = kcalloc(n ? n : 1, sizeof(uint32_t));
    if (!new_start)
        return PFS_E_NOMEM;
    int r = PFS_OK;
    for (size_t i = 0; i < n; i++) {
        if (e[i].type == 1 && !e[i].dirty && e[i].size)
            for (uint32_t k = 0; k < e[i].nblocks; k++)
                setbit(fs->pending, (uint64_t)e[i].start + k);
    }
    /* The aux table keeps its extent unless it changed. */
    bool want_aux = fs->nquotas || fs->nsnaps;
    uint32_t aux_start = 0, aux_bytes = 0;
    if (want_aux && !fs->aux_dirty && fs->aux_bytes) {
        aux_start = fs->aux_start;
        aux_bytes = fs->aux_bytes;
        for (uint32_t k = 0; k < blocks_for(aux_bytes); k++)
            setbit(fs->pending, (uint64_t)aux_start + k);
    }
    for (size_t i = 0; i < n && r == PFS_OK; i++) {
        new_start[i] = e[i].start;
        if (e[i].type != 1 || !e[i].dirty)
            continue;
        if (e[i].size > PFS_MAX_FILE) {
            r = PFS_E_NOSPC;
            break;
        }
        r = alloc_extent(fs, blocks_for(e[i].size), &new_start[i]);
        if (r == PFS_OK)
            r = write_bytes(fs, new_start[i], e[i].data, e[i].size);
    }
    if (r == PFS_OK && want_aux && !aux_bytes) {
        aux_bytes = (uint32_t)aux_size(fs);
        uint8_t *a = kmalloc(aux_bytes);
        if (!a)
            r = PFS_E_NOMEM;
        if (r == PFS_OK) {
            encode_aux(fs, a);
            r = alloc_extent(fs, blocks_for(aux_bytes), &aux_start);
            if (r == PFS_OK)
                r = write_bytes(fs, aux_start, a, aux_bytes);
            kfree(a);
        }
    }
    /* Catalog */
    size_t cbytes = catalog_size(e, n);
    uint8_t *cat = r == PFS_OK ? kmalloc(cbytes) : NULL;
    if (r == PFS_OK && !cat)
        r = PFS_E_NOMEM;
    uint32_t cstart = 0;
    if (r == PFS_OK) {
        put32(cat, CAT_MAGIC);
        put32(cat + 4, (uint32_t)n);
        size_t off = 8;
        for (size_t i = 0; i < n; i++) {
            size_t pl = strlen(e[i].path);
            uint32_t crc = e[i].dirty ? crc32(e[i].data, e[i].size) : e[i].crc;
            cat[off] = e[i].type;
            cat[off + 1] = CAT_FLAG_META;
            cat[off + 2] = (uint8_t)pl;
            cat[off + 3] = (uint8_t)(pl >> 8);
            put32(cat + off + 4, e[i].type == 1 ? e[i].size : 0);
            put32(cat + off + 8, e[i].type == 1 ? new_start[i] : 0);
            put32(cat + off + 12, e[i].type == 1 ? crc : 0);
            memcpy(cat + off + ENTRY_HDR, e[i].path, pl);
            uint8_t *m = cat + off + ENTRY_HDR + pl;
            m[0] = (uint8_t)e[i].mode;
            m[1] = (uint8_t)(e[i].mode >> 8);
            m[2] = m[3] = 0;
            put32(m + 4, e[i].uid);
            put32(m + 8, e[i].gid);
            put64(m + 12, (uint64_t)e[i].mtime);
            off += ENTRY_HDR + pl + ENTRY_META;
        }
        r = alloc_extent(fs, blocks_for(cbytes), &cstart);
        if (r == PFS_OK)
            r = write_bytes(fs, cstart, cat, cbytes);
    }
    /* Barrier, then the superblock in the other slot, then another barrier. */
    if (r == PFS_OK && fs->dev->flush(fs->dev->ctx))
        r = PFS_E_IO;
    int slot = fs->slot ^ 1;
    uint32_t ccrc = r == PFS_OK ? crc32(cat, cbytes) : 0;
    if (r == PFS_OK) {
        encode_sb(fs, fs->buf, fs->generation + 1, cstart, blocks_for(cbytes), (uint32_t)cbytes, ccrc, (uint32_t)n,
                  aux_start, aux_bytes);
        if (fs->dev->write(fs->dev->ctx, (uint64_t)slot, fs->buf) || fs->dev->flush(fs->dev->ctx))
            r = PFS_E_IO;
        else
            fs->stats.blocks_written++;
    }
    if (r == PFS_OK) {
        fs->generation++;
        fs->disk_version = PFS_VERSION;
        fs->slot = slot;
        fs->cat_start = cstart;
        fs->cat_blocks = blocks_for(cbytes);
        fs->cat_bytes = (uint32_t)cbytes;
        fs->cat_crc = ccrc;
        fs->cat_count = (uint32_t)n;
        fs->aux_start = aux_start;
        fs->aux_bytes = aux_bytes;
        fs->aux_dirty = false;
        memcpy(fs->committed, fs->pending, mb);
        for (size_t i = 0; i < n; i++) {
            if (e[i].type == 1 && e[i].dirty) {
                e[i].crc = crc32(e[i].data, e[i].size);
                e[i].start = new_start[i];
                e[i].nblocks = blocks_for(e[i].size);
                e[i].dirty = false;
            }
        }
        fs->stats.commits++;
        fs->stats.generation = fs->generation;
        uint32_t used = 0;
        for (uint64_t b = 0; b < fs->nblocks; b++)
            used += bit(fs->committed, b);
        fs->stats.used_blocks = used;
    }
    if (cat)
        kfree(cat);
    kfree(new_start);
    return r;
}

static int format(struct pfs *fs)
{
    /* Generation 0 lives in "slot 1" so the first commit lands in slot 0. */
    fs->generation = 0;
    fs->slot = 1;
    memset(fs->committed, 0, mapbytes(fs));
    setbit(fs->committed, 0);
    setbit(fs->committed, 1);
    /* Invalidate both slots, then commit an empty catalog. */
    memset(fs->buf, 0, PFS_BLOCK);
    if (fs->dev->write(fs->dev->ctx, 0, fs->buf) || fs->dev->write(fs->dev->ctx, 1, fs->buf))
        return PFS_E_IO;
    return pfs_commit(fs, NULL, 0);
}

/* ---- mount -------------------------------------------------------------------- */

struct mountctx {
    struct pfs *fs;
    uint8_t *data;
    pfs_emit_fn emit;
    void *ctx;
};

static int mount_cb(void *ctx, struct pfs_entry *ent)
{
    struct mountctx *m = ctx;
    struct pfs *fs = m->fs;
    if (ent->type == 1) {
        for (uint32_t q = 0; q < ent->nblocks; q++)
            setbit(fs->committed, (uint64_t)ent->start + q);
        int rr = read_bytes(fs, ent->start, m->data, ent->size);
        if (rr == PFS_E_IO)
            return rr;
        if (rr != PFS_OK || crc32(m->data, ent->size) != ent->crc) {
            fs->stats.corrupt_files++;
            return 0; /* skip a damaged file, keep the rest */
        }
    }
    if (m->emit)
        m->emit(m->ctx, ent, ent->type == 1 ? m->data : NULL); /* a rejected entry is skipped */
    return 0;
}

int pfs_mount(struct pfs *fs, struct pfs_blockdev *dev, pfs_emit_fn emit, void *ctx, bool *formatted)
{
    memset(fs, 0, sizeof *fs);
    fs->dev = dev;
    fs->nblocks = dev->nblocks;
    if (formatted)
        *formatted = false;
    if (fs->nblocks < PFS_MIN_BLOCKS)
        return PFS_E_SMALL;
    size_t mb = mapbytes(fs);
    fs->committed = kzalloc(mb);
    fs->pending = kzalloc(mb);
    fs->snapmap = kzalloc(mb);
    fs->buf = kmalloc(PFS_BLOCK);
    if (!fs->committed || !fs->pending || !fs->snapmap || !fs->buf) {
        pfs_unmount(fs);
        return PFS_E_NOMEM;
    }
    struct sb s[2];
    bool any_magic = false;
    for (int i = 0; i < 2; i++) {
        if (dev->read(dev->ctx, (uint64_t)i, fs->buf)) {
            pfs_unmount(fs);
            return PFS_E_IO;
        }
        any_magic |= memcmp(fs->buf, SB_MAGIC, 8) == 0;
        s[i] = decode_sb(fs->nblocks, fs->buf);
    }
    /* A newer Aurora wrote this disk: falling back to an older slot would
     * let the next commit overwrite its state. Leave it alone. */
    if (s[0].newer || s[1].newer) {
        pfs_unmount(fs);
        return PFS_E_VERSION;
    }
    /* Try the newest valid superblock first, then the other one. */
    int order[2] = { 0, 1 };
    if (s[1].valid && (!s[0].valid || s[1].gen > s[0].gen)) {
        order[0] = 1;
        order[1] = 0;
    }
    for (int k = 0; k < 2; k++) {
        struct sb *b = &s[order[k]];
        if (!b->valid)
            continue;
        uint8_t *cat;
        int r = load_catalog(fs, b->cat_start, b->cat_blocks, b->cat_bytes, b->cat_crc, b->count, &cat);
        if (r == PFS_E_IO || r == PFS_E_NOMEM) {
            pfs_unmount(fs);
            return r;
        }
        if (r != PFS_OK)
            continue; /* this superblock's catalog is bad: fall back */
        /* 1.7: the aux table (quotas, snapshots) of that state. */
        fs->nquotas = fs->nsnaps = fs->next_snap_id = 0;
        if (b->aux_bytes) {
            uint8_t *a = kmalloc(b->aux_bytes);
            if (!a) {
                kfree(cat);
                pfs_unmount(fs);
                return PFS_E_NOMEM;
            }
            r = read_bytes(fs, b->aux_start, a, b->aux_bytes);
            if (r == PFS_OK)
                r = decode_aux(fs->nblocks, a, b->aux_bytes, fs->quotas, &fs->nquotas, fs->snaps, &fs->nsnaps,
                               &fs->next_snap_id);
            kfree(a);
            if (r == PFS_E_IO) {
                kfree(cat);
                pfs_unmount(fs);
                return r;
            }
            if (r != PFS_OK) {
                kfree(cat);
                fs->nquotas = fs->nsnaps = 0;
                continue;
            }
        }
        r = rebuild_snapmap(fs);
        if (r != PFS_OK) {
            kfree(cat);
            pfs_unmount(fs);
            return r;
        }
        memcpy(fs->committed, fs->snapmap, mb);
        setbit(fs->committed, 0);
        setbit(fs->committed, 1);
        for (uint32_t i = 0; i < b->cat_blocks; i++)
            setbit(fs->committed, (uint64_t)b->cat_start + i);
        for (uint32_t i = 0; i < blocks_for(b->aux_bytes); i++)
            setbit(fs->committed, (uint64_t)b->aux_start + i);
        struct mountctx mc = { fs, kmalloc(PFS_MAX_FILE), emit, ctx };
        struct pfs_entry *ent = kmalloc(sizeof *ent);
        if (!mc.data || !ent) {
            kfree(cat);
            if (mc.data) kfree(mc.data);
            if (ent) kfree(ent);
            pfs_unmount(fs);
            return PFS_E_NOMEM;
        }
        r = walk_catalog(fs->nblocks, cat, b->cat_bytes, b->count, ent, mount_cb, &mc);
        kfree(mc.data);
        kfree(ent);
        kfree(cat);
        if (r == PFS_E_IO) {
            pfs_unmount(fs);
            return r;
        }
        if (r != PFS_OK)
            continue;
        fs->generation = b->gen;
        fs->disk_version = b->version;
        fs->slot = order[k];
        fs->cat_start = b->cat_start;
        fs->cat_blocks = b->cat_blocks;
        fs->cat_bytes = b->cat_bytes;
        fs->cat_crc = b->cat_crc;
        fs->cat_count = b->count;
        fs->aux_start = b->aux_start;
        fs->aux_bytes = b->aux_bytes;
        fs->stats.mounts++;
        fs->stats.generation = fs->generation;
        fs->stats.total_blocks = (uint32_t)fs->nblocks;
        uint32_t used = 0;
        for (uint64_t q = 0; q < fs->nblocks; q++)
            used += bit(fs->committed, q);
        fs->stats.used_blocks = used;
        return PFS_OK;
    }
    /* No usable superblock. A blank disk is formatted; a disk that carries
     * Aurora superblocks but no readable state is left alone. */
    if (any_magic) {
        pfs_unmount(fs);
        return PFS_E_CORRUPT;
    }
    fs->nquotas = fs->nsnaps = 0;
    memset(fs->snapmap, 0, mb);
    int r = format(fs);
    if (r == PFS_OK && formatted)
        *formatted = true;
    fs->stats.total_blocks = (uint32_t)fs->nblocks;
    return r;
}

void pfs_unmount(struct pfs *fs)
{
    if (fs->committed)
        kfree(fs->committed);
    if (fs->pending)
        kfree(fs->pending);
    if (fs->snapmap)
        kfree(fs->snapmap);
    if (fs->buf)
        kfree(fs->buf);
    fs->committed = fs->pending = fs->snapmap = fs->buf = NULL;
}

/* ---- 1.7: snapshots and quotas ------------------------------------------------------ */

int pfs_snapshot_find(const struct pfs *fs, const char *name)
{
    for (uint32_t i = 0; i < fs->nsnaps; i++)
        if (!strcmp(fs->snaps[i].name, name))
            return (int)i;
    return -1;
}

int pfs_snapshot_create(struct pfs *fs, struct pfs_entry *e, size_t n, const char *name, int64_t time)
{
    if (!pfs_snapshot_name_ok(name))
        return PFS_E_NAME;
    if (pfs_snapshot_find(fs, name) >= 0)
        return PFS_E_EXIST;
    if (fs->nsnaps >= PFS_MAX_SNAPSHOTS)
        return PFS_E_TOOMANY;
    /* 1. the live state, committed: its catalog is what the snapshot keeps */
    int r = pfs_commit(fs, e, n);
    if (r)
        return r;
    struct pfs_snapshot *s = &fs->snaps[fs->nsnaps];
    memset(s, 0, sizeof *s);
    s->id = ++fs->next_snap_id;
    str_copy(s->name, name, sizeof s->name);
    s->generation = fs->generation;
    s->time = time;
    s->cat_start = fs->cat_start;
    s->cat_blocks = fs->cat_blocks;
    s->cat_bytes = fs->cat_bytes;
    s->cat_crc = fs->cat_crc;
    s->count = fs->cat_count;
    fs->nsnaps++;
    for (uint32_t k = 0; k < s->cat_blocks; k++)
        setbit(fs->snapmap, (uint64_t)s->cat_start + k);
    for (size_t i = 0; i < n; i++)
        if (e[i].type == 1)
            for (uint32_t k = 0; k < e[i].nblocks; k++)
                setbit(fs->snapmap, (uint64_t)e[i].start + k);
    fs->aux_dirty = true;
    /* 2. a commit that records it (the aux table is part of the state) */
    r = pfs_commit(fs, e, n);
    if (r) {
        fs->nsnaps--;
        fs->next_snap_id--;
        fs->aux_dirty = true;
        int rr = rebuild_snapmap(fs);
        return rr ? rr : r;
    }
    return PFS_OK;
}

int pfs_snapshot_delete(struct pfs *fs, struct pfs_entry *e, size_t n, const char *name)
{
    int idx = pfs_snapshot_find(fs, name);
    if (idx < 0)
        return PFS_E_NOENT;
    struct pfs_snapshot saved = fs->snaps[idx];
    for (uint32_t i = (uint32_t)idx; i + 1 < fs->nsnaps; i++)
        fs->snaps[i] = fs->snaps[i + 1];
    fs->nsnaps--;
    fs->aux_dirty = true;
    int r = rebuild_snapmap(fs);
    if (r == PFS_OK)
        r = pfs_commit(fs, e, n);
    if (r) {
        /* Put it back: the on-disk state still has it. */
        for (uint32_t i = fs->nsnaps; i > (uint32_t)idx; i--)
            fs->snaps[i] = fs->snaps[i - 1];
        fs->snaps[idx] = saved;
        fs->nsnaps++;
        rebuild_snapmap(fs);
    }
    return r;
}

struct walkctx {
    pfs_emit_fn emit;
    void *ctx;
};
static int snapwalk_cb(void *ctx, struct pfs_entry *e)
{
    struct walkctx *w = ctx;
    w->emit(w->ctx, e, NULL);
    return 0;
}

int pfs_snapshot_walk(struct pfs *fs, int idx, pfs_emit_fn emit, void *ctx)
{
    if (idx < 0 || (uint32_t)idx >= fs->nsnaps)
        return PFS_E_NOENT;
    struct pfs_snapshot *s = &fs->snaps[idx];
    uint8_t *cat;
    int r = load_catalog(fs, s->cat_start, s->cat_blocks, s->cat_bytes, s->cat_crc, s->count, &cat);
    if (r)
        return r;
    struct pfs_entry *ent = kmalloc(sizeof *ent);
    if (!ent) {
        kfree(cat);
        return PFS_E_NOMEM;
    }
    struct walkctx w = { emit, ctx };
    r = walk_catalog(fs->nblocks, cat, s->cat_bytes, s->count, ent, snapwalk_cb, &w);
    kfree(ent);
    kfree(cat);
    return r;
}

int pfs_read_extent(struct pfs *fs, const struct pfs_entry *e, uint8_t *buf)
{
    if (e->type != 1 || e->size > PFS_MAX_FILE)
        return PFS_E_CORRUPT;
    if (e->size && (e->start < 2 || (uint64_t)e->start + blocks_for(e->size) > fs->nblocks))
        return PFS_E_CORRUPT;
    int r = read_bytes(fs, e->start, buf, e->size);
    if (r)
        return r;
    return crc32(buf, e->size) == e->crc ? PFS_OK : PFS_E_CORRUPT;
}

int pfs_quota_set(struct pfs *fs, uint32_t uid, uint64_t limit)
{
    for (uint32_t i = 0; i < fs->nquotas; i++)
        if (fs->quotas[i].uid == uid) {
            if (limit) {
                fs->quotas[i].limit = limit;
            } else {
                fs->quotas[i] = fs->quotas[--fs->nquotas];
            }
            fs->aux_dirty = true;
            return PFS_OK;
        }
    if (!limit)
        return PFS_OK;
    if (fs->nquotas >= PFS_MAX_QUOTAS)
        return PFS_E_TOOMANY;
    fs->quotas[fs->nquotas++] = (struct pfs_quota){ uid, limit };
    fs->aux_dirty = true;
    return PFS_OK;
}

bool pfs_quota_get(const struct pfs *fs, uint32_t uid, uint64_t *limit)
{
    for (uint32_t i = 0; i < fs->nquotas; i++)
        if (fs->quotas[i].uid == uid) {
            *limit = fs->quotas[i].limit;
            return true;
        }
    return false;
}

/* ---- fsck ------------------------------------------------------------------------- */

/* 0.9e: offline consistency check (interface of branch roadmap-0.9). It
 * reads the committed superblock, catalog and every extent and reports
 * structural problems without changing the disk. 1.7 extends it to format
 * 3: the aux table, and each snapshot's catalog and extents. Each block
 * carries a tag: 1 for metadata (superblocks, catalogs, aux table), else a
 * value derived from the extent (start, length, CRC) that owns it. A block
 * claimed twice within one catalog, or by two different extents, or by
 * metadata and an extent, is an overlap. */
struct fsckctx {
    struct pfs *fs;
    struct pfs_fsck_report *rep;
    uint32_t *tag;
    uint8_t *seen; /* blocks claimed by the catalog being checked */
    uint8_t *data;
    bool live;
    int rc;
};

static uint32_t extent_tag(const struct pfs_entry *e)
{
    uint32_t t = crc32_update(e->crc, &e->start, sizeof e->start);
    t = crc32_update(t, &e->size, sizeof e->size);
    return t < 2 ? t + 2 : t;
}

static void claim_meta(struct fsckctx *c, uint32_t start, uint32_t nb)
{
    for (uint32_t i = 0; i < nb; i++) {
        uint64_t b = (uint64_t)start + i;
        if (b >= c->fs->nblocks)
            break;
        if (c->tag[b]) {
            c->rep->overlaps++;
            c->rep->errors++;
        }
        c->tag[b] = 1;
    }
}

static int fsck_cb(void *ctx, struct pfs_entry *e)
{
    struct fsckctx *c = ctx;
    if (e->type == 2) {
        if (c->live)
            c->rep->dirs++;
        return 0;
    }
    if (c->live)
        c->rep->files++;
    uint32_t t = extent_tag(e);
    bool shared = false;
    for (uint32_t q = 0; q < e->nblocks; q++) {
        uint64_t blk = (uint64_t)e->start + q;
        if (bit(c->seen, blk) || (c->tag[blk] && c->tag[blk] != t)) {
            c->rep->overlaps++; /* an extent overlaps another's blocks */
            c->rep->errors++;
        }
        shared |= c->tag[blk] == t;
        setbit(c->seen, blk);
        c->tag[blk] = t;
    }
    if (shared)
        return 0; /* the same extent was already read and checked */
    int rr = read_bytes(c->fs, e->start, c->data, e->size);
    if (rr == PFS_E_IO) {
        c->rc = PFS_E_IO;
        return PFS_E_IO;
    }
    if (rr != PFS_OK || crc32(c->data, e->size) != e->crc) {
        c->rep->bad_crc++;
        c->rep->errors++;
    }
    return 0;
}

static int fsck_catalog(struct fsckctx *c, uint32_t start, uint32_t nb, uint32_t bytes, uint32_t crc, uint32_t count,
                        struct pfs_entry *ent)
{
    uint8_t *cat;
    int r = load_catalog(c->fs, start, nb, bytes, crc, count, &cat);
    if (r == PFS_E_IO || r == PFS_E_NOMEM)
        return r;
    claim_meta(c, start, nb);
    if (r != PFS_OK) {
        c->rep->errors++;
        return PFS_OK;
    }
    memset(c->seen, 0, mapbytes(c->fs));
    r = walk_catalog(c->fs->nblocks, cat, bytes, count, ent, fsck_cb, c);
    kfree(cat);
    if (r == PFS_E_IO || r == PFS_E_NOMEM)
        return r;
    if (r != PFS_OK)
        c->rep->errors++;
    return PFS_OK;
}

int pfs_fsck(struct pfs_blockdev *dev, struct pfs_fsck_report *rep)
{
    struct pfs fs;
    memset(rep, 0, sizeof *rep);
    memset(&fs, 0, sizeof fs);
    fs.dev = dev;
    fs.nblocks = dev->nblocks;
    if (fs.nblocks < PFS_MIN_BLOCKS)
        return PFS_E_SMALL;
    struct fsckctx c;
    memset(&c, 0, sizeof c);
    c.fs = &fs;
    c.rep = rep;
    c.tag = kcalloc((size_t)fs.nblocks, sizeof(uint32_t));
    c.seen = kzalloc(mapbytes(&fs));
    c.data = kmalloc(PFS_MAX_FILE);
    fs.buf = kmalloc(PFS_BLOCK);
    struct pfs_entry *ent = kmalloc(sizeof *ent);
    struct pfs_snapshot *snaps = kcalloc(PFS_MAX_SNAPSHOTS, sizeof *snaps);
    struct pfs_quota *quotas = kcalloc(PFS_MAX_QUOTAS, sizeof *quotas);
    int rc = PFS_OK;
    if (!c.tag || !c.seen || !c.data || !fs.buf || !ent || !snaps || !quotas) {
        rc = PFS_E_NOMEM;
        goto out;
    }
    struct sb s[2];
    for (int i = 0; i < 2; i++) {
        if (dev->read(dev->ctx, (uint64_t)i, fs.buf)) {
            rc = PFS_E_IO;
            goto out;
        }
        s[i] = decode_sb(fs.nblocks, fs.buf);
        rep->sb_valid[i] = s[i].valid;
    }
    int sel = -1;
    if (s[0].valid && (!s[1].valid || s[0].gen >= s[1].gen))
        sel = 0;
    else if (s[1].valid)
        sel = 1;
    if (sel < 0) {
        rep->errors++;
        rc = PFS_E_CORRUPT;
        goto out;
    }
    struct sb *b = &s[sel];
    rep->slot = sel;
    rep->generation = b->gen;
    c.tag[0] = c.tag[1] = 1;
    /* aux table */
    uint32_t nq = 0, ns = 0, next_id = 0;
    if (b->aux_bytes) {
        claim_meta(&c, b->aux_start, blocks_for(b->aux_bytes));
        uint8_t *a = kmalloc(b->aux_bytes);
        if (!a) {
            rc = PFS_E_NOMEM;
            goto out;
        }
        int r = read_bytes(&fs, b->aux_start, a, b->aux_bytes);
        if (r == PFS_OK)
            r = decode_aux(fs.nblocks, a, b->aux_bytes, quotas, &nq, snaps, &ns, &next_id);
        kfree(a);
        if (r == PFS_E_IO) {
            rc = r;
            goto out;
        }
        if (r != PFS_OK) {
            rep->errors++;
            ns = 0;
        }
    }
    /* the live catalog, then every snapshot's */
    c.live = true;
    rc = fsck_catalog(&c, b->cat_start, b->cat_blocks, b->cat_bytes, b->cat_crc, b->count, ent);
    c.live = false;
    for (uint32_t i = 0; rc == PFS_OK && i < ns; i++) {
        rep->snapshots++;
        rc = fsck_catalog(&c, snaps[i].cat_start, snaps[i].cat_blocks, snaps[i].cat_bytes, snaps[i].cat_crc,
                          snaps[i].count, ent);
    }
    if (rc == PFS_OK && c.rc)
        rc = c.rc;
out:
    if (c.tag) kfree(c.tag);
    if (c.seen) kfree(c.seen);
    if (c.data) kfree(c.data);
    if (fs.buf) kfree(fs.buf);
    if (ent) kfree(ent);
    if (snaps) kfree(snaps);
    if (quotas) kfree(quotas);
    if (rc == PFS_OK && rep->errors == 0)
        return PFS_OK;
    return rc == PFS_OK ? PFS_E_CORRUPT : rc;
}
