/* ext2, read-only (see fs/ext2.h). Portable. */
#include "fs/ext2.h"
#include "kalloc.h"
#include "lib.h"

#define EXT2_MAGIC 0xEF53
#define INCOMPAT_FILETYPE 0x0002u
#define INCOMPAT_FLEX_BG 0x0200u
#define INCOMPAT_OK (INCOMPAT_FILETYPE | INCOMPAT_FLEX_BG)
#define RO_LARGE_FILE 0x0002u
#define S_IFMT 0xF000u
#define S_IFDIR 0x4000u
#define S_IFREG 0x8000u
#define ROOT_INO 2u
#define MAX_GROUPS 65536u

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

struct inode {
    uint16_t mode;
    uint64_t size;
    uint32_t mtime;
    uint32_t block[15];
};

static int read_block(struct ext2 *fs, uint32_t b, uint8_t *buf)
{
    if (b >= fs->blocks_count)
        return FAT_E_CORRUPT;
    uint32_t spb = fs->block_size / 512;
    return fs->dev.read(fs->dev.ctx, (uint64_t)b * spb, spb, buf) ? FAT_E_IO : 0;
}

int ext2_mount(struct ext2 *fs, const struct fat_dev *d)
{
    memset(fs, 0, sizeof *fs);
    fs->dev = *d;
    uint8_t sb[1024];
    if (d->sectors < 4 || d->read(d->ctx, 2, 2, sb))
        return d->sectors < 4 ? FAT_E_NOFS : FAT_E_IO;
    if (rd16(sb + 56) != EXT2_MAGIC)
        return FAT_E_NOFS;
    uint32_t log = rd32(sb + 24), rev = rd32(sb + 76);
    if (log > 6 || rev > 1)
        return FAT_E_NOFS;
    fs->block_size = 1024u << log;
    fs->inodes_count = rd32(sb + 0);
    fs->blocks_count = rd32(sb + 4);
    fs->first_data_block = rd32(sb + 20);
    fs->blocks_per_group = rd32(sb + 32);
    fs->inodes_per_group = rd32(sb + 40);
    fs->inode_size = rev == 0 ? 128 : rd16(sb + 88);
    fs->feature_incompat = rev == 0 ? 0 : rd32(sb + 96);
    fs->feature_ro_compat = rev == 0 ? 0 : rd32(sb + 100);
    if (fs->feature_incompat & ~INCOMPAT_OK)
        return FAT_E_NOFS; /* reading it as ext2 would be wrong */
    if (fs->inode_size < 128 || fs->inode_size > fs->block_size || (fs->inode_size & (fs->inode_size - 1)))
        return FAT_E_NOFS;
    if (!fs->blocks_per_group || !fs->inodes_per_group || fs->blocks_per_group > 8 * fs->block_size ||
        fs->inodes_per_group > 8 * fs->block_size || fs->first_data_block >= fs->blocks_count ||
        (uint64_t)fs->blocks_count * (fs->block_size / 512) > d->sectors)
        return FAT_E_NOFS;
    if (fs->first_data_block != (fs->block_size == 1024 ? 1u : 0u))
        return FAT_E_NOFS;
    fs->groups = (fs->blocks_count - fs->first_data_block + fs->blocks_per_group - 1) / fs->blocks_per_group;
    if (!fs->groups || fs->groups > MAX_GROUPS ||
        (uint64_t)fs->groups * fs->inodes_per_group < fs->inodes_count || fs->inodes_count < ROOT_INO)
        return FAT_E_NOFS;
    memcpy(fs->label, sb + 120, 16);
    fs->label[16] = 0;
    uint32_t gdt_bytes = fs->groups * 32;
    uint32_t gdt_blocks = (gdt_bytes + fs->block_size - 1) / fs->block_size;
    fs->blk = kmalloc(fs->block_size);
    fs->gdt = kmalloc((size_t)gdt_blocks * fs->block_size);
    if (!fs->blk || !fs->gdt) {
        ext2_unmount(fs);
        return FAT_E_IO;
    }
    for (uint32_t i = 0; i < gdt_blocks; i++) {
        int r = read_block(fs, fs->first_data_block + 1 + i, fs->gdt + (size_t)i * fs->block_size);
        if (r) {
            ext2_unmount(fs);
            return r == FAT_E_CORRUPT ? FAT_E_NOFS : r;
        }
    }
    return 0;
}

void ext2_unmount(struct ext2 *fs)
{
    if (fs->gdt)
        kfree(fs->gdt);
    if (fs->blk)
        kfree(fs->blk);
    fs->gdt = fs->blk = NULL;
}

static int read_inode(struct ext2 *fs, uint32_t ino, struct inode *out)
{
    if (ino < 1 || ino > fs->inodes_count)
        return FAT_E_CORRUPT;
    uint32_t idx = ino - 1, group = idx / fs->inodes_per_group, within = idx % fs->inodes_per_group;
    if (group >= fs->groups)
        return FAT_E_CORRUPT;
    uint32_t table = rd32(fs->gdt + (size_t)group * 32 + 8);
    uint64_t off = (uint64_t)within * fs->inode_size;
    uint64_t blk = (uint64_t)table + off / fs->block_size;
    if (blk >= fs->blocks_count)
        return FAT_E_CORRUPT;
    int r = read_block(fs, (uint32_t)blk, fs->blk);
    if (r)
        return r;
    const uint8_t *p = fs->blk + off % fs->block_size;
    memset(out, 0, sizeof *out);
    out->mode = rd16(p);
    out->size = rd32(p + 4);
    if ((out->mode & S_IFMT) == S_IFREG && (fs->feature_ro_compat & RO_LARGE_FILE))
        out->size |= (uint64_t)rd32(p + 108) << 32;
    out->mtime = rd32(p + 16);
    for (int i = 0; i < 15; i++)
        out->block[i] = rd32(p + 40 + 4 * i);
    return 0;
}

/* Logical block n of an inode -> physical block (0 = a hole). Uses a
 * private buffer for the indirect blocks. */
static int bmap(struct ext2 *fs, const struct inode *in, uint64_t n, uint8_t *ind, uint32_t *out)
{
    uint32_t per = fs->block_size / 4;
    if (n < 12) {
        *out = in->block[n];
        return 0;
    }
    n -= 12;
    uint32_t level, root;
    if (n < per) {
        level = 1;
        root = in->block[12];
    } else if ((n -= per) < (uint64_t)per * per) {
        level = 2;
        root = in->block[13];
    } else {
        n -= (uint64_t)per * per;
        if (n >= (uint64_t)per * per * per)
            return FAT_E_CORRUPT;
        level = 3;
        root = in->block[14];
    }
    uint32_t b = root;
    for (uint32_t l = level; l > 0; l--) {
        if (!b) {
            *out = 0;
            return 0;
        }
        int r = read_block(fs, b, ind);
        if (r)
            return r;
        uint64_t span = 1;
        for (uint32_t k = 1; k < l; k++)
            span *= per;
        uint32_t idx = (uint32_t)(n / span);
        n %= span;
        b = rd32(ind + 4 * idx);
    }
    *out = b;
    return 0;
}

/* Reads bytes [0, len) of an inode's data into dst. */
static int read_data(struct ext2 *fs, const struct inode *in, uint8_t *dst, uint64_t len)
{
    uint8_t *ind = kmalloc(fs->block_size), *buf = kmalloc(fs->block_size);
    if (!ind || !buf) {
        if (ind) kfree(ind);
        if (buf) kfree(buf);
        return FAT_E_IO;
    }
    int r = 0;
    for (uint64_t off = 0, n = 0; off < len && !r; off += fs->block_size, n++) {
        uint32_t pb;
        r = bmap(fs, in, n, ind, &pb);
        if (r)
            break;
        uint64_t take = len - off < fs->block_size ? len - off : fs->block_size;
        if (!pb) {
            memset(dst + off, 0, (size_t)take);
            continue;
        }
        r = read_block(fs, pb, buf);
        if (!r)
            memcpy(dst + off, buf, (size_t)take);
    }
    kfree(ind);
    kfree(buf);
    return r;
}

/* Walks a directory inode: cb(name, len, ino, type) for each entry.
 * type is the dirent file_type (0 when the volume has none). */
typedef int (*dir_cb)(void *arg, const char *name, uint32_t len, uint32_t ino, uint8_t type);

static int walk_dir(struct ext2 *fs, const struct inode *dir, dir_cb cb, void *arg)
{
    if ((dir->mode & S_IFMT) != S_IFDIR)
        return FAT_E_EXIST;
    uint64_t size = dir->size;
    if (size > 64u * 1024 * 1024)
        return FAT_E_CORRUPT;
    uint8_t *ind = kmalloc(fs->block_size), *buf = kmalloc(fs->block_size);
    if (!ind || !buf) {
        if (ind) kfree(ind);
        if (buf) kfree(buf);
        return FAT_E_IO;
    }
    bool ft = (fs->feature_incompat & INCOMPAT_FILETYPE) != 0;
    int r = 0;
    for (uint64_t off = 0, n = 0; off < size && !r; off += fs->block_size, n++) {
        uint32_t pb;
        if ((r = bmap(fs, dir, n, ind, &pb)))
            break;
        if (!pb)
            continue;
        if ((r = read_block(fs, pb, buf)))
            break;
        uint32_t limit = size - off < fs->block_size ? (uint32_t)(size - off) : fs->block_size;
        for (uint32_t p = 0; p + 8 <= limit;) {
            uint32_t ino = rd32(buf + p);
            uint16_t rec = rd16(buf + p + 4);
            uint32_t nl = ft ? buf[p + 6] : rd16(buf + p + 6);
            uint8_t type = ft ? buf[p + 7] : 0;
            if (rec < 8 || rec % 4 || p + rec > fs->block_size || nl + 8 > rec) {
                r = FAT_E_CORRUPT; /* a damaged block: stop here */
                break;
            }
            if (ino && nl) {
                char name[256];
                memcpy(name, buf + p + 8, nl);
                name[nl] = 0;
                int q = cb(arg, name, nl, ino, type);
                if (q) {
                    r = q;
                    break;
                }
            }
            p += rec;
        }
    }
    kfree(ind);
    kfree(buf);
    return r; /* a callback's non-zero value stops the walk and is returned */
}

struct find {
    const char *name;
    uint32_t ino;
};
static int find_cb(void *arg, const char *name, uint32_t len, uint32_t ino, uint8_t type)
{
    (void)type;
    struct find *f = arg;
    if (strlen(f->name) == len && !memcmp(f->name, name, len)) {
        f->ino = ino;
        return 1;
    }
    return 0;
}

static int lookup(struct ext2 *fs, const char *path, struct inode *out, uint32_t *ino_out)
{
    uint32_t ino = ROOT_INO;
    int r = read_inode(fs, ino, out);
    if (r)
        return r;
    const char *p = path;
    for (int depth = 0;; depth++) {
        while (*p == '/')
            p++;
        if (!*p)
            break;
        if (depth > 64)
            return FAT_E_NAME;
        const char *slash = strchr(p, '/');
        size_t n = slash ? (size_t)(slash - p) : strlen(p);
        if (n > 255)
            return FAT_E_NAME;
        char comp[256];
        memcpy(comp, p, n);
        comp[n] = 0;
        if ((out->mode & S_IFMT) != S_IFDIR)
            return FAT_E_EXIST;
        struct find f = { comp, 0 };
        r = walk_dir(fs, out, find_cb, &f);
        if (r && r != 1)
            return r;
        if (!f.ino)
            return FAT_E_NOENT;
        ino = f.ino;
        if ((r = read_inode(fs, ino, out)))
            return r;
        p += n;
    }
    if (ino_out)
        *ino_out = ino;
    return 0;
}

struct lister {
    struct ext2 *fs;
    fat32_list_ex_fn cb;
    void *arg;
    struct fat32_dirent d;
    struct inode in;
};
static int list_cb(void *arg, const char *name, uint32_t len, uint32_t ino, uint8_t type)
{
    struct lister *l = arg;
    if ((len == 1 && name[0] == '.') || (len == 2 && name[0] == '.' && name[1] == '.'))
        return 0;
    if (type && type != 1 && type != 2)
        return 0; /* only regular files and directories */
    if (read_inode(l->fs, ino, &l->in))
        return 0; /* an entry naming a bad inode is skipped */
    uint16_t fmt = l->in.mode & S_IFMT;
    if (fmt != S_IFREG && fmt != S_IFDIR)
        return 0;
    memset(&l->d, 0, sizeof l->d);
    str_copy(l->d.name, name, sizeof l->d.name);
    l->d.is_dir = fmt == S_IFDIR;
    l->d.size = l->d.is_dir ? 0 : (l->in.size > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)l->in.size);
    l->d.attr = l->d.is_dir ? 0x10 : 0x01;
    l->d.mtime = l->in.mtime;
    return l->cb(l->arg, &l->d);
}

int ext2_list(struct ext2 *fs, const char *dir, fat32_list_ex_fn cb, void *arg)
{
    struct lister *l = kmalloc(sizeof *l);
    if (!l)
        return FAT_E_IO;
    memset(l, 0, sizeof *l);
    l->fs = fs;
    l->cb = cb;
    l->arg = arg;
    int r = lookup(fs, dir, &l->in, NULL);
    if (!r) {
        struct inode d = l->in;
        r = walk_dir(fs, &d, list_cb, l);
    }
    kfree(l);
    return r;
}

int ext2_stat(struct ext2 *fs, const char *path, struct fat32_dirent *out)
{
    struct inode in;
    int r = lookup(fs, path, &in, NULL);
    if (r)
        return r;
    uint16_t fmt = in.mode & S_IFMT;
    if (fmt != S_IFREG && fmt != S_IFDIR)
        return FAT_E_NOENT;
    memset(out, 0, sizeof *out);
    const char *slash = strrchr(path, '/');
    str_copy(out->name, slash ? slash + 1 : path, sizeof out->name);
    out->is_dir = fmt == S_IFDIR;
    out->size = out->is_dir ? 0 : (in.size > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)in.size);
    out->mtime = in.mtime;
    return 0;
}

int ext2_read_file(struct ext2 *fs, const char *path, void *buf, uint32_t cap, uint32_t *len)
{
    struct inode in;
    int r = lookup(fs, path, &in, NULL);
    if (r)
        return r;
    if ((in.mode & S_IFMT) != S_IFREG)
        return (in.mode & S_IFMT) == S_IFDIR ? FAT_E_EXIST : FAT_E_NOENT;
    if (in.size > cap)
        return FAT_E_TOOBIG;
    if ((r = read_data(fs, &in, buf, in.size)))
        return r == FAT_E_CORRUPT ? FAT_E_IO : r;
    *len = (uint32_t)in.size;
    return 0;
}
