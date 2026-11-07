/* /media and /snapshots mounts in the VFS (see fs/media.h). Portable. */
#include "fs/media.h"
#include "fs/mediafs.h"
#include "fs/fs_internal.h"
#include "fs/pfs.h"
#include "kalloc.h"
#include "lib.h"

#define CACHE_LIMIT (48u * 1024u * 1024u) /* file contents held for all mounts */

struct vmount {
    bool used, gone, snapshot, readonly;
    char name[64], dev[16], label[64];
    struct vfs_node *root;
    struct media_fs *mfs;
    void *owner;
    struct pfs *pfs;
    uint32_t files, dirs, skipped, nodes;
};

static struct vmount mounts[VMOUNT_MAX];
static uint32_t cached_bytes;

static int map_err(int r)
{
    switch (r) {
    case FAT_OK: return VFS_OK;
    case FAT_E_FULL: return VFS_ENOSPC;
    case FAT_E_NOENT: return VFS_ENOENT;
    case FAT_E_EXIST: return VFS_EEXIST;
    case FAT_E_NAME: return VFS_EINVAL;
    case FAT_E_TOOBIG: return VFS_EFBIG;
    case FAT_E_NOTEMPTY: return VFS_ENOTEMPTY;
    case FAT_E_ROFILE: return VFS_EROFS;
    default: return VFS_EIO;
    }
}

static struct vmount *mnt_of(const struct vfs_node *n) { return (struct vmount *)n->mnt; }

/* "/a/b" relative to the mount root ("/" for the root). */
static int node_path(const struct vfs_node *n, char *out, size_t cap)
{
    const struct vfs_node *chain[64];
    int depth = 0;
    for (const struct vfs_node *a = n; a && !a->mount_root; a = a->parent) {
        if (depth == 64)
            return VFS_ENAMETOOLONG;
        chain[depth++] = a;
    }
    size_t k = 0;
    if (depth == 0) {
        str_copy(out, "/", cap);
        return VFS_OK;
    }
    for (int i = depth - 1; i >= 0; i--) {
        size_t nl = strlen(chain[i]->name);
        if (k + 1 + nl + 1 > cap)
            return VFS_ENAMETOOLONG;
        out[k++] = '/';
        memcpy(out + k, chain[i]->name, nl);
        k += nl;
    }
    out[k] = 0;
    return VFS_OK;
}

static void drop_data(struct vfs_node *n)
{
    if (n->data && n->capacity) {
        kfree(n->data);
        cached_bytes -= n->capacity;
    }
    n->data = NULL;
    n->capacity = 0;
}

static int reserve(struct vfs_node *n, uint32_t need)
{
    if (need > MEDIA_MAX_FILE)
        return VFS_EFBIG;
    if (need <= n->capacity)
        return VFS_OK;
    uint32_t cap = n->capacity ? n->capacity : 256;
    while (cap < need)
        cap = cap > MEDIA_MAX_FILE / 2 ? MEDIA_MAX_FILE : cap * 2;
    if (cached_bytes - n->capacity + cap > CACHE_LIMIT)
        return VFS_ENOMEM;
    uint8_t *d = kmalloc(cap);
    if (!d)
        return VFS_ENOMEM;
    if (n->size && n->data)
        memcpy(d, n->data, n->size);
    if (n->data && n->capacity)
        kfree(n->data);
    cached_bytes = cached_bytes - n->capacity + cap;
    n->data = d;
    n->capacity = cap;
    return VFS_OK;
}

/* ---- freeing a mount ------------------------------------------------------------- */

static void count_drop(struct vfs_node *n)
{
    for (; n; n = n->next) {
        if (n->capacity)
            cached_bytes -= n->capacity; /* freed with the node by vfs_free_subtree */
        count_drop(n->children);
    }
}

static void free_mount(struct vmount *m)
{
    if (m->root) {
        count_drop(m->root->children);
        if (m->root->capacity)
            cached_bytes -= m->root->capacity;
        vfs_free_subtree(m->root);
    }
    if (m->mfs) {
        media_unmount(m->mfs);
        kfree(m->mfs);
    }
    memset(m, 0, sizeof *m);
}

void vmount_reset(void)
{
    /* Attached roots are freed by vfs_init with the rest of the tree;
     * detached ones (a device that went away with files open) here. */
    for (int i = 0; i < VMOUNT_MAX; i++) {
        struct vmount *m = &mounts[i];
        if (!m->used)
            continue;
        if (m->root && m->root->parent)
            m->root = NULL;
        free_mount(m);
    }
    cached_bytes = 0;
}

/* ---- backends -------------------------------------------------------------------- */

static const struct fs_backend media_rw, media_ro, snap_ro;

static int m_load(struct vfs_node *n)
{
    if (n->type != VFS_FILE || n->loaded)
        return VFS_OK;
    struct vmount *m = mnt_of(n);
    if (!m || m->gone)
        return VFS_EIO;
    if (n->size > MEDIA_MAX_FILE)
        return VFS_EFBIG;
    int r = reserve(n, n->size ? n->size : 1);
    if (r)
        return r;
    if (m->snapshot) {
        struct pfs_entry e;
        memset(&e, 0, sizeof e);
        e.type = VFS_FILE;
        e.size = n->size;
        e.start = n->disk_start;
        e.crc = n->disk_crc;
        r = pfs_read_extent(m->pfs, &e, n->data);
        if (r) {
            drop_data(n);
            return VFS_EIO;
        }
    } else {
        char path[VFS_PATH_MAX * 3 + 2];
        if ((r = node_path(n, path, sizeof path))) {
            drop_data(n);
            return r;
        }
        uint32_t len = 0;
        r = media_read(m->mfs, path, n->data, n->capacity, &len);
        if (r) {
            drop_data(n);
            return map_err(r);
        }
        n->size = len;
    }
    n->loaded = true;
    return VFS_OK;
}

static void m_release(struct vfs_node *n)
{
    struct vmount *m = mnt_of(n);
    if (m && m->gone) {
        if (!vfs_subtree_open(m->root))
            free_mount(m); /* the last handle on a vanished device */
        return;
    }
    if (n->type == VFS_FILE && n->loaded && !n->dirty) {
        drop_data(n);
        n->loaded = false;
    }
}

static int m_write(struct vfs_node *n, uint32_t off, const void *buf, uint32_t len)
{
    if (len == 0)
        return VFS_OK;
    int r = m_load(n);
    if (r)
        return r;
    uint64_t end = (uint64_t)off + len;
    if (end > MEDIA_MAX_FILE)
        return VFS_EFBIG;
    if ((r = reserve(n, (uint32_t)end)))
        return r;
    if (off > n->size)
        memset(n->data + n->size, 0, off - n->size);
    memcpy(n->data + off, buf, len);
    if (end > n->size)
        n->size = (uint32_t)end;
    n->dirty = true;
    return VFS_OK;
}

static int m_truncate(struct vfs_node *n, uint32_t size)
{
    if (size == 0) {
        drop_data(n);
        n->size = 0;
        n->loaded = true;
        n->dirty = true;
        return VFS_OK;
    }
    int r = m_load(n);
    if (r)
        return r;
    if (size > n->size) {
        if ((r = reserve(n, size)))
            return r;
        memset(n->data + n->size, 0, size - n->size);
    }
    n->size = size;
    n->dirty = true;
    return VFS_OK;
}

static int m_replace(struct vfs_node *n, const void *buf, uint32_t len)
{
    if (len > MEDIA_MAX_FILE)
        return VFS_EFBIG;
    uint8_t *d = NULL;
    uint32_t cap = len ? len : 1;
    if (cached_bytes + cap > CACHE_LIMIT)
        return VFS_ENOMEM;
    d = kmalloc(cap);
    if (!d)
        return VFS_ENOMEM;
    memcpy(d, buf, len);
    drop_data(n);
    n->data = d;
    n->capacity = cap;
    cached_bytes += cap;
    n->size = len;
    n->loaded = true;
    n->dirty = true;
    return VFS_OK;
}

static int m_flush(struct vfs_node *n)
{
    if (n->type != VFS_FILE || !n->dirty)
        return VFS_OK;
    struct vmount *m = mnt_of(n);
    if (!m || m->gone)
        return VFS_EIO;
    char path[VFS_PATH_MAX * 3 + 2];
    int r = node_path(n, path, sizeof path);
    if (r)
        return r;
    n->mtime = vfs_now();
    r = media_write(m->mfs, path, n->data ? n->data : (const uint8_t *)"", n->size, n->mtime);
    if (r)
        return map_err(r);
    n->dirty = false;
    return VFS_OK;
}

/* FAT and exFAT compare names without regard to ASCII case. */
static bool ci_eq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = (*a >= 'a' && *a <= 'z') ? (char)(*a - 32) : *a, y = (*b >= 'a' && *b <= 'z') ? (char)(*b - 32) : *b;
        if (x != y)
            return false;
    }
    return *a == *b;
}
static bool ci_sibling(const struct vfs_node *dir, const char *name, const struct vfs_node *except)
{
    for (const struct vfs_node *c = dir->children; c; c = c->next)
        if (c != except && ci_eq(c->name, name))
            return true;
    return false;
}

static int m_create(struct vfs_node *parent, const char *name, uint8_t type, struct vfs_node **out)
{
    struct vmount *m = mnt_of(parent);
    if (!m || m->gone)
        return VFS_EIO;
    if (ci_sibling(parent, name, NULL))
        return VFS_EEXIST; /* "A.txt" next to "a.txt" is the same name on the stick */
    if (m->nodes >= MEDIA_MAX_NODES)
        return VFS_ENOSPC;
    char path[VFS_PATH_MAX * 3 + 2];
    int r = node_path(parent, path, sizeof path);
    if (r)
        return r;
    if (strlen(path) + strlen(name) + 2 > sizeof path)
        return VFS_ENAMETOOLONG;
    if (strcmp(path, "/"))
        str_append(path, "/", sizeof path);
    str_append(path, name, sizeof path);
    r = type == VFS_DIR ? media_mkdir(m->mfs, path, vfs_now()) : media_write(m->mfs, path, "", 0, vfs_now());
    if (r)
        return map_err(r);
    struct vfs_node *n = vfs_node_new(name, type, &media_rw);
    if (!n)
        return VFS_ENOMEM;
    n->mnt = m;
    n->loaded = true;
    n->mode = type == VFS_DIR ? 0777 : 0666;
    vfs_node_attach(parent, n);
    m->nodes++;
    if (type == VFS_DIR)
        m->dirs++;
    else
        m->files++;
    *out = n;
    return VFS_OK;
}

static int m_remove(struct vfs_node *n)
{
    struct vmount *m = mnt_of(n);
    if (!m || m->gone)
        return VFS_EIO;
    char path[VFS_PATH_MAX * 3 + 2];
    int r = node_path(n, path, sizeof path);
    if (r)
        return r;
    r = media_remove(m->mfs, path, n->type == VFS_DIR);
    if (r)
        return map_err(r);
    if (n->capacity)
        cached_bytes -= n->capacity; /* the VFS frees the node and its data */
    m->nodes--;
    if (n->type == VFS_DIR)
        m->dirs--;
    else
        m->files--;
    return VFS_OK;
}

static int m_rename(struct vfs_node *n, struct vfs_node *newdir, const char *newname)
{
    struct vmount *m = mnt_of(n);
    if (!m || m->gone || mnt_of(newdir) != m)
        return m && m->gone ? VFS_EIO : VFS_EXDEV;
    if (ci_sibling(newdir, newname, n))
        return VFS_EEXIST;
    char from[VFS_PATH_MAX * 3 + 2], to[VFS_PATH_MAX * 3 + 2];
    int r = node_path(n, from, sizeof from);
    if (!r)
        r = node_path(newdir, to, sizeof to);
    if (r)
        return r;
    if (strlen(to) + strlen(newname) + 2 > sizeof to)
        return VFS_ENAMETOOLONG;
    if (strcmp(to, "/"))
        str_append(to, "/", sizeof to);
    str_append(to, newname, sizeof to);
    if (n->dirty && (r = m_flush(n)))
        return r;
    return map_err(media_rename(m->mfs, from, to, vfs_now()));
}

static int ro_write(struct vfs_node *n, uint32_t off, const void *buf, uint32_t len)
{
    UNUSED(n);
    UNUSED(off);
    UNUSED(buf);
    UNUSED(len);
    return VFS_EROFS;
}
static int ro_truncate(struct vfs_node *n, uint32_t size)
{
    UNUSED(n);
    UNUSED(size);
    return VFS_EROFS;
}
static int ro_replace(struct vfs_node *n, const void *buf, uint32_t len)
{
    UNUSED(n);
    UNUSED(buf);
    UNUSED(len);
    return VFS_EROFS;
}
static int ro_create(struct vfs_node *p, const char *name, uint8_t type, struct vfs_node **out)
{
    UNUSED(p);
    UNUSED(name);
    UNUSED(type);
    UNUSED(out);
    return VFS_EROFS;
}

static const struct fs_backend media_rw = {
    .name = "media",
    .readonly = false,
    .create = m_create,
    .write = m_write,
    .truncate = m_truncate,
    .replace = m_replace,
    .remove = m_remove,
    .load = m_load,
    .flush = m_flush,
    .release = m_release,
    .rename = m_rename,
};

static const struct fs_backend media_ro = {
    .name = "media-ro",
    .readonly = true,
    .create = ro_create,
    .write = ro_write,
    .truncate = ro_truncate,
    .replace = ro_replace,
    .load = m_load,
    .release = m_release,
};

static const struct fs_backend snap_ro = {
    .name = "snapshot",
    .readonly = true,
    .create = ro_create,
    .write = ro_write,
    .truncate = ro_truncate,
    .replace = ro_replace,
    .load = m_load,
    .release = m_release,
};

/* ---- mounting ---------------------------------------------------------------------- */

static struct vmount *new_mount(void)
{
    for (int i = 0; i < VMOUNT_MAX; i++)
        if (!mounts[i].used) {
            memset(&mounts[i], 0, sizeof mounts[i]);
            mounts[i].used = true;
            return &mounts[i];
        }
    return NULL;
}

/* /media or /snapshots, created on first use (read-only to users). */
static struct vfs_node *top_dir(const char *name)
{
    struct vfs_node *root = vfs_root_node();
    if (!root)
        return NULL;
    struct vfs_node *d = vfs_child(root, name);
    if (d)
        return d->type == VFS_DIR ? d : NULL;
    d = vfs_node_new(name, VFS_DIR, &initramfs_backend);
    if (!d)
        return NULL;
    d->mode = 0755;
    vfs_node_attach(root, d);
    vfs_changed();
    return d;
}

static void sanitize(char *s)
{
    /* a name valid under /media: no '/', no control characters */
    for (char *p = s; *p; p++)
        if ((unsigned char)*p < 0x20 || *p == 0x7F || strchr("/\\:*?\"<>|", *p))
            *p = '_';
    size_t n = strlen(s);
    while (n && s[n - 1] == ' ')
        s[--n] = 0;
    if (!strcmp(s, ".") || !strcmp(s, ".."))
        s[0] = 0;
}

struct popctx {
    struct vmount *m;
    struct vfs_node *dir;
    const struct fs_backend *be;
};

static int pop_cb(void *arg, const struct fat32_dirent *d)
{
    struct popctx *c = arg;
    size_t nl = strlen(d->name);
    if (nl > VFS_NAME_MAX || !vfs_valid_media_name(d->name, nl) || vfs_child(c->dir, d->name) ||
        c->m->nodes >= MEDIA_MAX_NODES) {
        c->m->skipped++;
        return 0;
    }
    struct vfs_node *n = vfs_node_new(d->name, d->is_dir ? VFS_DIR : VFS_FILE, c->be);
    if (!n) {
        c->m->skipped++;
        return 0;
    }
    n->mnt = c->m;
    n->size = d->is_dir ? 0 : d->size;
    n->mtime = d->mtime;
    n->mode = c->m->readonly ? (d->is_dir ? 0555 : 0444) : (d->is_dir ? 0777 : 0666);
    vfs_node_attach(c->dir, n);
    c->m->nodes++;
    if (d->is_dir)
        c->m->dirs++;
    else
        c->m->files++;
    return 0;
}

static void populate(struct vmount *m, struct vfs_node *dir, const char *path, int depth)
{
    struct popctx c = { m, dir, m->readonly ? &media_ro : &media_rw };
    media_list(m->mfs, path, pop_cb, &c);
    if (depth >= 16)
        return;
    char *sub = kmalloc(VFS_PATH_MAX * 3 + 2);
    if (!sub)
        return;
    for (struct vfs_node *ch = dir->children; ch; ch = ch->next) {
        if (ch->type != VFS_DIR)
            continue;
        if (strlen(path) + strlen(ch->name) + 2 > VFS_PATH_MAX * 3 + 2)
            continue;
        k_snprintf(sub, VFS_PATH_MAX * 3 + 2, "%s/%s", strcmp(path, "/") ? path : "", ch->name);
        populate(m, ch, sub, depth + 1);
    }
    kfree(sub);
}

int vmount_media(const struct fat_dev *dev, void *owner, const char *devname, char *name_out, size_t cap)
{
    struct vmount *m = new_mount();
    if (!m)
        return VFS_ENOSPC;
    m->mfs = kzalloc(sizeof *m->mfs);
    if (!m->mfs) {
        memset(m, 0, sizeof *m);
        return VFS_ENOMEM;
    }
    int r = media_mount(m->mfs, dev);
    if (r) {
        kfree(m->mfs);
        memset(m, 0, sizeof *m);
        return r == FAT_E_IO ? VFS_EIO : VFS_EINVAL;
    }
    m->readonly = m->mfs->readonly;
    m->owner = owner;
    str_copy(m->dev, devname, sizeof m->dev);
    media_label(m->mfs, m->label, sizeof m->label);
    char base[64];
    str_copy(base, m->label, sizeof base);
    sanitize(base);
    if (!base[0] || strlen(base) > 40 || !vfs_valid_media_name(base, strlen(base)))
        str_copy(base, devname, sizeof base);
    struct vfs_node *top = top_dir("media");
    if (!top) {
        free_mount(m);
        return VFS_ENOMEM;
    }
    str_copy(m->name, base, sizeof m->name);
    for (int k = 2; vfs_child(top, m->name) && k < 10; k++)
        k_snprintf(m->name, sizeof m->name, "%s-%d", base, k);
    if (vfs_child(top, m->name)) {
        free_mount(m);
        return VFS_EEXIST;
    }
    m->root = vfs_node_new(m->name, VFS_DIR, m->readonly ? &media_ro : &media_rw);
    if (!m->root) {
        free_mount(m);
        return VFS_ENOMEM;
    }
    m->root->mnt = m;
    m->root->mount_root = true;
    m->root->mode = m->readonly ? 0555 : 0777;
    vfs_node_attach(top, m->root);
    populate(m, m->root, "/", 0);
    vfs_changed();
    if (name_out)
        str_copy(name_out, m->name, cap);
    return VFS_OK;
}

static struct vmount *find_named(const char *name, bool snapshot)
{
    for (int i = 0; i < VMOUNT_MAX; i++)
        if (mounts[i].used && !mounts[i].gone && mounts[i].snapshot == snapshot && !strcmp(mounts[i].name, name))
            return &mounts[i];
    return NULL;
}

static int flush_tree(struct vfs_node *n)
{
    int r = VFS_OK;
    for (; n; n = n->next) {
        if (n->type == VFS_FILE && n->dirty) {
            int q = m_flush(n);
            if (q && !r)
                r = q;
        }
        if (n->type == VFS_DIR) {
            int q = flush_tree(n->children);
            if (q && !r)
                r = q;
        }
    }
    return r;
}

int vmount_media_eject(const char *name, void **owner_out)
{
    struct vmount *m = find_named(name, false);
    if (!m)
        return VFS_ENOENT;
    if (vfs_subtree_open(m->root))
        return VFS_EBUSY;
    int r = flush_tree(m->root->children);
    if (!r)
        r = map_err(media_sync(m->mfs));
    if (r)
        return r; /* still mounted: nothing is lost, the user can retry */
    if (owner_out)
        *owner_out = m->owner;
    vfs_detach_node(m->root);
    free_mount(m);
    return VFS_OK;
}

void vmount_media_gone(void *owner)
{
    for (int i = 0; i < VMOUNT_MAX; i++) {
        struct vmount *m = &mounts[i];
        if (!m->used || m->snapshot || m->owner != owner || m->gone)
            continue;
        m->gone = true;
        if (m->mfs) {
            media_unmount(m->mfs); /* no more device I/O: every operation now fails with EIO */
            kfree(m->mfs);
            m->mfs = NULL;
        }
        vfs_detach_node(m->root);
        if (!vfs_subtree_open(m->root))
            free_mount(m);
    }
}

bool vmount_owner_mounted(const void *owner)
{
    for (int i = 0; i < VMOUNT_MAX; i++)
        if (mounts[i].used && !mounts[i].gone && !mounts[i].snapshot && mounts[i].owner == owner)
            return true;
    return false;
}

const char *vmount_name_of(const void *owner)
{
    for (int i = 0; i < VMOUNT_MAX; i++)
        if (mounts[i].used && !mounts[i].gone && !mounts[i].snapshot && mounts[i].owner == owner)
            return mounts[i].name;
    return NULL;
}

int vmount_info(uint32_t index, struct vmount_info *out)
{
    uint32_t k = 0;
    for (int i = 0; i < VMOUNT_MAX; i++) {
        struct vmount *m = &mounts[i];
        if (!m->used || m->gone)
            continue;
        if (k++ != index)
            continue;
        memset(out, 0, sizeof *out);
        str_copy(out->name, m->name, sizeof out->name);
        str_copy(out->dev, m->dev, sizeof out->dev);
        str_copy(out->label, m->label, sizeof out->label);
        str_copy(out->type, m->snapshot ? "pfs-snap" : media_type_name(m->mfs ? m->mfs->type : 0), sizeof out->type);
        out->readonly = m->readonly;
        out->snapshot = m->snapshot;
        out->files = m->files;
        out->dirs = m->dirs;
        out->skipped = m->skipped;
        return VFS_OK;
    }
    return VFS_ENOENT;
}

/* ---- snapshots ------------------------------------------------------------------------ */

struct snapctx {
    struct vmount *m;
};

static int snap_emit(void *ctx, const struct pfs_entry *e, const uint8_t *data)
{
    UNUSED(data);
    struct snapctx *c = ctx;
    struct vmount *m = c->m;
    /* find the parent: walk the path's components below the mount root */
    struct vfs_node *dir = m->root;
    char comp[VFS_NAME_MAX + 1];
    const char *p = e->path;
    for (;;) {
        const char *slash = strchr(p, '/');
        if (!slash)
            break;
        size_t n = (size_t)(slash - p);
        if (n == 0 || n > VFS_NAME_MAX) {
            m->skipped++;
            return 0;
        }
        memcpy(comp, p, n);
        comp[n] = 0;
        dir = vfs_child(dir, comp);
        if (!dir || dir->type != VFS_DIR) {
            m->skipped++;
            return 0;
        }
        p = slash + 1;
    }
    if (!*p || strlen(p) > VFS_NAME_MAX || !vfs_valid_name(p, strlen(p)) || vfs_child(dir, p) ||
        m->nodes >= MEDIA_MAX_NODES) {
        m->skipped++;
        return 0;
    }
    struct vfs_node *n = vfs_node_new(p, e->type, &snap_ro);
    if (!n) {
        m->skipped++;
        return 0;
    }
    n->mnt = m;
    n->size = e->type == VFS_FILE ? e->size : 0;
    n->mode = e->mode;
    n->uid = e->uid;
    n->gid = e->gid;
    n->mtime = e->mtime;
    n->disk_start = e->start;
    n->disk_blocks = e->nblocks;
    n->disk_crc = e->crc;
    vfs_node_attach(dir, n);
    m->nodes++;
    if (e->type == VFS_DIR)
        m->dirs++;
    else
        m->files++;
    return 0;
}

int vmount_snapshot(struct pfs *fs, const char *name)
{
    int idx = pfs_snapshot_find(fs, name);
    if (idx < 0)
        return VFS_ENOENT;
    if (find_named(name, true))
        return VFS_EEXIST;
    struct vfs_node *top = top_dir("snapshots");
    if (!top)
        return VFS_ENOMEM;
    if (vfs_child(top, name))
        return VFS_EEXIST;
    struct vmount *m = new_mount();
    if (!m)
        return VFS_ENOSPC;
    m->snapshot = true;
    m->readonly = true;
    m->pfs = fs;
    str_copy(m->name, name, sizeof m->name);
    str_copy(m->label, name, sizeof m->label);
    m->root = vfs_node_new(name, VFS_DIR, &snap_ro);
    if (!m->root) {
        memset(m, 0, sizeof *m);
        return VFS_ENOMEM;
    }
    m->root->mnt = m;
    m->root->mount_root = true;
    m->root->mode = 0755;
    struct snapctx c = { m };
    int r = pfs_snapshot_walk(fs, idx, snap_emit, &c);
    if (r) {
        vfs_free_subtree(m->root);
        m->root = NULL;
        memset(m, 0, sizeof *m);
        return r == PFS_E_IO ? VFS_EIO : r == PFS_E_NOMEM ? VFS_ENOMEM : VFS_EIO;
    }
    vfs_node_attach(top, m->root);
    vfs_changed();
    return VFS_OK;
}

int vmount_snapshot_unmount(const char *name)
{
    struct vmount *m = find_named(name, true);
    if (!m)
        return VFS_ENOENT;
    if (vfs_subtree_open(m->root))
        return VFS_EBUSY;
    vfs_detach_node(m->root);
    free_mount(m);
    return VFS_OK;
}

bool vmount_snapshot_mounted(const char *name) { return find_named(name, true) != NULL; }
