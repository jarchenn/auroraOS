/* Kernel global heap: the portable allocator core backed by on-demand page
 * mappings in the VMM heap region. Task context only (never IRQ handlers);
 * SMP-safe through heap_lock (lock order: heap -> vmm -> pmm).
 *
 * 1.1 (D-1.1-13): two heaps. Blocks of KBIG_MIN bytes and more (exec's
 * argument buffers, pipe and file buffers) come from a second heap in the
 * upper half of the heap region, so a small long-lived allocation (a /work
 * file node) never lands in the hole a large transient block left behind.
 * With one heap, a self-hosted build of clang (thousands of execs, each with
 * two 128 KiB argument buffers, while the build creates files) fragmented
 * the heap until its mapped size reached the limit with ~3 MiB in use, and
 * every exec failed with ENOMEM. */
#include "memory/heap.h"
#include "memory/physical.h"
#include "memory/virtual.h"
#include "core/log.h"
#include "core/panic.h"
#include "core/spinlock.h"
#include "core/harden.h"
#include "core/time.h"
#include "drivers/hpet.h"
#include "lib.h"

static struct heap kheap, kbig;
static DEFINE_SPINLOCK(heap_lock, "heap");
#define KBIG_MIN (32u * 1024)
#define KBIG_BASE (VMM_HEAP_BASE + (8ull << 40)) /* the heap region is 16 TiB */

static struct heap *heap_of(const void *p)
{
    return (uintptr_t)p >= KBIG_BASE ? &kbig : &kheap;
}
static bool ready;

static bool kheap_grow(void *ctx, uintptr_t end, size_t bytes)
{
    UNUSED(ctx);
#ifdef AURORA_TEST
    /* 1.0a: how long a growth holds heap -> vmm (lockdep long-hold reports) */
    uint64_t t0 = time_ns_fine(), k0 = time_ms();
    bool ok = vmm_map_fresh(end, bytes);
    uint64_t ns = time_ns_fine() - t0;
    if (bytes >= 256 * 1024 || ns > 20000000ull)
        klog("heap: grew %llu KiB in %llu us (fine clock), %llu ms (ticks)", (unsigned long long)(bytes >> 10),
             (unsigned long long)(ns / 1000), (unsigned long long)(time_ms() - k0));
    return ok;
#else
    return vmm_map_fresh(end, bytes);
#endif
}

/* Called with heap_lock held. A hardening self-test may have armed a
 * recovery point (core/harden.c), so drop the lock before reporting. The
 * caller's saved interrupt state is restored by the self-test. */
static void kheap_corruption(const char *what, const void *p)
{
    spin_unlock(&heap_lock);
    harden_soft_fault(AURORA_HF_HEAP, what, (uint64_t)(uintptr_t)p);
}

void kheap_init(void)
{
    const struct pmm *p = pmm_state();
    uint64_t usable = p->usable_pages * PAGE_SIZE;
    uint64_t limit = usable / 3;
    if (limit < 8ull << 20)
        limit = 8ull << 20;
    if (limit > 96ull << 20)
        limit = 96ull << 20;
    kheap.on_corruption = kbig.on_corruption = kheap_corruption;
#ifdef AURORA_HEAP_DEBUG
    kheap.debug = kbig.debug = true; /* 0.9c: redzones, poison, quarantine (test builds) */
#endif
    heap_init(&kheap, VMM_HEAP_BASE, (size_t)limit, kheap_grow, NULL);
    heap_init(&kbig, KBIG_BASE, (size_t)limit, kheap_grow, NULL);
    ready = true;
    klog("heap: limit %llu MiB + %llu MiB for blocks of %u KiB and more%s", (unsigned long long)(limit >> 20),
         (unsigned long long)(limit >> 20), KBIG_MIN / 1024,
         kheap.debug ? ", debug (redzones, poison, quarantine)" : "");
}

bool kheap_debug(void) { return kheap.debug; }

void kheap_quarantine_flush(void)
{
    uint64_t f = spin_lock_irqsave(&heap_lock);
    heap_quarantine_flush(&kheap);
    heap_quarantine_flush(&kbig);
    spin_unlock_irqrestore(&heap_lock, f);
}

void *kmalloc(size_t n)
{
    if (!ready)
        panic("kmalloc before kheap_init");
    uint64_t f = spin_lock_irqsave(&heap_lock);
    void *p = heap_alloc(n >= KBIG_MIN ? &kbig : &kheap, n);
    spin_unlock_irqrestore(&heap_lock, f);
    return p;
}

void *kzalloc(size_t n)
{
    void *p = kmalloc(n);
    if (p)
        memset(p, 0, n);
    return p;
}

void *kcalloc(size_t count, size_t size)
{
    if (size && count > SIZE_MAX / size)
        return NULL;
    return kzalloc(count * size);
}

void kfree(void *p)
{
    uint64_t f = spin_lock_irqsave(&heap_lock);
    heap_free(heap_of(p), p);
    spin_unlock_irqrestore(&heap_lock, f);
}

static void trim_one(struct heap *h)
{
    uintptr_t lo, hi;
    uint64_t f = spin_lock_irqsave(&heap_lock);
    /* keep 64 KiB of slack past the last free block's start; give back
     * only when at least 128 KiB would come back */
    bool go = heap_trim_begin(h, 64u * 1024, 128u * 1024, &lo, &hi);
    spin_unlock_irqrestore(&heap_lock, f);
    if (!go)
        return;
    vmm_release(lo + PAGE_SIZE, hi - lo - PAGE_SIZE);
    f = spin_lock_irqsave(&heap_lock);
    heap_trim_end(h, lo, hi);
    spin_unlock_irqrestore(&heap_lock, f);
}

/* D-1.0-25 with 1.1's two heaps (D-INT-10): the large transient buffers
 * the trim exists for now live in kbig, so both heaps give back their top. */
void kheap_trim(void)
{
    if (!ready || lock_held_count())
        return;
    trim_one(&kheap);
    trim_one(&kbig);
}

void kheap_stats(struct heap_stats *out)
{
    uint64_t f = spin_lock_irqsave(&heap_lock);
    *out = kheap.stats;
    const struct heap_stats *b = &kbig.stats;
    out->mapped_bytes += b->mapped_bytes;
    out->used_bytes += b->used_bytes;
    out->peak_used_bytes += b->peak_used_bytes; /* an upper bound of the combined peak */
    out->alloc_count += b->alloc_count;
    out->total_allocs += b->total_allocs;
    out->total_frees += b->total_frees;
    out->failed_allocs += b->failed_allocs;
    out->limit_bytes += b->limit_bytes;
    out->quarantine_bytes += b->quarantine_bytes;
    out->overflows_detected += b->overflows_detected;
    out->uaf_detected += b->uaf_detected;
    out->double_frees_detected += b->double_frees_detected;
    spin_unlock_irqrestore(&heap_lock, f);
}

bool kheap_check(void)
{
    uint64_t f = spin_lock_irqsave(&heap_lock);
    bool ok = heap_check(&kheap) && heap_check(&kbig);
    spin_unlock_irqrestore(&heap_lock, f);
    return ok;
}
