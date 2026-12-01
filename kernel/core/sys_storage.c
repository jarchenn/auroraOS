/* 1.7 storage system calls: SYS_MEDIA, SYS_SNAPSHOT, SYS_QUOTA (numbers
 * 200-202, see abi/aurora_abi.h and docs/filesystem.md). */
#include "core/process.h"
#include "core/log.h"
#include "core/users.h"
#include "drivers/blkdev.h"
#include "fs/media.h"
#include "fs/vfs.h"
#include "abi/aurora_abi.h"
#include "kerr.h"
#include "kalloc.h"
#include "lib.h"

static int get_name(struct process *p, uint64_t u, char *out, size_t cap)
{
    int r = copy_string_from_user(p, u, out, cap);
    return r < 0 ? r : (out[0] ? 0 : AE_INVAL);
}

long sys_media(struct process *p, uint64_t op, uint64_t arg, uint64_t buf, uint64_t len)
{
    char name[64];
    switch (op) {
    case AURORA_MEDIA_LIST: {
        if (len > VMOUNT_MAX)
            len = VMOUNT_MAX;
        long n = 0;
        struct vmount_info vi;
        for (uint32_t i = 0; vmount_info(i, &vi) == VFS_OK; i++) {
            if (vi.snapshot)
                continue;
            if ((uint64_t)n < len) {
                struct aurora_media m;
                memset(&m, 0, sizeof m);
                str_copy(m.name, vi.name, sizeof m.name);
                str_copy(m.dev, vi.dev, sizeof m.dev);
                str_copy(m.type, vi.type, sizeof m.type);
                str_copy(m.label, vi.label, sizeof m.label);
                m.flags = vi.readonly ? AURORA_MEDIA_RO : 0;
                m.files = vi.files;
                m.dirs = vi.dirs;
                m.skipped = vi.skipped;
                int r = copy_to_user(p, buf + (uint64_t)n * sizeof m, &m, sizeof m);
                if (r)
                    return r;
            }
            n++;
        }
        return n;
    }
    case AURORA_MEDIA_EJECT: {
        /* Any user may eject a stick (as on a desktop); a file still open
         * on it makes the eject fail with EBUSY. */
        int r = get_name(p, arg, name, sizeof name);
        return r ? r : media_blk_eject(name);
    }
    case AURORA_MEDIA_MOUNT: {
        if (p->uid != 0)
            return AE_PERM;
        int r = get_name(p, arg, name, sizeof name);
        return r ? r : media_blk_mount(name);
    }
    default:
        return AE_INVAL;
    }
}

long sys_snapshot(struct process *p, uint64_t op, uint64_t uname, uint64_t arg, uint64_t len)
{
    char name[32];
    if (op == AURORA_SNAP_LIST) {
        long n = 0;
        struct vfs_snapinfo si;
        for (uint32_t i = 0;; i++) {
            int r = vfs_snapshot_info(i, &si);
            if (r == VFS_ENOENT)
                break;
            if (r)
                return r;
            if ((uint64_t)n < len) {
                struct aurora_snapshot s;
                memset(&s, 0, sizeof s);
                str_copy(s.name, si.name, sizeof s.name);
                s.generation = si.generation;
                s.time = si.time;
                s.files = si.files;
                s.flags = (si.mounted ? AURORA_SNAP_MOUNTED : 0) | (si.damaged ? AURORA_SNAP_DAMAGED : 0);
                int q = copy_to_user(p, arg + (uint64_t)n * sizeof s, &s, sizeof s);
                if (q)
                    return q;
            }
            n++;
        }
        return n;
    }
    if (p->uid != 0)
        return AE_PERM;
    int r = get_name(p, uname, name, sizeof name);
    if (r)
        return r;
    switch (op) {
    case AURORA_SNAP_CREATE:
        r = vfs_snapshot_create(name);
        klog("snapshot: create %s: %s", name, vfs_strerror(r));
        TEST_EVENT("SNAPSHOT op=create name=%s r=%d", name, r);
        return r;
    case AURORA_SNAP_DELETE:
        r = vfs_snapshot_delete(name);
        TEST_EVENT("SNAPSHOT op=delete name=%s r=%d", name, r);
        return r;
    case AURORA_SNAP_MOUNT: return vfs_snapshot_mount(name);
    case AURORA_SNAP_UNMOUNT: return vfs_snapshot_unmount(name);
    case AURORA_SNAP_RESTORE: {
        char path[VFS_PATH_MAX + 1];
        int q = copy_string_from_user(p, arg, path, sizeof path);
        if (q < 0)
            return q;
        /* 1.3: the account file and the audit log are the kernel's alone. */
        char full[VFS_PATH_MAX + 1];
        k_snprintf(full, sizeof full, "/home/%s", path[0] == '/' ? path + 1 : path);
        char norm[VFS_PATH_MAX + 1];
        if (vfs_normalize("/", full, norm, sizeof norm) != VFS_OK || audit_protected(norm))
            return AE_PERM;
        r = vfs_snapshot_restore(name, path);
        TEST_EVENT("SNAPSHOT op=restore name=%s path=%s r=%d", name, path, r);
        return r;
    }
    default:
        return AE_INVAL;
    }
}

long sys_quota(struct process *p, uint64_t op, uint64_t uid, uint64_t arg)
{
    if (uid > 0xFFFFFFFFull)
        return AE_INVAL;
    switch (op) {
    case AURORA_QUOTA_GET: {
        if (p->uid != 0 && p->uid != (uint32_t)uid)
            return AE_PERM;
        struct aurora_quota q;
        memset(&q, 0, sizeof q);
        int r = vfs_quota_get((uint32_t)uid, &q.limit, &q.used);
        if (r && r != VFS_ENOENT)
            return r;
        q.has_limit = r == VFS_OK;
        return copy_to_user(p, arg, &q, sizeof q);
    }
    case AURORA_QUOTA_SET: {
        if (p->uid != 0)
            return AE_PERM;
        int r = vfs_quota_set((uint32_t)uid, arg);
        TEST_EVENT("QUOTA op=set uid=%llu limit=%llu r=%d", (unsigned long long)uid, (unsigned long long)arg, r);
        return r;
    }
    default:
        return AE_INVAL;
    }
}
