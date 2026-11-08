/* Persistent filesystem: round trips, limits, corruption handling and
 * simulated power loss after every single block write of a commit. */
#include "harness.h"
#include "fs/pfs.h"
#include "lib.h"
#include <stdlib.h>

const char *t_suite = "pfs";

#define NB 256

struct memdev {
    uint8_t blocks[NB][PFS_BLOCK];
    long writes;
    long fail_after; /* writes allowed before "power loss"; -1 = never */
    bool torn;       /* the failing write lands half-written */
};

static struct memdev dev_a, dev_b;

static int md_read(void *ctx, uint64_t b, void *buf)
{
    struct memdev *m = ctx;
    if (b >= NB)
        return PFS_E_IO;
    memcpy(buf, m->blocks[b], PFS_BLOCK);
    return 0;
}

static int md_write(void *ctx, uint64_t b, const void *buf)
{
    struct memdev *m = ctx;
    if (b >= NB)
        return PFS_E_IO;
    if (m->fail_after >= 0 && m->writes >= m->fail_after) {
        if (m->torn && m->writes == m->fail_after)
            memcpy(m->blocks[b], buf, PFS_BLOCK / 2); /* half a block reached the disk */
        m->writes++;
        return PFS_E_IO; /* power is gone: nothing else is written */
    }
    memcpy(m->blocks[b], buf, PFS_BLOCK);
    m->writes++;
    return 0;
}

static int md_flush(void *ctx)
{
    struct memdev *m = ctx;
    return (m->fail_after >= 0 && m->writes >= m->fail_after) ? PFS_E_IO : 0;
}

static struct pfs_blockdev mkdev(struct memdev *m)
{
    struct pfs_blockdev d = { m, NB, md_read, md_write, md_flush };
    return d;
}

/* Mount collector */
struct seen {
    int n;
    char path[64][PFS_MAX_PATH + 1];
    uint8_t type[64];
    uint32_t size[64];
    uint32_t crc[64];
};

static int collect(void *ctx, const struct pfs_entry *e, const uint8_t *data)
{
    struct seen *s = ctx;
    if (s->n >= 64)
        return -1;
    str_copy(s->path[s->n], e->path, sizeof s->path[0]);
    s->type[s->n] = e->type;
    s->size[s->n] = e->size;
    s->crc[s->n] = data ? crc32(data, e->size) : 0;
    s->n++;
    return 0;
}

static int find(const struct seen *s, const char *path)
{
    for (int i = 0; i < s->n; i++)
        if (!strcmp(s->path[i], path))
            return i;
    return -1;
}

static struct pfs_entry ent(const char *path, uint8_t type, const char *data)
{
    struct pfs_entry e;
    memset(&e, 0, sizeof e);
    str_copy(e.path, path, sizeof e.path);
    e.type = type;
    e.data = (const uint8_t *)data;
    e.size = data ? (uint32_t)strlen(data) : 0;
    e.dirty = type == 1;
    return e;
}

TEST(format_commit_remount)
{
    memset(&dev_a, 0, sizeof dev_a);
    dev_a.fail_after = -1;
    struct pfs_blockdev d = mkdev(&dev_a);
    struct pfs fs;
    bool formatted;
    CHECK_EQ(pfs_mount(&fs, &d, NULL, NULL, &formatted), PFS_OK);
    CHECK(formatted);
    static char big[PFS_MAX_FILE];
    for (size_t i = 0; i < sizeof big; i++)
        big[i] = (char)('a' + i % 23);
    big[sizeof big - 1] = 0;
    struct pfs_entry e[4] = { ent("notes", 2, NULL), ent("notes/a.txt", 1, "hello disk"),
                              ent("notes/empty.txt", 1, ""), ent("big.bin", 1, big) };
    CHECK_EQ(pfs_commit(&fs, e, 4), PFS_OK);
    CHECK(!e[1].dirty);
    CHECK_EQ(fs.generation, 2);
    pfs_unmount(&fs);
    struct seen s = { 0 };
    CHECK_EQ(pfs_mount(&fs, &d, collect, &s, &formatted), PFS_OK);
    CHECK(!formatted);
    CHECK_EQ(s.n, 4);
    int i = find(&s, "notes/a.txt");
    CHECK(i >= 0);
    if (i >= 0) {
        CHECK_EQ(s.size[i], 10);
        CHECK_EQ(s.crc[i], crc32("hello disk", 10));
    }
    CHECK(find(&s, "notes") >= 0 && s.type[find(&s, "notes")] == 2);
    CHECK_EQ(s.size[find(&s, "big.bin")], PFS_MAX_FILE - 1);
    CHECK_EQ(s.size[find(&s, "notes/empty.txt")], 0);
    pfs_unmount(&fs);
}

/* State 1 -> state 2, with power lost after every possible number of writes. */
TEST(power_loss_at_every_write)
{
    memset(&dev_a, 0, sizeof dev_a);
    dev_a.fail_after = -1;
    struct pfs_blockdev d = mkdev(&dev_a);
    struct pfs fs;
    CHECK_EQ(pfs_mount(&fs, &d, NULL, NULL, NULL), PFS_OK);
    struct pfs_entry s1[3] = { ent("notes", 2, NULL), ent("notes/a.txt", 1, "version one of a"), ent("notes/b.txt", 1, "bbbb") };
    CHECK_EQ(pfs_commit(&fs, s1, 3), PFS_OK);
    pfs_unmount(&fs);
    memcpy(&dev_b, &dev_a, sizeof dev_a); /* disk image holding state 1 */

    /* State 2: a.txt rewritten, b.txt deleted, c.txt added. */
    long total_writes = 0;
    {
        memcpy(&dev_a, &dev_b, sizeof dev_a);
        dev_a.writes = 0;
        CHECK_EQ(pfs_mount(&fs, &d, NULL, NULL, NULL), PFS_OK);
        struct pfs_entry s2[3] = { ent("notes", 2, NULL), ent("notes/a.txt", 1, "VERSION TWO of a, longer"), ent("notes/c.txt", 1, "new file c") };
        s2[0].dirty = false;
        CHECK_EQ(pfs_commit(&fs, s2, 3), PFS_OK);
        total_writes = dev_a.writes;
        pfs_unmount(&fs);
    }
    CHECK(total_writes >= 4);
    int old_states = 0, new_states = 0;
    for (int torn = 0; torn < 2; torn++) {
        for (long k = 0; k <= total_writes; k++) {
            memcpy(&dev_a, &dev_b, sizeof dev_a);
            dev_a.writes = 0;
            dev_a.fail_after = -1;
            CHECK_EQ(pfs_mount(&fs, &d, NULL, NULL, NULL), PFS_OK);
            dev_a.fail_after = k;
            dev_a.torn = torn;
            struct pfs_entry s2[3] = { ent("notes", 2, NULL), ent("notes/a.txt", 1, "VERSION TWO of a, longer"), ent("notes/c.txt", 1, "new file c") };
            int r = pfs_commit(&fs, s2, 3);
            pfs_unmount(&fs);
            /* "Reboot": power back, mount whatever is on the disk. */
            dev_a.fail_after = -1;
            struct seen s = { 0 };
            CHECK_EQ(pfs_mount(&fs, &d, collect, &s, NULL), PFS_OK);
            pfs_unmount(&fs);
            int a = find(&s, "notes/a.txt"), b = find(&s, "notes/b.txt"), c = find(&s, "notes/c.txt");
            bool is_old = s.n == 3 && a >= 0 && b >= 0 && c < 0 && s.crc[a] == crc32("version one of a", 16);
            bool is_new = s.n == 3 && a >= 0 && b < 0 && c >= 0 && s.crc[a] == crc32("VERSION TWO of a, longer", 24);
            if (!(is_old || is_new)) {
                CHECK(is_old || is_new);
                fprintf(stderr, "    crash after %ld writes (torn=%d) gave a mixed state\n", k, torn);
            }
            if (r == PFS_OK)
                CHECK(is_new); /* a reported success is durable */
            old_states += is_old;
            new_states += is_new;
        }
    }
    CHECK(old_states > 0 && new_states > 0);
}

TEST(corruption_detected)
{
    memset(&dev_a, 0, sizeof dev_a);
    dev_a.fail_after = -1;
    struct pfs_blockdev d = mkdev(&dev_a);
    struct pfs fs;
    CHECK_EQ(pfs_mount(&fs, &d, NULL, NULL, NULL), PFS_OK);
    struct pfs_entry e[2] = { ent("x.txt", 1, "file x content"), ent("y.txt", 1, "file y content") };
    CHECK_EQ(pfs_commit(&fs, e, 2), PFS_OK);
    uint32_t xblock = e[0].start;
    pfs_unmount(&fs);
    /* Flip a byte inside x.txt's data: x is dropped, y survives. */
    dev_a.blocks[xblock][3] ^= 0x40;
    struct seen s = { 0 };
    CHECK_EQ(pfs_mount(&fs, &d, collect, &s, NULL), PFS_OK);
    CHECK(find(&s, "x.txt") < 0);
    CHECK(find(&s, "y.txt") >= 0);
    CHECK_EQ(fs.stats.corrupt_files, 1);
    pfs_unmount(&fs);
    /* Damage the newest superblock: the older generation is used instead. */
    memset(&dev_a, 0, sizeof dev_a);
    dev_a.fail_after = -1;
    CHECK_EQ(pfs_mount(&fs, &d, NULL, NULL, NULL), PFS_OK);
    struct pfs_entry g2[1] = { ent("gen.txt", 1, "two") };
    CHECK_EQ(pfs_commit(&fs, g2, 1), PFS_OK);
    struct pfs_entry g3[1] = { ent("gen.txt", 1, "three") };
    CHECK_EQ(pfs_commit(&fs, g3, 1), PFS_OK);
    int newest = fs.slot;
    pfs_unmount(&fs);
    dev_a.blocks[newest][20] ^= 1;
    memset(&s, 0, sizeof s);
    CHECK_EQ(pfs_mount(&fs, &d, collect, &s, NULL), PFS_OK);
    CHECK(find(&s, "gen.txt") >= 0 && s.size[find(&s, "gen.txt")] == 3);
    pfs_unmount(&fs);
    /* Both superblocks damaged but recognisable: refuse, never reformat. */
    dev_a.blocks[0][20] ^= 1;
    dev_a.blocks[1][20] ^= 1;
    if (newest == 0)
        dev_a.blocks[0][20] ^= 1, dev_a.blocks[0][21] ^= 1;
    bool formatted = true;
    CHECK_EQ(pfs_mount(&fs, &d, NULL, NULL, &formatted), PFS_E_CORRUPT);
    CHECK(!formatted);
}

TEST(space_limits)
{
    memset(&dev_a, 0, sizeof dev_a);
    dev_a.fail_after = -1;
    struct pfs_blockdev d = mkdev(&dev_a);
    struct pfs fs;
    CHECK_EQ(pfs_mount(&fs, &d, NULL, NULL, NULL), PFS_OK);
    static char big[PFS_MAX_FILE];
    memset(big, 'z', sizeof big - 1);
    big[sizeof big - 1] = 0;
    static struct pfs_entry e[16];
    static char names[16][16];
    for (int i = 0; i < 16; i++) {
        snprintf(names[i], sizeof names[i], "f%d", i);
        e[i] = ent(names[i], 1, big);
    }
    /* 16 files x 16 blocks + catalog do not fit in 254 data blocks. */
    CHECK_EQ(pfs_commit(&fs, e, 16), PFS_E_NOSPC);
    CHECK_EQ(fs.generation, 1); /* nothing committed */
    CHECK_EQ(pfs_commit(&fs, e, 6), PFS_OK);
    pfs_unmount(&fs);
    struct seen s = { 0 };
    CHECK_EQ(pfs_mount(&fs, &d, collect, &s, NULL), PFS_OK);
    CHECK_EQ(s.n, 6);
    /* Rewriting all 6 needs fresh blocks while the old copies stay live. */
    for (int i = 0; i < 6; i++)
        e[i].dirty = true;
    CHECK_EQ(pfs_commit(&fs, e, 6), PFS_OK);
    pfs_unmount(&fs);
    struct pfs_blockdev tiny = { &dev_a, 16, md_read, md_write, md_flush };
    CHECK_EQ(pfs_mount(&fs, &tiny, NULL, NULL, NULL), PFS_E_SMALL);
}

static void put32le(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

/* Rewrites the superblock in `slot` with another version and a valid CRC. */
static void set_sb_version(struct memdev *m, int slot, uint32_t version)
{
    put32le(m->blocks[slot] + 8, version);
    put32le(m->blocks[slot] + 60, crc32(m->blocks[slot], 60));
}

static uint32_t sb_version(const struct memdev *m, int slot)
{
    const uint8_t *p = m->blocks[slot] + 8;
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* 1.0e format versioning: v1 disks (0.3-0.8) mount and migrate forward;
 * a disk from a newer format is refused without a single write. */
TEST(format_versions)
{
    struct pfs fs;
    bool formatted;
    struct pfs_blockdev d = mkdev(&dev_a);

    /* A 0.3-era disk built by hand: superblock v1, catalog without the
     * metadata flag. */
    memset(&dev_a, 0, sizeof dev_a);
    dev_a.fail_after = -1;
    const char *text = "written by Aurora 0.3";
    uint8_t *cat = dev_a.blocks[2];
    put32le(cat, 0x4C544143u);
    put32le(cat + 4, 2);
    size_t off = 8;
    cat[off] = 2, cat[off + 1] = 0, cat[off + 2] = 4, cat[off + 3] = 0;
    memcpy(cat + off + 16, "docs", 4);
    off += 16 + 4;
    cat[off] = 1, cat[off + 1] = 0, cat[off + 2] = 12, cat[off + 3] = 0;
    put32le(cat + off + 4, (uint32_t)strlen(text));
    put32le(cat + off + 8, 3);
    put32le(cat + off + 12, crc32(text, strlen(text)));
    memcpy(cat + off + 16, "docs/old.txt", 12);
    off += 16 + 12;
    memcpy(dev_a.blocks[3], text, strlen(text));
    uint8_t *sb = dev_a.blocks[0];
    memcpy(sb, "AURPFS01", 8);
    put32le(sb + 8, 1);
    put32le(sb + 12, PFS_BLOCK);
    put32le(sb + 16, 3); /* generation */
    put32le(sb + 24, NB);
    put32le(sb + 32, 2);
    put32le(sb + 36, 1);
    put32le(sb + 40, (uint32_t)off);
    put32le(sb + 44, crc32(cat, off));
    put32le(sb + 48, 2);
    put32le(sb + 60, crc32(sb, 60));
    struct seen s = { 0 };
    CHECK_EQ(pfs_mount(&fs, &d, collect, &s, &formatted), PFS_OK);
    CHECK(!formatted);
    CHECK_EQ(fs.disk_version, 1);
    CHECK_EQ(s.n, 2);
    int i = find(&s, "docs/old.txt");
    CHECK(i >= 0 && s.crc[i] == crc32(text, strlen(text)));
    /* The next commit writes the current version (into slot 1). */
    struct pfs_entry e[2] = { ent("docs", 2, NULL), ent("docs/old.txt", 1, text) };
    e[1].dirty = false, e[1].start = 3, e[1].nblocks = 1, e[1].crc = crc32(text, strlen(text));
    CHECK_EQ(pfs_commit(&fs, e, 2), PFS_OK);
    CHECK_EQ(fs.disk_version, PFS_VERSION);
    CHECK_EQ(sb_version(&dev_a, 1), PFS_VERSION);
    CHECK_EQ(e[1].start, 3); /* the clean file kept its extent */
    pfs_unmount(&fs);
    memset(&s, 0, sizeof s);
    CHECK_EQ(pfs_mount(&fs, &d, collect, &s, &formatted), PFS_OK);
    CHECK_EQ(fs.disk_version, PFS_VERSION);
    CHECK_EQ(fs.generation, 4);
    i = find(&s, "docs/old.txt");
    CHECK(i >= 0 && s.crc[i] == crc32(text, strlen(text)));
    pfs_unmount(&fs);

    /* A 0.6-0.8 disk: metadata in the catalog, superblock still v1. */
    memset(&dev_a, 0, sizeof dev_a);
    dev_a.fail_after = -1;
    CHECK_EQ(pfs_mount(&fs, &d, NULL, NULL, &formatted), PFS_OK);
    CHECK(formatted);
    struct pfs_entry f[1] = { ent("a.txt", 1, "meta era") };
    f[0].mode = 0600;
    f[0].uid = 1000;
    CHECK_EQ(pfs_commit(&fs, f, 1), PFS_OK);
    int slot = fs.slot;
    pfs_unmount(&fs);
    set_sb_version(&dev_a, slot, 1);
    CHECK_EQ(pfs_mount(&fs, &d, NULL, NULL, &formatted), PFS_OK);
    CHECK_EQ(fs.disk_version, 1);
    CHECK_EQ(fs.slot, slot);
    pfs_unmount(&fs);

    /* A newer format in either slot: refused, nothing written, not formatted. */
    for (int which = 0; which < 2; which++) {
        set_sb_version(&dev_a, slot, which ? PFS_VERSION + 1 : 1);
        if (which == 0) {
            /* the other slot newer, the current one older */
            memcpy(dev_a.blocks[slot ^ 1], dev_a.blocks[slot], PFS_BLOCK);
            set_sb_version(&dev_a, slot ^ 1, 7);
        }
        static struct memdev snap;
        memcpy(&snap, &dev_a, sizeof snap);
        long w = dev_a.writes;
        CHECK_EQ(pfs_mount(&fs, &d, NULL, NULL, &formatted), PFS_E_VERSION);
        CHECK(!formatted);
        CHECK_EQ(dev_a.writes, w);
        CHECK(!memcmp(snap.blocks, dev_a.blocks, sizeof snap.blocks));
    }
    CHECK(strcmp(pfs_strerror(PFS_E_VERSION), "unknown error") != 0);
}

/* 0.9e: offline fsck finds nothing on a clean disk and reports a damaged
 * file block, an overlapping extent and a broken catalog. */
TEST(fsck_detects_damage)
{
    memset(&dev_a, 0, sizeof dev_a);
    dev_a.fail_after = -1;
    struct pfs_blockdev d = mkdev(&dev_a);
    struct pfs fs;
    bool formatted;
    struct pfs_fsck_report r;
    CHECK_EQ(pfs_fsck(&d, &r), PFS_E_CORRUPT); /* blank disk: no superblock */
    CHECK_EQ(pfs_mount(&fs, &d, NULL, NULL, &formatted), PFS_OK);
    struct pfs_entry e[3] = { ent("d", 2, NULL), ent("d/one", 1, "first file"), ent("d/two", 1, "second file") };
    CHECK_EQ(pfs_commit(&fs, e, 3), PFS_OK);
    pfs_unmount(&fs);
    CHECK_EQ(pfs_fsck(&d, &r), PFS_OK);
    CHECK_EQ(r.files, 2);
    CHECK_EQ(r.dirs, 1);
    CHECK_EQ(r.errors, 0);
    /* Damage one file's data block: a CRC error, nothing else. */
    uint8_t saved[PFS_BLOCK];
    memcpy(saved, dev_a.blocks[e[1].start], PFS_BLOCK);
    dev_a.blocks[e[1].start][0] ^= 0xFF;
    CHECK_EQ(pfs_fsck(&d, &r), PFS_E_CORRUPT);
    CHECK_EQ(r.bad_crc, 1);
    CHECK_EQ(r.overlaps, 0);
    memcpy(dev_a.blocks[e[1].start], saved, PFS_BLOCK);
    CHECK_EQ(pfs_fsck(&d, &r), PFS_OK);
    /* Make the second file's extent point at the first's block: overlap. */
    memset(&dev_b, 0, sizeof dev_b);
    dev_b.fail_after = -1;
    struct pfs_blockdev d2 = mkdev(&dev_b);
    CHECK_EQ(pfs_mount(&fs, &d2, NULL, NULL, &formatted), PFS_OK);
    struct pfs_entry f[2] = { ent("x", 1, "same"), ent("y", 1, "same") }; /* equal content, so CRCs match */
    CHECK_EQ(pfs_commit(&fs, f, 2), PFS_OK);
    f[1].start = f[0].start;
    f[1].dirty = false;
    f[0].dirty = false;
    CHECK_EQ(pfs_commit(&fs, f, 2), PFS_OK); /* writes a catalog with the shared extent */
    pfs_unmount(&fs);
    CHECK_EQ(pfs_fsck(&d2, &r), PFS_E_CORRUPT);
    CHECK(r.overlaps >= 1);
    /* Flip a byte in both superblocks: no valid superblock is left. */
    dev_a.blocks[0][20] ^= 1;
    dev_a.blocks[1][20] ^= 1;
    CHECK_EQ(pfs_fsck(&d, &r), PFS_E_CORRUPT);
    CHECK(!r.sb_valid[0] && !r.sb_valid[1]);
}

void run_tests(void)
{
    RUN(fsck_detects_damage);
    RUN(format_commit_remount);
    RUN(format_versions);
    RUN(power_loss_at_every_write);
    RUN(corruption_detected);
    RUN(space_limits);
}
