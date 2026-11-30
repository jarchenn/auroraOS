#ifndef AURORA_FS_INTERNAL_H
#define AURORA_FS_INTERNAL_H
#include "fs/vfs.h"

struct vfs_node;

/* Storage backend operations. Reads are served directly from node->data by
 * the VFS unless the backend has a read op (1.1: /work keeps pages, not a
 * buffer); backends implement mutation and enforce their own limits. */
struct fs_backend {
    const char *name;
    bool readonly;
    /* Create a child node (already validated name, parent is a dir). */
    int (*create)(struct vfs_node *parent, const char *name, uint8_t type, struct vfs_node **out);
    /* Write n bytes at off, growing the file as needed. */
    int (*write)(struct vfs_node *node, uint32_t off, const void *buf, uint32_t n);
    int (*truncate)(struct vfs_node *node, uint32_t size);
    /* Replace the whole content atomically. */
    int (*replace)(struct vfs_node *node, const void *buf, uint32_t n);
    /* Optional: called before a node is unlinked (frees backend storage). */
    int (*remove)(struct vfs_node *node);
    /* Optional: metadata changed (rename) - persistent backends record it. */
    void (*changed)(struct vfs_node *node);
    /* Optional: make all changes durable. */
    int (*sync)(void);
    /* 1.7 (lazily loaded mounts: /media, /snapshots). All optional. */
    int (*load)(struct vfs_node *node);    /* fill node->data before a read */
    int (*flush)(struct vfs_node *node);   /* write a dirty node back */
    void (*release)(struct vfs_node *node); /* its last handle was closed */
    /* rename on the backing store, before the VFS moves the node */
    int (*rename)(struct vfs_node *node, struct vfs_node *newdir, const char *newname);
    /* Optional (1.1): read len bytes at off (within the file). */
    int (*read)(struct vfs_node *node, uint32_t off, void *buf, uint32_t len);
};

struct vfs_node {
    char name[VFS_NAME_MAX + 1];
    uint8_t type;
    const struct fs_backend *fs;
    struct vfs_node *parent;
    struct vfs_node *children; /* sorted by name */
    struct vfs_node *next;
    uint8_t *data;
    uint32_t size;
    uint32_t capacity; /* bytes owned by the node (0 for initramfs data) */
    /* 1.1 /work: one physical page per 4 KiB of the file (0 = hole). */
    uint64_t *pages;
    uint32_t page_slots;
    /* Persistent backend bookkeeping (PFS extent of the committed copy). */
    uint32_t disk_start, disk_blocks, disk_crc;
    bool dirty;
    /* 0.6 metadata */
    uint16_t mode;
    uint32_t uid, gid;
    uint32_t ino;
    int64_t mtime;
    /* 1.7 */
    void *mnt;          /* the /media or /snapshots mount the node belongs to */
    bool mount_root;    /* a mount point: cannot be removed or renamed */
    bool loaded;        /* lazily loaded mounts: node->data holds the content */
};

extern const struct fs_backend ramfs_backend;
extern const struct fs_backend initramfs_backend;

struct vfs_node *vfs_node_new(const char *name, uint8_t type, const struct fs_backend *fs);
void vfs_node_attach(struct vfs_node *parent, struct vfs_node *child);
void ramfs_reset_usage(void);
uint32_t ramfs_bytes_used(void);
uint32_t ramfs_nodes_used(void);

/* 1.7: helpers for mounts outside vfs.c (fs/media.c). */
struct vfs_node *vfs_root_node(void);
struct vfs_node *vfs_child(struct vfs_node *dir, const char *name);
bool vfs_subtree_open(const struct vfs_node *n); /* any open handle on n or below */
void vfs_detach_node(struct vfs_node *n);
void vfs_free_subtree(struct vfs_node *n);       /* n and everything below (detached) */
void vfs_changed(void);                          /* generation++ */
int64_t vfs_now(void);

#endif
