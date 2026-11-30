/* Kernel global heap: the portable allocator core backed by on-demand page
 * mappings in the VMM heap region. Task context only (never IRQ handlers);
 * SMP-safe through heap_lock (lock order: heap -> vmm -> pmm). */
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

static struct heap kheap;
static DEFINE_SPINLOCK(heap_lock, "heap");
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
    kheap.on_corruption = kheap_corruption;
#ifdef AURORA_HEAP_DEBUG
    kheap.debug = true; /* 0.9c: redzones, poison, quarantine (test builds) */
#endif
    heap_init(&kheap, VMM_HEAP_BASE, (size_t)limit, kheap_grow, NULL);
    ready = true;
    klog("heap: limit %llu MiB%s", (unsigned long long)(limit >> 20),
         kheap.debug ? ", debug (redzones, poison, quarantine)" : "");
}

bool kheap_debug(void) { return kheap.debug; }

void kheap_quarantine_flush(void)
{
    uint64_t f = spin_lock_irqsave(&heap_lock);
    heap_quarantine_flush(&kheap);
    spin_unlock_irqrestore(&heap_lock, f);
}

void *kmalloc(size_t n)
{
    if (!ready)
        panic("kmalloc before kheap_init");
    uint64_t f = spin_lock_irqsave(&heap_lock);
    void *p = heap_alloc(&kheap, n);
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
    heap_free(&kheap, p);
    spin_unlock_irqrestore(&heap_lock, f);
}

void kheap_trim(void)
{
    if (!ready || lock_held_count())
        return;
    uintptr_t lo, hi;
    uint64_t f = spin_lock_irqsave(&heap_lock);
    /* keep 64 KiB of slack past the last free block's start; give back
     * only when at least 128 KiB would come back */
    bool go = heap_trim_begin(&kheap, 64u * 1024, 128u * 1024, &lo, &hi);
    spin_unlock_irqrestore(&heap_lock, f);
    if (!go)
        return;
    vmm_release(lo + PAGE_SIZE, hi - lo - PAGE_SIZE);
    f = spin_lock_irqsave(&heap_lock);
    heap_trim_end(&kheap, lo, hi);
    spin_unlock_irqrestore(&heap_lock, f);
}

void kheap_stats(struct heap_stats *out)
{
    uint64_t f = spin_lock_irqsave(&heap_lock);
    *out = kheap.stats;
    spin_unlock_irqrestore(&heap_lock, f);
}

bool kheap_check(void)
{
    uint64_t f = spin_lock_irqsave(&heap_lock);
    bool ok = heap_check(&kheap);
    spin_unlock_irqrestore(&heap_lock, f);
    return ok;
}
