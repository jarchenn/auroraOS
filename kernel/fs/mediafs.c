/* Removable-media filesystem dispatch (see fs/mediafs.h). Portable. */
#include "fs/mediafs.h"
#include "lib.h"

const char *media_type_name(int type)
{
    switch (type) {
    case MEDIA_FAT32: return "fat32";
    case MEDIA_EXFAT: return "exfat";
    case MEDIA_EXT2: return "ext2";
    default: return "none";
    }
}

int media_mount(struct media_fs *m, const struct fat_dev *d)
{
    memset(m, 0, sizeof *m);
    int r = fat32_mount(&m->u.fat, d);
    if (r == FAT_OK) {
        m->type = MEDIA_FAT32;
        return fat32_count_free(&m->u.fat);
    }
    if (r == FAT_E_IO)
        return r;
    r = exfat_mount(&m->u.ex, d);
    if (r == FAT_OK) {
        m->type = MEDIA_EXFAT;
        return 0;
    }
    if (r == FAT_E_IO)
        return r;
    r = ext2_mount(&m->u.e2, d);
    if (r == FAT_OK) {
        m->type = MEDIA_EXT2;
        m->readonly = true;
        return 0;
    }
    return r;
}

void media_unmount(struct media_fs *m)
{
    if (m->type == MEDIA_EXFAT)
        exfat_unmount(&m->u.ex);
    else if (m->type == MEDIA_EXT2)
        ext2_unmount(&m->u.e2);
    m->type = MEDIA_NONE;
}

void media_label(struct media_fs *m, char *out, size_t cap)
{
    char tmp[64];
    tmp[0] = 0;
    if (m->type == MEDIA_FAT32)
        fat32_label(&m->u.fat, tmp);
    else if (m->type == MEDIA_EXFAT)
        str_copy(tmp, m->u.ex.label, sizeof tmp);
    else if (m->type == MEDIA_EXT2)
        str_copy(tmp, m->u.e2.label, sizeof tmp);
    str_copy(out, tmp, cap);
}

int media_list(struct media_fs *m, const char *dir, fat32_list_ex_fn cb, void *arg)
{
    switch (m->type) {
    case MEDIA_FAT32: return fat32_list_ex(&m->u.fat, dir, cb, arg);
    case MEDIA_EXFAT: return exfat_list(&m->u.ex, dir, cb, arg);
    case MEDIA_EXT2: return ext2_list(&m->u.e2, dir, cb, arg);
    default: return FAT_E_NOFS;
    }
}

int media_stat(struct media_fs *m, const char *path, struct fat32_dirent *out)
{
    switch (m->type) {
    case MEDIA_FAT32: return fat32_stat_ex(&m->u.fat, path, out);
    case MEDIA_EXFAT: return exfat_stat(&m->u.ex, path, out);
    case MEDIA_EXT2: return ext2_stat(&m->u.e2, path, out);
    default: return FAT_E_NOFS;
    }
}

int media_read(struct media_fs *m, const char *path, void *buf, uint32_t cap, uint32_t *len)
{
    switch (m->type) {
    case MEDIA_FAT32: return fat32_read_file(&m->u.fat, path, buf, cap, len);
    case MEDIA_EXFAT: return exfat_read_file(&m->u.ex, path, buf, cap, len);
    case MEDIA_EXT2: return ext2_read_file(&m->u.e2, path, buf, cap, len);
    default: return FAT_E_NOFS;
    }
}

int media_sync(struct media_fs *m)
{
    switch (m->type) {
    case MEDIA_FAT32: return fat32_barrier(&m->u.fat);
    case MEDIA_EXFAT: return exfat_sync(&m->u.ex);
    default: return 0;
    }
}

int media_write(struct media_fs *m, const char *path, const void *data, uint32_t len, int64_t now)
{
    int r;
    switch (m->type) {
    case MEDIA_FAT32:
        m->u.fat.now = now;
        r = fat32_write_file(&m->u.fat, path, data, len);
        break;
    case MEDIA_EXFAT:
        m->u.ex.now = now;
        r = exfat_write_file(&m->u.ex, path, data, len);
        break;
    default:
        return FAT_E_ROFILE;
    }
    return r ? r : media_sync(m);
}

int media_mkdir(struct media_fs *m, const char *path, int64_t now)
{
    int r;
    switch (m->type) {
    case MEDIA_FAT32:
        m->u.fat.now = now;
        r = fat32_mkdir(&m->u.fat, path);
        break;
    case MEDIA_EXFAT:
        m->u.ex.now = now;
        r = exfat_mkdir(&m->u.ex, path);
        break;
    default:
        return FAT_E_ROFILE;
    }
    return r ? r : media_sync(m);
}

int media_remove(struct media_fs *m, const char *path, bool is_dir)
{
    int r;
    switch (m->type) {
    case MEDIA_FAT32:
        r = is_dir ? fat32_rmdir(&m->u.fat, path) : fat32_remove(&m->u.fat, path, true);
        break;
    case MEDIA_EXFAT:
        r = exfat_remove(&m->u.ex, path);
        break;
    default:
        return FAT_E_ROFILE;
    }
    return r ? r : media_sync(m);
}

int media_rename(struct media_fs *m, const char *from, const char *to, int64_t now)
{
    int r;
    switch (m->type) {
    case MEDIA_FAT32:
        m->u.fat.now = now;
        r = fat32_rename(&m->u.fat, from, to);
        break;
    case MEDIA_EXFAT:
        m->u.ex.now = now;
        r = exfat_rename(&m->u.ex, from, to);
        break;
    default:
        return FAT_E_ROFILE;
    }
    return r ? r : media_sync(m);
}
