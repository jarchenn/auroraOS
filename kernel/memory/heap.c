/* Boundary-tag heap allocator (portable core).
 *
 * Each block starts with a 32-byte header; payloads are 16-byte aligned.
 * Blocks are kept in address order implicitly (size + prev_size) so neighbours
 * can be coalesced in O(1); free blocks are also on a doubly linked list.
 */
#include "memory/heap.h"
#include "lib.h"

#define MAGIC_USED 0xA110C8EDu
#define MAGIC_FREE 0xF4EEB10Cu
#define MAGIC_QUAR 0x0BADF4EEu /* 0.9c: freed, waiting in quarantine */
#define MAGIC_HOLE 0x401E401Eu /* 1.0a: given back to the page allocator (heap_trim_*) */
#define TRIM_PAGE 4096u
#define REDZONE_MIN 16u        /* at least this many guard bytes after a payload */
#define BYTE_REDZONE 0xFAu
#define BYTE_FREED 0xDDu
#define BYTE_FRESH 0xBEu
#define HDR 32u
#define MIN_BLOCK (HDR + 16u)
#define GROW_CHUNK (64u * 1024u)

struct heap_block {
    uint32_t magic;
    uint32_t reserved;
    uint64_t size;      /* whole block, header included */
    uint64_t prev_size; /* 0 for the first block */
    uint64_t requested; /* payload bytes requested by the caller */
    /* Free blocks only (overlays the payload): */
    struct heap_block *next;
    struct heap_block *prev;
};

_Static_assert(sizeof(struct heap_block) == HDR + 16, "heap header layout");

static void corrupt(struct heap *h, const char *what, const void *p)
{
    if (h->on_corruption)
        h->on_corruption(what, p);
}

static inline struct heap_block *next_phys(struct heap *h, struct heap_block *b)
{
    uintptr_t n = (uintptr_t)b + b->size;
    return n < h->end ? (struct heap_block *)n : NULL;
}

static inline struct heap_block *prev_phys(struct heap *h, struct heap_block *b)
{
    if (!b->prev_size)
        return NULL;
    return (struct heap_block *)((uintptr_t)b - b->prev_size);
}

static void list_remove(struct heap *h, struct heap_block *b)
{
    if (b->prev)
        b->prev->next = b->next;
    else
        h->free_list = b->next;
    if (b->next)
        b->next->prev = b->prev;
    b->next = b->prev = NULL;
}

static void list_push(struct heap *h, struct heap_block *b)
{
    b->magic = MAGIC_FREE;
    b->prev = NULL;
    b->next = h->free_list;
    if (h->free_list)
        h->free_list->prev = b;
    h->free_list = b;
}

void heap_init(struct heap *h, uintptr_t base, size_t limit_bytes, heap_grow_fn grow, void *ctx)
{
    void (*cb)(const char *, const void *) = h->on_corruption;
    bool debug = h->debug;
    memset(h, 0, sizeof *h);
    h->on_corruption = cb;
    h->debug = debug;
    h->base = h->end = ALIGN_UP(base, HEAP_ALIGN);
    h->limit = h->base + limit_bytes;
    h->grow = grow;
    h->grow_ctx = ctx;
    h->stats.limit_bytes = limit_bytes;
}

/* Last physical block (the one ending at h->end), or NULL if empty. */
static struct heap_block *last_block(struct heap *h)
{
    if (h->end == h->base)
        return NULL;
    struct heap_block *b = (struct heap_block *)h->base;
    for (;;) {
        struct heap_block *n = next_phys(h, b);
        if (!n)
            return b;
        b = n;
    }
}

static bool grow(struct heap *h, size_t need)
{
    size_t bytes = ALIGN_UP(MAX(need, (size_t)GROW_CHUNK), 4096);
    if (h->end + bytes > h->limit || h->end + bytes < h->end) {
        bytes = ALIGN_UP(need, 4096);
        if (h->end + bytes > h->limit || h->end + bytes < h->end)
            return false;
    }
    if (!h->grow || !h->grow(h->grow_ctx, h->end, bytes))
        return false;
    struct heap_block *last = last_block(h);
    struct heap_block *b = (struct heap_block *)h->end;
    b->size = bytes;
    b->prev_size = last ? last->size : 0;
    b->requested = 0;
    h->end += bytes;
    h->stats.mapped_bytes += bytes;
    if (last && last->magic == MAGIC_FREE) {
        list_remove(h, last);
        last->size += b->size;
        list_push(h, last);
    } else {
        list_push(h, b);
    }
    return true;
}

/* ---- 0.9c debug mode: redzones, poison, quarantine ------------------------ */

static uint8_t *payload(struct heap_block *b) { return (uint8_t *)b + HDR; }
static size_t payload_cap(const struct heap_block *b) { return b->size - HDR; }

/* First byte in [p, p+n) that is not `v`, or NULL. */
static const uint8_t *find_not(const uint8_t *p, size_t n, uint8_t v)
{
    for (size_t i = 0; i < n; i++)
        if (p[i] != v)
            return p + i;
    return NULL;
}

static void real_free(struct heap *h, struct heap_block *b);

/* Takes the oldest block out of quarantine, checks that nobody wrote to it
 * since it was freed, and frees it for real. */
static void quarantine_evict(struct heap *h)
{
    if (!h->q_count)
        return;
    struct heap_block *b = h->q_ring[h->q_head];
    h->q_ring[h->q_head] = NULL;
    h->q_head = (h->q_head + 1) % HEAP_QUARANTINE_SLOTS;
    h->q_count--;
    h->stats.quarantine_bytes -= payload_cap(b);
    if (b->magic != MAGIC_QUAR) {
        corrupt(h, "use after free: quarantined block header overwritten", payload(b));
        return; /* leaked: the header cannot be trusted */
    }
    const uint8_t *bad = find_not(payload(b), payload_cap(b), BYTE_FREED);
    if (bad) {
        h->stats.uaf_detected++;
        corrupt(h, "use after free: freed block was written", bad);
        return; /* leaked on purpose: the memory is suspect */
    }
    real_free(h, b);
}

void heap_quarantine_flush(struct heap *h)
{
    while (h->q_count)
        quarantine_evict(h);
}

void heap_set_debug(struct heap *h, bool on) { h->debug = on; }

void *heap_alloc(struct heap *h, size_t n)
{
    if (n == 0)
        return NULL;
    if (n > HEAP_MAX_ALLOC) {
        h->stats.failed_allocs++;
        return NULL;
    }
    size_t need = ALIGN_UP(n + (h->debug ? REDZONE_MIN : 0), HEAP_ALIGN) + HDR;
    for (int attempt = 0; attempt < 3; attempt++) {
        if (attempt == 2) {
            /* Out of space: memory held in quarantine is still free memory. */
            if (!h->q_count)
                break;
            heap_quarantine_flush(h);
        }
        for (struct heap_block *b = h->free_list; b; b = b->next) {
            if (b->magic != MAGIC_FREE) {
                corrupt(h, "free list entry has bad magic", b);
                return NULL;
            }
            if (b->size < need)
                continue;
            list_remove(h, b);
            if (b->size - need >= MIN_BLOCK) {
                struct heap_block *rest = (struct heap_block *)((uintptr_t)b + need);
                rest->size = b->size - need;
                rest->prev_size = need;
                rest->requested = 0;
                b->size = need;
                struct heap_block *after = next_phys(h, rest);
                if (after)
                    after->prev_size = rest->size;
                list_push(h, rest);
            }
            b->magic = MAGIC_USED;
            b->requested = n;
            h->stats.used_bytes += n;
            if (h->stats.used_bytes > h->stats.peak_used_bytes)
                h->stats.peak_used_bytes = h->stats.used_bytes;
            h->stats.alloc_count++;
            h->stats.total_allocs++;
            if (h->debug) {
                /* Fresh bytes are not zero (catches reads of uninitialized
                 * memory); everything past n is a redzone checked on free. */
                memset(payload(b), BYTE_FRESH, MIN(n, (size_t)HEAP_DEBUG_MAX_BLOCK));
                memset(payload(b) + n, BYTE_REDZONE, payload_cap(b) - n);
            }
            return (uint8_t *)b + HDR;
        }
        if (attempt == 0 && !grow(h, need) && !h->q_count)
            break;
    }
    h->stats.failed_allocs++;
    return NULL;
}

static struct heap_block *block_of(struct heap *h, const void *p)
{
    uintptr_t a = (uintptr_t)p;
    if (a < h->base + HDR || a >= h->end || (a & (HEAP_ALIGN - 1)))
        return NULL;
    return (struct heap_block *)(a - HDR);
}

void heap_free(struct heap *h, void *p)
{
    if (!p)
        return;
    struct heap_block *b = block_of(h, p);
    if (!b) {
        corrupt(h, "free of pointer outside the heap", p);
        return;
    }
    if (b->magic == MAGIC_FREE) {
        corrupt(h, "double free", p);
        return;
    }
    if (b->magic == MAGIC_QUAR) {
        h->stats.double_frees_detected++;
        corrupt(h, "double free (block is in quarantine)", p);
        return;
    }
    if (b->magic != MAGIC_USED) {
        corrupt(h, "free of invalid pointer (bad header)", p);
        return;
    }
    if (h->debug) {
        const uint8_t *bad = b->requested < payload_cap(b)
                                 ? find_not(payload(b) + b->requested, payload_cap(b) - b->requested, BYTE_REDZONE)
                                 : NULL;
        if (bad || b->requested + REDZONE_MIN > payload_cap(b)) {
            h->stats.overflows_detected++;
            corrupt(h, "heap buffer overflow: redzone overwritten", bad ? bad : p);
            return; /* leaked: the neighbour may be damaged too */
        }
    }
    h->stats.used_bytes -= b->requested;
    h->stats.alloc_count--;
    h->stats.total_frees++;
    b->requested = 0;
    if (h->debug && payload_cap(b) <= HEAP_DEBUG_MAX_BLOCK) {
        /* Poison and park the block; it is reused only after
         * HEAP_QUARANTINE_SLOTS later frees or HEAP_QUARANTINE_BYTES. */
        memset(payload(b), BYTE_FREED, payload_cap(b));
        b->magic = MAGIC_QUAR;
        while (h->q_count && (h->q_count >= HEAP_QUARANTINE_SLOTS ||
                              h->stats.quarantine_bytes + payload_cap(b) > HEAP_QUARANTINE_BYTES))
            quarantine_evict(h);
        h->q_ring[(h->q_head + h->q_count) % HEAP_QUARANTINE_SLOTS] = b;
        h->q_count++;
        h->stats.quarantine_bytes += payload_cap(b);
        return;
    }
    real_free(h, b);
}

static void real_free(struct heap *h, struct heap_block *b)
{
    b->magic = MAGIC_FREE;
    b->next = b->prev = NULL;

    struct heap_block *n = next_phys(h, b);
    if (n && n->magic == MAGIC_FREE) {
        list_remove(h, n);
        b->size += n->size;
    }
    struct heap_block *pv = prev_phys(h, b);
    if (pv && pv->magic == MAGIC_FREE) {
        list_remove(h, pv);
        pv->size += b->size;
        b = pv;
    }
    struct heap_block *after = next_phys(h, b);
    if (after)
        after->prev_size = b->size;
    list_push(h, b);
}

size_t heap_block_size(struct heap *h, const void *p)
{
    struct heap_block *b = block_of(h, p);
    return (b && b->magic == MAGIC_USED) ? b->requested : 0;
}

bool heap_check(struct heap *h)
{
    uintptr_t a = h->base;
    uint64_t prev = 0;
    size_t used = 0, live = 0;
    while (a < h->end) {
        struct heap_block *b = (struct heap_block *)a;
        if ((b->magic != MAGIC_USED && b->magic != MAGIC_FREE && b->magic != MAGIC_QUAR && b->magic != MAGIC_HOLE) ||
            b->size < MIN_BLOCK ||
            (b->size & (HEAP_ALIGN - 1)) || a + b->size > h->end || b->prev_size != prev) {
            corrupt(h, "heap_check: inconsistent block", b);
            return false;
        }
        if (b->magic == MAGIC_USED) {
            used += b->requested;
            live++;
        }
        prev = b->size;
        a += b->size;
    }
    if (used != h->stats.used_bytes || live != h->stats.alloc_count) {
        corrupt(h, "heap_check: statistics mismatch", NULL);
        return false;
    }
    return true;
}

/* ---- 1.0a: giving the free top back (heap.h) ------------------------------ */

bool heap_trim_begin(struct heap *h, size_t keep_slack, size_t min_release, uintptr_t *lo, uintptr_t *hi)
{
    if (h->trimming)
        return false;
    struct heap_block *b = last_block(h);
    if (!b || b->magic != MAGIC_FREE)
        return false;
    uintptr_t cut = ALIGN_UP((uintptr_t)b + MIN_BLOCK + keep_slack, TRIM_PAGE);
    if (cut >= h->end || h->end - cut < TRIM_PAGE + min_release)
        return false;
    list_remove(h, b);
    b->size = cut - (uintptr_t)b;
    list_push(h, b);
    struct heap_block *hole = (struct heap_block *)cut;
    hole->magic = MAGIC_HOLE;
    hole->size = h->end - cut;
    hole->prev_size = b->size;
    hole->requested = 0;
    hole->next = hole->prev = NULL;
    h->trimming = true;
    *lo = cut;
    *hi = h->end;
    return true;
}

void heap_trim_end(struct heap *h, uintptr_t lo, uintptr_t hi)
{
    struct heap_block *hole = (struct heap_block *)lo;
    h->trimming = false;
    if (hole->magic != MAGIC_HOLE || hole->size != hi - lo) {
        corrupt(h, "heap_trim_end: hole block changed", hole);
        return;
    }
    h->stats.mapped_bytes -= hi - lo - TRIM_PAGE;
    h->stats.trimmed_bytes += hi - lo - TRIM_PAGE;
    h->stats.trims++;
    if (next_phys(h, hole))
        return; /* the heap grew past it: the hole stays */
    h->end = lo + TRIM_PAGE;
    hole->size = TRIM_PAGE;
    real_free(h, hole); /* merges with the free block before it */
}
