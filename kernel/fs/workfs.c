/* /work: the page-backed RAM filesystem for large work trees (1.1,
 * D-1.1-5). Toolchains, source trees and build outputs do not fit the
 * 64 KiB / 512-entry limits of the heap-backed RAM filesystem (/tmp,
 * RAM /home) or PFS (/home on disk). File contents live in whole physical
 * pages owned by the file (not in the kernel heap), so a file can be as
 * large as free memory allows (sizes are 32-bit in the VFS: < 4 GiB) and
 * the number of files is bounded only by the heap holding the nodes.
 * Unwritten pages are holes and read as zeros. Like /tmp, /work is lost
 * on restart; tools/selfhost_test.py moves trees in and out with tar over
 * a raw disk.
 *
 * Portable: page allocation goes through workfs_page_alloc/free/ptr, which
 * the kernel maps to the physical allocator and the host tests to malloc. */
#include "fs/fs_internal.h"
#include "fs/workfs.h"
#include "kalloc.h"
#include "lib.h"

#define WPAGE 4096u

static struct workfs_stats st;
static uint64_t limit_pages; /* 0 = no limit beyond the allocator's */

void workfs_set_limit(uint64_t pages) { limit_pages = pages; }
void workfs_stats(struct workfs_stats *out) { *out = st; }

static int w_create(struct vfs_node *parent, const char *name, uint8_t type, struct vfs_node **out)
{
    struct vfs_node *n = vfs_node_new(name, type, &workfs_backend);
    if (!n)
        return VFS_ENOMEM;
    vfs_node_attach(parent, n);
    st.nodes++;
    *out = n;
    return VFS_OK;
}

/* Grows the page table of a node to hold `need` pages (entries are 0 =
 * hole until written). */
static int reserve_slots(struct vfs_node *n, uint32_t need)
{
    if (need <= n->page_slots)
        return VFS_OK;
    uint32_t cap = n->page_slots ? n->page_slots : 4;
    while (cap < need)
        cap = cap > (1u << 30) ? need : cap * 2;
    uint64_t *p = kzalloc((size_t)cap * sizeof *p);
    if (!p)
        return VFS_ENOMEM;
    if (n->pages) {
        memcpy(p, n->pages, (size_t)n->page_slots * sizeof *p);
        kfree(n->pages);
    }
    n->pages = p;
    n->page_slots = cap;
    return VFS_OK;
}

static int fill_page(struct vfs_node *n, uint32_t i)
{
    if (n->pages[i])
        return VFS_OK;
    if (limit_pages && st.pages >= limit_pages)
        return VFS_ENOSPC;
    uint64_t pg = workfs_page_alloc(); /* zeroed */
    if (!pg)
        return VFS_ENOSPC;
    n->pages[i] = pg;
    st.pages++;
    return VFS_OK;
}

static void drop_pages(struct vfs_node *n, uint32_t from)
{
    for (uint32_t i = from; i < n->page_slots; i++)
        if (n->pages[i]) {
            workfs_page_free(n->pages[i]);
            n->pages[i] = 0;
            st.pages--;
        }
}

static int w_write(struct vfs_node *n, uint32_t off, const void *buf, uint32_t len)
{
    if (len == 0)
        return VFS_OK;
    uint64_t end = (uint64_t)off + len;
    if (end > WORKFS_MAX_FILE)
        return VFS_EFBIG;
    uint32_t last = (uint32_t)((end - 1) / WPAGE);
    int r = reserve_slots(n, last + 1);
    if (r)
        return r;
    const uint8_t *src = buf;
    uint64_t pos = off;
    while (pos < end) {
        uint32_t i = (uint32_t)(pos / WPAGE), in = (uint32_t)(pos % WPAGE);
        uint32_t k = (uint32_t)MIN((uint64_t)(WPAGE - in), end - pos);
        r = fill_page(n, i);
        if (r) {
            /* partial write: what was written stays (POSIX short write) */
            if (pos > n->size)
                n->size = (uint32_t)pos;
            return r;
        }
        memcpy((uint8_t *)workfs_page_ptr(n->pages[i]) + in, src, k);
        src += k;
        pos += k;
    }
    if (end > n->size)
        n->size = (uint32_t)end;
    st.bytes_written += len;
    return VFS_OK;
}

static int w_read(struct vfs_node *n, uint32_t off, void *buf, uint32_t len)
{
    uint8_t *dst = buf;
    uint64_t pos = off, end = (uint64_t)off + len;
    while (pos < end) {
        uint32_t i = (uint32_t)(pos / WPAGE), in = (uint32_t)(pos % WPAGE);
        uint32_t k = (uint32_t)MIN((uint64_t)(WPAGE - in), end - pos);
        if (i < n->page_slots && n->pages[i])
            memcpy(dst, (const uint8_t *)workfs_page_ptr(n->pages[i]) + in, k);
        else
            memset(dst, 0, k);
        dst += k;
        pos += k;
    }
    return VFS_OK;
}

static int w_truncate(struct vfs_node *n, uint32_t size)
{
    if (size > WORKFS_MAX_FILE)
        return VFS_EFBIG;
    if (size < n->size) {
        uint32_t keep = (uint32_t)ALIGN_UP((uint64_t)size, WPAGE) / WPAGE;
        drop_pages(n, keep);
        /* zero the tail of the last kept page: growing again reads zeros */
        if (size % WPAGE && keep && keep - 1 < n->page_slots && n->pages[keep - 1])
            memset((uint8_t *)workfs_page_ptr(n->pages[keep - 1]) + size % WPAGE, 0, WPAGE - size % WPAGE);
    }
    n->size = size; /* growth leaves holes */
    return VFS_OK;
}

static int w_replace(struct vfs_node *n, const void *buf, uint32_t len)
{
    /* New pages first, so a failure leaves the old content (vfs_write_file
     * promises atomic replacement). */
    struct vfs_node tmp;
    memset(&tmp, 0, sizeof tmp);
    int r = w_write(&tmp, 0, buf, len);
    if (r) {
        drop_pages(&tmp, 0);
        if (tmp.pages)
            kfree(tmp.pages);
        return r;
    }
    drop_pages(n, 0);
    if (n->pages)
        kfree(n->pages);
    n->pages = tmp.pages;
    n->page_slots = tmp.page_slots;
    n->size = len;
    return VFS_OK;
}

static int w_remove(struct vfs_node *n)
{
    workfs_release(n);
    if (st.nodes)
        st.nodes--;
    return VFS_OK;
}

void workfs_release(struct vfs_node *n)
{
    if (n->pages) {
        drop_pages(n, 0);
        kfree(n->pages);
    }
    n->pages = NULL;
    n->page_slots = 0;
    n->size = 0;
}

uint64_t workfs_file_page(const struct vfs_node *n, uint32_t i)
{
    return i < n->page_slots ? n->pages[i] : 0;
}

const struct fs_backend workfs_backend = {
    .name = "workfs",
    .readonly = false,
    .create = w_create,
    .write = w_write,
    .truncate = w_truncate,
    .replace = w_replace,
    .remove = w_remove,
    .read = w_read,
};

#ifdef AURORA_HOST
#include <stdlib.h>
uint64_t workfs_page_alloc(void) { return (uint64_t)(uintptr_t)calloc(1, WPAGE); }
void workfs_page_free(uint64_t page) { free((void *)(uintptr_t)page); }
void *workfs_page_ptr(uint64_t page) { return (void *)(uintptr_t)page; }
#else
#include "memory/physical.h"
uint64_t workfs_page_alloc(void) { return pmm_alloc_page(); }
/* release, not free: exec maps pages of /work programs into processes (1.1) */
void workfs_page_free(uint64_t page) { pmm_page_release(page); }
void *workfs_page_ptr(uint64_t page) { return phys_to_virt(page); }
#endif

#ifdef AURORA_HOST
const void *workfs_map(const struct vfs_node *n, uint32_t npages, void **cookie)
{
    uint8_t *p = calloc(npages ? npages : 1, WPAGE);
    if (!p)
        return NULL;
    for (uint32_t i = 0; i < npages; i++)
        if (workfs_file_page(n, i))
            memcpy(p + (size_t)i * WPAGE, workfs_page_ptr(workfs_file_page(n, i)), WPAGE);
    *cookie = p;
    return p;
}
void workfs_unmap(void *cookie) { free(cookie); }
#else
#include "memory/virtual.h"
const void *workfs_map(const struct vfs_node *n, uint32_t npages, void **cookie)
{
    return vmm_map_pages(n->pages, n->page_slots, npages, cookie);
}
void workfs_unmap(void *cookie) { vmm_unmap_pages(cookie); }
#endif
