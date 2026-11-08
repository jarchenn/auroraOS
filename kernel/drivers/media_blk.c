/* 1.7: removable media on block devices: automount at /media when a stick
 * appears, unmount when it disappears, safe eject (fs/media.h, D-1.7-1). */
#include "drivers/blkdev.h"
#include "fs/media.h"
#include "fs/vfs.h"
#include "core/log.h"
#include "lib.h"

static int fd_read(void *ctx, uint64_t lba, uint32_t n, void *buf) { return blk_read(ctx, lba, n, buf); }
static int fd_write(void *ctx, uint64_t lba, uint32_t n, const void *buf) { return blk_write(ctx, lba, n, buf); }
static int fd_flush(void *ctx) { return blk_flush(ctx); }

static bool try_mount(struct blkdev *c)
{
    if (!c->sectors || (c->flags & (BLK_GONE | BLK_EJECTED)) || vmount_owner_mounted(c))
        return false;
    struct fat_dev fd = { c, c->sectors, fd_read, fd_write, fd_flush };
    char name[64];
    int r = vmount_media(&fd, c, c->name, name, sizeof name);
    if (r != VFS_OK)
        return false;
    struct vmount_info vi;
    for (uint32_t i = 0; vmount_info(i, &vi) == VFS_OK; i++)
        if (!strcmp(vi.name, name)) {
            klog("media: %s mounted at /media/%s (%s%s, %u files, %u folders%s)", c->name, name, vi.type,
                 vi.readonly ? ", read-only" : "", vi.files, vi.dirs, vi.skipped ? ", some entries not shown" : "");
            TEST_EVENT("MEDIA_MOUNT dev=%s name=%s type=%s ro=%d files=%u dirs=%u skipped=%u", c->name, name, vi.type,
                       vi.readonly ? 1 : 0, vi.files, vi.dirs, vi.skipped);
        }
    return true;
}

void media_blk_attach(struct blkdev *disk)
{
    if (disk->parent)
        return;
    bool any_part = false, mounted = false;
    for (int i = 0; i < blkdev_count(); i++) {
        struct blkdev *p = blkdev_at(i);
        if (p->parent == disk && p->sectors && !(p->flags & BLK_GONE)) {
            any_part = true;
            mounted |= try_mount(p);
        }
    }
    if (!any_part)
        mounted = try_mount(disk);
    if (!mounted && !vmount_owner_mounted(disk))
        klog("media: %s: no FAT32, exFAT or ext2 file system found", disk->name);
}

void media_blk_gone(struct blkdev *disk)
{
    for (int i = 0; i < blkdev_count(); i++) {
        struct blkdev *p = blkdev_at(i);
        if (p == disk || p->parent == disk) {
            const char *n = vmount_name_of(p);
            if (n) {
                klog("media: /media/%s: device removed without ejecting", n);
                TEST_EVENT("MEDIA_GONE dev=%s name=%s", p->name, n);
            }
            vmount_media_gone(p);
        }
    }
}

int media_blk_eject(const char *name)
{
    void *owner = NULL;
    int r = vmount_media_eject(name, &owner);
    if (r != VFS_OK) {
        TEST_EVENT("MEDIA_EJECT name=%s ok=0 err=%d", name, r);
        return r;
    }
    struct blkdev *c = owner, *disk = c->parent ? c->parent : c;
    int fr = blk_flush(c);
    UNUSED(fr); /* only the test event reports it */
    /* The whole device is ejected when nothing else of it is mounted. */
    bool others = false;
    for (int i = 0; i < blkdev_count(); i++) {
        struct blkdev *p = blkdev_at(i);
        if ((p == disk || p->parent == disk) && vmount_owner_mounted(p))
            others = true;
    }
    if (!others) {
        if (disk->ops->eject)
            disk->ops->eject(disk);
        disk->flags |= BLK_EJECTED;
        for (int i = 0; i < blkdev_count(); i++)
            if (blkdev_at(i)->parent == disk)
                blkdev_at(i)->flags |= BLK_EJECTED;
    }
    klog("media: /media/%s ejected; %s can be removed safely", name, disk->name);
    TEST_EVENT("MEDIA_EJECT name=%s dev=%s ok=1 flush=%d", name, c->name, fr == 0 ? 1 : 0);
    return VFS_OK;
}

int media_blk_mount(const char *devname)
{
    struct blkdev *d = blkdev_find(devname);
    if (!d || !d->sectors || (d->flags & BLK_GONE))
        return VFS_ENOENT;
    if (vmount_owner_mounted(d))
        return VFS_EBUSY;
    d->flags &= ~BLK_EJECTED;
    return try_mount(d) ? VFS_OK : VFS_EINVAL;
}
