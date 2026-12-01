/* 1.7 through the VFS: /media mounts (FAT32 image), hot-unplug with an
 * open file, safe eject; quotas per uid and snapshots on the persistent
 * /home (PFS on a simulated disk). */
#include "harness.h"
#include "fs/vfs.h"
#include "fs/pfs.h"
#include "fs/media.h"
#include "fs/mediafs.h"
#include "lib.h"
#include <stdlib.h>

const char *t_suite = "vfs_media";

/* ---- a FAT32 stick ------------------------------------------------------------------ */

#define SECT 70000
static uint8_t *stick;
static bool stick_gone;
static int s_rd(void *c, uint64_t lba, uint32_t n, void *buf)
{
    (void)c;
    if (stick_gone || lba + n > SECT)
        return -1;
    memcpy(buf, stick + lba * 512, (size_t)n * 512);
    return 0;
}
static int s_wr(void *c, uint64_t lba, uint32_t n, const void *buf)
{
    (void)c;
    if (stick_gone || lba + n > SECT)
        return -1;
    memcpy(stick + lba * 512, buf, (size_t)n * 512);
    return 0;
}
static int s_fl(void *c) { (void)c; return stick_gone ? -1 : 0; }
static struct fat_dev sdev = { NULL, SECT, s_rd, s_wr, s_fl };
static int owner_cookie;

/* ---- the PFS disk ---------------------------------------------------------------------- */

#define NB 1024
static uint8_t disk[NB][PFS_BLOCK];
static int rd(void *c, uint64_t b, void *buf) { (void)c; if (b >= NB) return PFS_E_IO; memcpy(buf, disk[b], PFS_BLOCK); return 0; }
static int wr(void *c, uint64_t b, const void *buf) { (void)c; if (b >= NB) return PFS_E_IO; memcpy(disk[b], buf, PFS_BLOCK); return 0; }
static int fl(void *c) { (void)c; return 0; }
static struct pfs_blockdev pdev = { NULL, NB, rd, wr, fl };

static int write_all(const char *path, const void *data, size_t len)
{
    int fd = vfs_open(path, VFS_O_WRITE | VFS_O_CREATE | VFS_O_TRUNC);
    if (fd < 0)
        return fd;
    int w = vfs_write(fd, data, len);
    int c = vfs_close(fd);
    return w < 0 ? w : c;
}

static int read_all(const char *path, char *buf, size_t cap)
{
    size_t len = 0;
    int r = vfs_read_file(path, buf, cap, &len);
    return r ? r : (int)len;
}

TEST(media_mount_and_use)
{
    memset(stick, 0, (size_t)SECT * 512);
    CHECK_EQ(fat32_format(&sdev, "MY STICK", 7, 0), FAT_OK);
    struct media_fs m;
    CHECK_EQ(media_mount(&m, &sdev), FAT_OK);
    CHECK_EQ(media_mkdir(&m, "/From Windows", 0), FAT_OK);
    CHECK_EQ(media_write(&m, "/From Windows/notes for Aurora.txt", "written elsewhere", 17, 0), FAT_OK);
    media_unmount(&m);
    stick_gone = false;
    vfs_init();
    char name[64];
    CHECK_EQ(vmount_media(&sdev, &owner_cookie, "usb0", name, sizeof name), VFS_OK);
    CHECK_STR(name, "MY STICK");
    struct vfs_stat st;
    CHECK_EQ(vfs_stat("/media/MY STICK", &st), VFS_OK);
    CHECK_EQ(st.type, VFS_DIR);
    char buf[256];
    CHECK_EQ(read_all("/media/MY STICK/From Windows/notes for Aurora.txt", buf, sizeof buf), 17);
    CHECK(!memcmp(buf, "written elsewhere", 17));
    /* writes, mkdir, rename, remove through the VFS reach the stick */
    CHECK_EQ(vfs_mkdir("/media/MY STICK/Aurora docs"), VFS_OK);
    CHECK_EQ(write_all("/media/MY STICK/Aurora docs/hello world.txt", "hello from Aurora", 17), VFS_OK);
    CHECK_EQ(write_all("/media/MY STICK/Aurora docs/HELLO WORLD.TXT", "x", 1), VFS_EEXIST); /* same name on FAT */
    CHECK_EQ(vfs_rename("/media/MY STICK/From Windows/notes for Aurora.txt", "/media/MY STICK/moved.txt"), VFS_OK);
    CHECK_EQ(vfs_remove("/media/MY STICK/From Windows"), VFS_OK);
    CHECK_EQ(vfs_rename("/media/MY STICK/moved.txt", "/home/moved.txt"), VFS_EXDEV);
    CHECK_EQ(vfs_remove("/media/MY STICK"), VFS_EINVAL);
    CHECK_EQ(vfs_mkdir("/media/other"), VFS_EROFS);
    CHECK_EQ(vfs_mkdir("/media/MY STICK/bad|name"), VFS_EINVAL);
    CHECK_EQ(vfs_mkdir("/home/no spaces here"), VFS_EINVAL); /* the rules elsewhere are unchanged */
    /* appending through two opens */
    int fd = vfs_open("/media/MY STICK/moved.txt", VFS_O_WRITE | VFS_O_APPEND);
    CHECK(fd >= 0);
    CHECK_EQ(vfs_write(fd, " + more", 7), 7);
    CHECK_EQ(vfs_close(fd), VFS_OK);
    struct vmount_info vi;
    CHECK_EQ(vmount_info(0, &vi), VFS_OK);
    CHECK_STR(vi.type, "fat32");
    CHECK_STR(vi.dev, "usb0");
    CHECK_EQ(vmount_info(1, &vi), VFS_ENOENT);
    /* eject: refused while open, then everything is on the stick */
    fd = vfs_open("/media/MY STICK/moved.txt", VFS_O_READ);
    void *owner = NULL;
    CHECK_EQ(vmount_media_eject("MY STICK", &owner), VFS_EBUSY);
    vfs_close(fd);
    CHECK_EQ(vmount_media_eject("MY STICK", &owner), VFS_OK);
    CHECK(owner == &owner_cookie);
    CHECK_EQ(vfs_stat("/media/MY STICK", &st), VFS_ENOENT);
    CHECK_EQ(media_mount(&m, &sdev), FAT_OK);
    uint32_t len = 0;
    CHECK_EQ(media_read(&m, "/moved.txt", buf, sizeof buf, &len), FAT_OK);
    CHECK(len == 24 && !memcmp(buf, "written elsewhere + more", 24));
    CHECK_EQ(media_read(&m, "/Aurora docs/hello world.txt", buf, sizeof buf, &len), FAT_OK);
    CHECK(len == 17 && !memcmp(buf, "hello from Aurora", 17));
    CHECK_EQ(media_stat(&m, "/From Windows", &(struct fat32_dirent){ 0 }), FAT_E_NOENT);
    media_unmount(&m);
}

TEST(media_hot_unplug)
{
    stick_gone = false;
    vfs_init();
    char name[64];
    CHECK_EQ(vmount_media(&sdev, &owner_cookie, "usb0", name, sizeof name), VFS_OK);
    char path[128];
    k_snprintf(path, sizeof path, "/media/%s/moved.txt", name);
    int fd = vfs_open(path, VFS_O_READ | VFS_O_WRITE);
    CHECK(fd >= 0);
    CHECK_EQ(vfs_write(fd, "partial", 7), 7);
    /* the stick is pulled with a file open and unsaved */
    stick_gone = true;
    vmount_media_gone(&owner_cookie);
    struct vfs_stat st;
    k_snprintf(path, sizeof path, "/media/%s", name);
    CHECK_EQ(vfs_stat(path, &st), VFS_ENOENT); /* gone from the namespace at once */
    char buf[64];
    CHECK_EQ(vfs_read(fd, buf, sizeof buf), 17); /* already-loaded data stays readable */
    CHECK_EQ(vfs_close(fd), VFS_EIO);            /* the write-back fails cleanly */
    CHECK(!vmount_owner_mounted(&owner_cookie));
    /* plugged in again: it mounts again */
    stick_gone = false;
    CHECK_EQ(vmount_media(&sdev, &owner_cookie, "usb0", name, sizeof name), VFS_OK);
    CHECK_STR(name, "MY STICK");
    vfs_init(); /* frees everything, also with a mount present */
}

TEST(quota_per_uid)
{
    memset(disk, 0, sizeof disk);
    vfs_init();
    bool formatted;
    CHECK_EQ(vfs_attach_persistent(&pdev, &formatted), VFS_OK);
    CHECK_EQ(vfs_mkdir("/home/alice"), VFS_OK);
    CHECK_EQ(vfs_chown("/home/alice", 1000, 1000), VFS_OK);
    uint64_t lim, used;
    CHECK_EQ(vfs_quota_get(1000, &lim, &used), VFS_ENOENT);
    CHECK_EQ(used, 0);
    CHECK_EQ(vfs_quota_set(1000, 12 * 1024), VFS_OK); /* three blocks */
    struct vfs_cred alice = { 1000, 1000, 0644 };
    static char data[20000];
    memset(data, 'q', sizeof data);
    int fd = vfs_open_as("/home/alice/a.bin", VFS_O_WRITE | VFS_O_CREATE, &alice);
    CHECK(fd >= 0);
    CHECK_EQ(vfs_write(fd, data, 8192), 8192);    /* 2 blocks */
    CHECK_EQ(vfs_write(fd, data, 4096), 4096);    /* 3 blocks: at the limit */
    CHECK_EQ(vfs_write(fd, data, 1), VFS_EDQUOT); /* a fourth block: refused */
    CHECK_EQ(vfs_close(fd), VFS_OK);
    struct vfs_stat st;
    CHECK_EQ(vfs_stat("/home/alice/a.bin", &st), VFS_OK);
    CHECK_EQ(st.size, 12288); /* nothing beyond the limit was written */
    fd = vfs_open_as("/home/alice/b.bin", VFS_O_WRITE | VFS_O_CREATE, &alice);
    CHECK_EQ(vfs_write(fd, data, 10), VFS_EDQUOT);
    CHECK_EQ(vfs_close(fd), VFS_OK);
    CHECK_EQ(vfs_quota_get(1000, &lim, &used), VFS_OK);
    CHECK_EQ(lim, 12 * 1024);
    CHECK_EQ(used, 12288);
    /* other users and root are not limited */
    CHECK_EQ(write_all("/home/root-file.bin", data, sizeof data), VFS_OK);
    /* shrinking frees room; the limit survives a restart */
    CHECK_EQ(vfs_truncate("/home/alice/a.bin", 100), VFS_OK);
    vfs_init();
    CHECK_EQ(vfs_attach_persistent(&pdev, &formatted), VFS_OK);
    CHECK(!formatted);
    CHECK_EQ(vfs_quota_get(1000, &lim, &used), VFS_OK);
    CHECK_EQ(lim, 12 * 1024);
    CHECK_EQ(used, 4096);
    fd = vfs_open_as("/home/alice/b.bin", VFS_O_WRITE | VFS_O_CREATE, &alice);
    CHECK_EQ(vfs_write(fd, data, 8000), 8000);
    CHECK_EQ(vfs_close(fd), VFS_OK);
    CHECK_EQ(vfs_write_file("/home/alice/b.bin", data, 20000), VFS_EDQUOT); /* replace over the limit */
    CHECK_EQ(vfs_stat("/home/alice/b.bin", &st), VFS_OK);
    CHECK_EQ(st.size, 8000); /* unchanged */
    CHECK_EQ(vfs_quota_set(1000, 0), VFS_OK);
    CHECK_EQ(vfs_quota_get(1000, &lim, &used), VFS_ENOENT);
    CHECK_EQ(vfs_write_file("/home/alice/b.bin", data, 20000), VFS_OK);
}

TEST(snapshot_restores_deleted_file)
{
    memset(disk, 0, sizeof disk);
    vfs_init();
    bool formatted;
    CHECK_EQ(vfs_attach_persistent(&pdev, &formatted), VFS_OK);
    CHECK_EQ(vfs_mkdir("/home/notes"), VFS_OK);
    CHECK_EQ(write_all("/home/notes/precious.txt", "do not lose me", 14), VFS_OK);
    CHECK_EQ(vfs_chown("/home/notes/precious.txt", 1000, 1000), VFS_OK);
    CHECK_EQ(vfs_chmod("/home/notes/precious.txt", 0600), VFS_OK);
    CHECK_EQ(vfs_snapshot_create("before-cleanup"), VFS_OK);
    CHECK_EQ(vfs_snapshot_create("before-cleanup"), VFS_EEXIST);
    CHECK_EQ(vfs_snapshot_create("bad name"), VFS_EINVAL);
    CHECK_EQ(vfs_remove("/home/notes/precious.txt"), VFS_OK);
    CHECK_EQ(vfs_remove("/home/notes"), VFS_OK);
    struct vfs_snapinfo si;
    CHECK_EQ(vfs_snapshot_info(0, &si), VFS_OK);
    CHECK_STR(si.name, "before-cleanup");
    CHECK_EQ(si.files, 1);
    CHECK_EQ(vfs_snapshot_info(1, &si), VFS_ENOENT);
    /* mounted read-only */
    CHECK_EQ(vfs_snapshot_mount("before-cleanup"), VFS_OK);
    char buf[64];
    CHECK_EQ(read_all("/snapshots/before-cleanup/notes/precious.txt", buf, sizeof buf), 14);
    CHECK(!memcmp(buf, "do not lose me", 14));
    CHECK_EQ(write_all("/snapshots/before-cleanup/notes/new.txt", "x", 1), VFS_EROFS);
    CHECK_EQ(vfs_remove("/snapshots/before-cleanup/notes/precious.txt"), VFS_EROFS);
    int fd = vfs_open("/snapshots/before-cleanup/notes/precious.txt", VFS_O_READ);
    CHECK_EQ(vfs_snapshot_delete("before-cleanup"), VFS_EBUSY);
    vfs_close(fd);
    /* restore (the directory comes back too), across a restart */
    vfs_init();
    CHECK_EQ(vfs_attach_persistent(&pdev, &formatted), VFS_OK);
    struct vfs_stat st;
    CHECK_EQ(vfs_stat("/home/notes/precious.txt", &st), VFS_ENOENT);
    CHECK_EQ(vfs_snapshot_restore("before-cleanup", "notes/precious.txt"), VFS_OK);
    CHECK_EQ(read_all("/home/notes/precious.txt", buf, sizeof buf), 14);
    CHECK(!memcmp(buf, "do not lose me", 14));
    CHECK_EQ(vfs_stat("/home/notes/precious.txt", &st), VFS_OK);
    CHECK_EQ(st.uid, 1000);
    CHECK_EQ(st.mode, 0600);
    CHECK_EQ(vfs_snapshot_restore("before-cleanup", "notes/missing.txt"), VFS_ENOENT);
    CHECK_EQ(vfs_snapshot_restore("nope", "notes/precious.txt"), VFS_ENOENT);
    CHECK_EQ(vfs_snapshot_restore("before-cleanup", "../etc"), VFS_EINVAL);
    vfs_init();
    CHECK_EQ(vfs_attach_persistent(&pdev, &formatted), VFS_OK);
    CHECK_EQ(read_all("/home/notes/precious.txt", buf, sizeof buf), 14);
    CHECK_EQ(vfs_snapshot_delete("before-cleanup"), VFS_OK);
    CHECK_EQ(vfs_snapshot_info(0, &si), VFS_ENOENT);
    struct pfs_fsck_report rep;
    CHECK_EQ(pfs_fsck(&pdev, &rep), PFS_OK);
    /* without a data disk there are no snapshots */
    vfs_init();
    CHECK_EQ(vfs_snapshot_create("x"), VFS_ENOTSUP);
    CHECK_EQ(vfs_quota_set(1, 1), VFS_ENOTSUP);
}

void run_tests(void)
{
    stick = calloc(SECT, 512);
    RUN(media_mount_and_use);
    RUN(media_hot_unplug);
    RUN(quota_per_uid);
    RUN(snapshot_restores_deleted_file);
    free(stick);
}
