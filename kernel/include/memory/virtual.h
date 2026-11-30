#ifndef AURORA_VIRTUAL_H
#define AURORA_VIRTUAL_H
#include "types.h"

/* Kernel virtual address layout (4-level paging, 48-bit):
 *
 *   0x0000000000000000 - 0x00007fffffffffff  unmapped (NULL and low addresses fault)
 *   HHDM (bootloader offset, e.g. 0xffff800000000000)
 *                                            direct map of usable RAM, kernel/modules
 *                                            and the framebuffer; RW, NX
 *   0xffffc00000000000                       kernel heap, grows on demand, bounded
 *   0xffffd00000000000                       kernel stacks, each below an unmapped guard page
 *   0xffffe00000000000                       MMIO window (LAPIC), uncached
 *   0xffffffff80000000                       kernel image (text RX, rodata R, data RW+NX)
 */
#define VMM_HEAP_BASE 0xffffc00000000000ull
#define VMM_STACK_BASE 0xffffd00000000000ull
#define VMM_MMIO_BASE 0xffffe00000000000ull
#define VMM_FMAP_BASE 0xffffe80000000000ull /* 1.1: read-only file views for exec */
#define VMM_FMAP_SIZE (64ull << 30)
#define VMM_KERNEL_BASE 0xffffffff80000000ull

#define KERNEL_STACK_SIZE (64 * 1024)

struct vmm_info {
    uint64_t kernel_pages, hhdm_pages_4k, hhdm_pages_2m, fb_pages, table_pages;
    bool fb_write_combining;
    bool nx;
    uint64_t stack_top, stack_guard;
    void *lapic;
};
extern struct vmm_info g_vmm;

/* Builds Aurora's page tables and loads CR3. Must run on a stack mapped in
 * both the old and new tables (Limine's stack lives in the HHDM). */
void vmm_init(void);
/* Maps `bytes` (page multiple) of fresh zeroed RAM at va. */
bool vmm_map_fresh(uint64_t va, size_t bytes);
/* 1.0a: unmaps [va, va + bytes) of kernel memory mapped by vmm_map_fresh,
 * flushes every CPU's TLB for it and frees the pages. No spinlock may be
 * held (TLB shootdown). */
void vmm_release(uint64_t va, size_t bytes);
uint64_t vmm_translate(uint64_t va);
uint64_t vmm_kernel_table_pages(void); /* page-table pages of the kernel half */
/* Maps device memory (uncached) into the MMIO window; NULL on failure. */
void *vmm_map_mmio(phys_addr_t pa, size_t bytes, bool writable);
void *vmm_map_phys(phys_addr_t pa, size_t bytes, bool writable, bool cached);
/* 1.1: read-only, contiguous view of `n` pages (entries that are 0 or past
 * `slots` show a zero page) in the file-view window; vmm_unmap_pages(cookie)
 * removes it. NULL if the window or memory is exhausted. */
const void *vmm_map_pages(const uint64_t *pages, uint32_t slots, uint32_t n, void **cookie);
void vmm_unmap_pages(void *cookie);
/* Extends the framebuffer's direct-map window (same cache type as at boot)
 * to cover [pa, pa + bytes) for larger display modes. */
bool vmm_map_framebuffer(phys_addr_t pa, size_t bytes);
/* Diagnostics: one kernel test page (TLB shootdown test). */
uint64_t vmm_test_page_map(void);
void vmm_test_page_unmap(bool shootdown);

/* Address spaces: a PML4 whose upper half is shared with the kernel. */
#define KSTACK_SIZE (32 * 1024)
phys_addr_t vmm_kernel_space(void);
uint64_t *vmm_space_create(phys_addr_t *phys_out);
uint64_t vmm_space_destroy(uint64_t *pml4, phys_addr_t phys); /* returns user pages freed */
bool vmm_map_user(uint64_t *pml4, uint64_t va, phys_addr_t pa, bool writable, bool executable);
uint64_t vmm_user_pte(uint64_t *pml4, uint64_t va);
/* Per-task kernel stacks with an unmapped guard page below each. */
uint64_t vmm_kstack_alloc(int slot); /* returns stack top or 0 */
void vmm_kstack_free(int slot);
/* 0.9a: guarded IST stacks (which: 0 = #DF, 1 = NMI/#MC); stack top or 0. */
#define IST_STACK_BYTES (16 * 1024)
uint64_t vmm_ist_alloc(unsigned cpu, unsigned which);
uint64_t vmm_stack_guard_of(uint64_t top, uint64_t size);

#endif
