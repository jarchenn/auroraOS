#ifndef AURORA_WORKFS_H
#define AURORA_WORKFS_H
#include "types.h"

/* /work, the page-backed RAM filesystem (1.1, fs/workfs.c). */

#define WORKFS_MAX_FILE 0xFFFFF000u /* VFS sizes are 32-bit */

struct vfs_node;
extern const struct fs_backend workfs_backend;

struct workfs_stats {
    uint64_t pages;         /* pages holding file data */
    uint64_t nodes;         /* files and directories */
    uint64_t bytes_written;
};
void workfs_stats(struct workfs_stats *out);
/* Upper bound on data pages (0 = whatever the allocator gives). */
void workfs_set_limit(uint64_t pages);
/* Frees a node's pages (unlink, vfs_init). */
void workfs_release(struct vfs_node *n);
/* Page `i` of a file (0 = hole). */
uint64_t workfs_file_page(const struct vfs_node *n, uint32_t i);

/* A read-only, virtually contiguous view of the first `npages` pages of a
 * file (holes read as zeros), for the ELF loader; NULL on failure. */
const void *workfs_map(const struct vfs_node *n, uint32_t npages, void **cookie);
void workfs_unmap(void *cookie);

/* Page provider: the physical allocator in the kernel, malloc in host tests. */
uint64_t workfs_page_alloc(void); /* zeroed, 0 when exhausted */
void workfs_page_free(uint64_t page);
void *workfs_page_ptr(uint64_t page);

#endif
