/* Block-device registry, GPT partitions and /dev/disk nodes (0.8d). */
#include "drivers/blkdev.h"
#include "core/devnode.h"
#include "core/boot.h"
#include "core/file.h"
#include "core/process.h"
#include "core/log.h"
#include "core/sched.h"
#include "fs/gpt.h"
#include "fs/pfs.h"
#include "memory/heap.h"
#include "abi/aurora_abi.h"
#include "lib.h"

static struct blkdev *devs[BLK_MAX];
static int ndevs;
static struct blkdev parts[BLK_MAX];
static int nparts;

int blkdev_count(void) { return ndevs; }
struct blkdev *blkdev_at(int i) { return i >= 0 && i < ndevs ? devs[i] : NULL; }

struct blkdev *blkdev_find(const char *name)
{
    for (int i = 0; i < ndevs; i++)
        if (!strcmp(devs[i]->name, name))
            return devs[i];
    return NULL;
}

static struct blkdev *root_of(struct blkdev *d, uint64_t *lba)
{
    while (d->parent) {
        *lba += d->start;
        d = d->parent;
    }
    return d;
}

static int xfer(struct blkdev *d, uint64_t lba, uint64_t count, void *buf, bool write)
{
    if (!count)
        return 0;
    if (lba + count < lba || lba + count > d->sectors)
        return -1;
    if (write && (d->flags & BLK_RO))
        return -1;
    uint64_t rl = lba;
    struct blkdev *r = root_of(d, &rl);
    if ((d->flags | r->flags) & BLK_GONE)
        return -1; /* 1.7: unplugged */
    uint8_t *p = buf;
    while (count) {
        uint32_t n = (uint32_t)MIN(count, (uint64_t)(r->max_sectors ? r->max_sectors : 8));
        int e = write ? r->ops->write(r, rl, n, p) : r->ops->read(r, rl, n, p);
        if (e) {
            d->errors++;
            if (d != r)
                r->errors++;
            return -1;
        }
        rl += n;
        p += (size_t)n * 512;
        count -= n;
    }
    if (write)
        d->writes++;
    else
        d->reads++;
    return 0;
}

int blk_read(struct blkdev *d, uint64_t lba, uint64_t count, void *buf) { return xfer(d, lba, count, buf, false); }
int blk_write(struct blkdev *d, uint64_t lba, uint64_t count, const void *buf) { return xfer(d, lba, count, (void *)buf, true); }

int blk_flush(struct blkdev *d)
{
    uint64_t lba = 0;
    struct blkdev *r = root_of(d, &lba);
    return r->ops->flush ? r->ops->flush(r) : 0;
}

/* ---- /dev/disk/<name> ------------------------------------------------------- */

static long node_read(void *ctx, struct file *f, uint64_t pos, void *buf, size_t len)
{
    UNUSED(f);
    struct blkdev *d = ctx;
    if ((pos | len) & 511)
        return AE_INVAL;
    uint64_t lba = pos / 512, n = len / 512;
    if (lba >= d->sectors)
        return 0;
    n = MIN(n, d->sectors - lba);
    return blk_read(d, lba, n, buf) ? AE_IO : (long)(n * 512);
}

static long node_write(void *ctx, struct file *f, uint64_t pos, const void *buf, size_t len)
{
    UNUSED(f);
    struct blkdev *d = ctx;
    if ((pos | len) & 511)
        return AE_INVAL;
    uint64_t lba = pos / 512, n = len / 512;
    if (lba >= d->sectors)
        return AE_RANGE;
    n = MIN(n, d->sectors - lba);
    return blk_write(d, lba, n, buf) ? AE_IO : (long)(n * 512);
}

static uint64_t node_size(void *ctx) { return ((struct blkdev *)ctx)->sectors * 512; }

static long node_ioctl(void *ctx, struct file *f, struct process *p, uint64_t req, uint64_t arg)
{
    UNUSED(f);
    struct blkdev *d = ctx;
    switch (req) {
    case AURORA_BLK_GETINFO: {
        struct aurora_blkinfo bi;
        memset(&bi, 0, sizeof bi);
        str_copy(bi.name, d->name, sizeof bi.name);
        str_copy(bi.model, d->model, sizeof bi.model);
        bi.sectors = d->sectors;
        bi.sector_size = 512;
        bi.flags = (d->flags & BLK_RO ? 1 : 0) | (d->flags & BLK_REMOVABLE ? 2 : 0) | (d->parent ? 4 : 0);
        if (d->parent) {
            str_copy(bi.parent, d->parent->name, sizeof bi.parent);
            bi.first_lba = d->start;
            memcpy(bi.type_guid, d->type_guid, 16);
            memcpy(bi.part_guid, d->part_guid, 16);
            if (gpt_guid_eq(d->part_guid, g_boot.boot_part_guid))
                bi.flags |= 8;
        }
        return copy_to_user(p, arg, &bi, sizeof bi);
    }
    case AURORA_BLK_FLUSH:
        return blk_flush(d) ? AE_IO : 0;
    case AURORA_BLK_RESCAN:
        return d->parent ? AE_INVAL : blkdev_rescan(d);
    default:
        return AE_NOTTY;
    }
}

static const struct dev8_ops node_ops = { .read = node_read, .write = node_write, .ioctl = node_ioctl, .size = node_size };

static void add_node(struct blkdev *d)
{
    char path[40];
    k_snprintf(path, sizeof path, "/dev/disk/%s", d->name);
    if (dev8_find(path) < 0)
        dev8_register(path, &node_ops, d, DEV8_ROOT_ONLY | DEV8_BLOCK);
}

/* ---- /dev/disks: one line per device ------------------------------------- */

static long list_read(void *ctx, struct file *f, uint64_t pos, void *buf, size_t len)
{
    UNUSED(ctx);
    UNUSED(f);
    char *t = kmalloc(4096);
    if (!t)
        return AE_NOMEM;
    size_t n = 0;
    for (int i = 0; i < ndevs && n < 3900; i++) {
        struct blkdev *d = devs[i];
        if (d->flags & BLK_GONE)
            continue;
        char g[37] = "-";
        if (d->parent)
            gpt_guid_format(d->type_guid, g);
        n += (size_t)k_snprintf(t + n, 4096 - n, "%s %llu %s %s %s\n", d->name, (unsigned long long)d->sectors,
                                d->parent ? d->parent->name : "-", g, d->model[0] ? d->model : "-");
    }
    long r = 0;
    if (pos < n) {
        r = (long)MIN((uint64_t)len, n - pos);
        memcpy(buf, t + pos, (size_t)r);
    }
    kfree(t);
    return r;
}

static const struct dev8_ops list_ops = { .read = list_read };

/* ---- partitions --------------------------------------------------------- */

static int gpt_rd(void *ctx, uint64_t lba, uint32_t count, void *buf) { return blk_read(ctx, lba, count, buf); }

static void scan(struct blkdev *disk)
{
    struct gpt_info *gi = kmalloc(sizeof *gi);
    if (!gi)
        return;
    int r = gpt_parse(gpt_rd, disk, disk->sectors, gi);
    /* Existing partitions of this disk are refreshed in place. */
    int idx = 0;
    if (r == GPT_OK) {
        klog("blk: %s: GPT with %d partition(s)%s", disk->name, gi->nparts,
             gi->used_backup ? " (primary header damaged: using the backup)" : "");
        for (int i = 0; i < gi->nparts; i++) {
            const struct gpt_part *gp = &gi->parts[i];
            char name[16];
            k_snprintf(name, sizeof name, "%sp%d", disk->name, i + 1);
            struct blkdev *p = blkdev_find(name);
            if (!p) {
                if (nparts >= BLK_MAX || ndevs >= BLK_MAX)
                    break;
                p = &parts[nparts++];
                memset(p, 0, sizeof *p);
                str_copy(p->name, name, sizeof p->name);
                devs[ndevs++] = p;
            }
            p->parent = disk;
            p->ops = disk->ops;
            p->start = gp->first_lba;
            p->sectors = gp->last_lba - gp->first_lba + 1;
            p->flags = (disk->flags & (BLK_RO | BLK_REMOVABLE)) | BLK_PARTITION;
            p->part_index = i + 1;
            memcpy(p->type_guid, gp->type, 16);
            memcpy(p->part_guid, gp->guid, 16);
            str_copy(p->model, gp->name, sizeof p->model);
            char g[37];
            gpt_guid_format(gp->type, g);
            klog("blk:   %s: LBA %llu-%llu (%llu MiB) type %s \"%s\"%s", name, (unsigned long long)gp->first_lba,
                 (unsigned long long)gp->last_lba, (unsigned long long)(p->sectors / 2048), g, gp->name,
                 gpt_guid_eq(gp->type, GPT_TYPE_AURORA) ? " [Aurora]" : gpt_guid_eq(gp->type, GPT_TYPE_ESP) ? " [ESP]" : "");
            TEST_EVENT("BLK_PART name=%s first=%llu sectors=%llu aurora=%d esp=%d", name,
                       (unsigned long long)gp->first_lba, (unsigned long long)p->sectors,
                       gpt_guid_eq(gp->type, GPT_TYPE_AURORA) ? 1 : 0, gpt_guid_eq(gp->type, GPT_TYPE_ESP) ? 1 : 0);
            add_node(p);
            idx = i + 1;
        }
    } else if (r == GPT_E_CORRUPT) {
        klog("blk: %s: GPT present but damaged (both copies); partitions not used", disk->name);
    } else if (r == GPT_E_NONE) {
        /* 1.7: USB sticks usually carry an MBR table */
        uint8_t *sec = kmalloc(512);
        struct mbr_part mp[4];
        int nm = sec && blk_read(disk, 0, 1, sec) == 0 ? mbr_parse(sec, disk->sectors, mp) : -1;
        if (nm > 0)
            klog("blk: %s: MBR with %d partition(s)", disk->name, nm);
        for (int i = 0; i < nm; i++) {
            char name[16];
            k_snprintf(name, sizeof name, "%sp%d", disk->name, mp[i].index);
            struct blkdev *p = blkdev_find(name);
            if (!p) {
                if (nparts >= BLK_MAX || ndevs >= BLK_MAX)
                    break;
                p = &parts[nparts++];
                memset(p, 0, sizeof *p);
                str_copy(p->name, name, sizeof p->name);
                devs[ndevs++] = p;
            }
            p->parent = disk;
            p->ops = disk->ops;
            p->start = mp[i].first_lba;
            p->sectors = mp[i].sectors;
            p->flags = (disk->flags & (BLK_RO | BLK_REMOVABLE)) | BLK_PARTITION;
            p->part_index = mp[i].index;
            memset(p->type_guid, 0, 16);
            memset(p->part_guid, 0, 16);
            k_snprintf(p->model, sizeof p->model, "MBR type %02x", mp[i].type);
            klog("blk:   %s: LBA %llu+%llu type %02x", name, (unsigned long long)mp[i].first_lba,
                 (unsigned long long)mp[i].sectors, mp[i].type);
            TEST_EVENT("BLK_PART name=%s first=%llu sectors=%llu mbr=%02x", name, (unsigned long long)mp[i].first_lba,
                       (unsigned long long)mp[i].sectors, mp[i].type);
            add_node(p);
            if (mp[i].index > idx)
                idx = mp[i].index;
        }
        if (sec)
            kfree(sec);
    }
    /* Partitions beyond the new table become empty. */
    for (int i = 0; i < ndevs; i++)
        if (devs[i]->parent == disk && devs[i]->part_index > idx)
            devs[i]->sectors = 0;
    kfree(gi);
}

int blkdev_rescan(struct blkdev *disk)
{
    scan(disk);
    return 0;
}

bool blkdev_register(struct blkdev *d)
{
    /* 1.7: a stick plugged in again reuses its driver slot: refresh it */
    for (int i = 0; i < ndevs; i++)
        if (devs[i] == d) {
            d->flags &= ~(BLK_GONE | BLK_EJECTED);
            for (int k = 0; k < ndevs; k++)
                if (devs[k]->parent == d)
                    devs[k]->flags &= ~(BLK_GONE | BLK_EJECTED);
            klog("blk: %s: %llu MiB \"%s\" (again)", d->name, (unsigned long long)(d->sectors / 2048), d->model);
            TEST_EVENT("BLK_DISK name=%s sectors=%llu model=%s", d->name, (unsigned long long)d->sectors, d->model);
            scan(d);
            if (d->flags & BLK_REMOVABLE)
                media_blk_attach(d);
            return true;
        }
    if (ndevs >= BLK_MAX)
        return false;
    static bool listed;
    if (!listed) {
        listed = true;
        dev8_register("/dev/disks", &list_ops, NULL, 0);
    }
    devs[ndevs++] = d;
    klog("blk: %s: %llu MiB \"%s\"%s%s", d->name, (unsigned long long)(d->sectors / 2048), d->model,
         (d->flags & BLK_RO) ? " read-only" : "", (d->flags & BLK_REMOVABLE) ? " removable" : "");
    TEST_EVENT("BLK_DISK name=%s sectors=%llu model=%s", d->name, (unsigned long long)d->sectors, d->model);
    add_node(d);
    scan(d);
    if (d->flags & BLK_REMOVABLE)
        media_blk_attach(d); /* 1.7: mount FAT32/exFAT/ext2 at /media */
    return true;
}

void blkdev_gone(struct blkdev *disk)
{
    disk->flags |= BLK_GONE;
    for (int i = 0; i < ndevs; i++)
        if (devs[i]->parent == disk)
            devs[i]->flags |= BLK_GONE;
    klog("blk: %s: removed", disk->name);
    TEST_EVENT("BLK_GONE name=%s", disk->name);
    media_blk_gone(disk);
}

/* ---- PFS view ---------------------------------------------------------------- */

static int pfs_rd(void *ctx, uint64_t block, void *buf) { return blk_read(ctx, block * 8, 8, buf) ? PFS_E_IO : 0; }
static int pfs_wr(void *ctx, uint64_t block, const void *buf) { return blk_write(ctx, block * 8, 8, buf) ? PFS_E_IO : 0; }
static int pfs_fl(void *ctx) { return blk_flush(ctx) ? PFS_E_IO : 0; }

struct pfs_blockdev *blkdev_pfs(struct blkdev *d)
{
    static struct pfs_blockdev views[4];
    static int nviews;
    if (nviews >= 4)
        return NULL;
    views[nviews] = (struct pfs_blockdev){ d, d->sectors / 8, pfs_rd, pfs_wr, pfs_fl };
    return &views[nviews++];
}
