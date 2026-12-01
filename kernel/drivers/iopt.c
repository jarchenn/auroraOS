/* Portable VT-d second-level page tables (see drivers/iopt.h). */
#include "drivers/iopt.h"
#include "lib.h"

#define PTE_R 1ull
#define PTE_W 2ull
#define PTE_SNP (1ull << 11)
#define PTE_ADDR 0x000FFFFFFFFFF000ull

static int index_at(uint64_t iova, int level) /* level 1 = leaf table */
{
    return (int)((iova >> (12 + 9 * (level - 1))) & 511);
}

static void flush(struct iopt *t, volatile uint64_t *e)
{
    if (t->flush)
        t->flush(t->ctx, e, sizeof *e);
}

int iopt_init(struct iopt *t, int levels)
{
    if ((levels != 3 && levels != 4) || !t->p2v || !t->alloc_table)
        return IOPT_EINVAL;
    t->levels = levels;
    t->tables = 0;
    t->mapped = 0;
    t->root = t->alloc_table(t->ctx);
    if (!t->root)
        return IOPT_ENOMEM;
    t->tables = 1;
    if (t->flush)
        t->flush(t->ctx, t->p2v(t->ctx, t->root), 4096);
    return IOPT_OK;
}

static uint64_t limit_of(const struct iopt *t) { return 1ull << (12 + 9 * t->levels); }

/* Leaf entry for iova, creating tables on the way if `create`. */
static volatile uint64_t *walk(struct iopt *t, uint64_t iova, bool create)
{
    uint64_t table = t->root;
    for (int level = t->levels; level > 1; level--) {
        volatile uint64_t *e = (volatile uint64_t *)t->p2v(t->ctx, table) + index_at(iova, level);
        if (!(*e & (PTE_R | PTE_W))) {
            if (!create)
                return NULL;
            uint64_t next = t->alloc_table(t->ctx);
            if (!next)
                return NULL;
            t->tables++;
            if (t->flush)
                t->flush(t->ctx, t->p2v(t->ctx, next), 4096);
            *e = (next & PTE_ADDR) | PTE_R | PTE_W;
            flush(t, e);
        }
        table = *e & PTE_ADDR;
    }
    return (volatile uint64_t *)t->p2v(t->ctx, table) + index_at(iova, 1);
}

int iopt_map(struct iopt *t, uint64_t iova, uint64_t pa, uint64_t pages, unsigned prot)
{
    if ((iova | pa) & 0xFFF || !pages || !(prot & (IOPT_READ | IOPT_WRITE)))
        return IOPT_EINVAL;
    if (pages > limit_of(t) / 4096 || iova > limit_of(t) - pages * 4096 || pages > (1ull << 40) ||
        pa + pages * 4096 > (1ull << 52))
        return IOPT_EINVAL;
    uint64_t leaf = (prot & IOPT_READ ? PTE_R : 0) | (prot & IOPT_WRITE ? PTE_W : 0) | (prot & IOPT_SNOOP ? PTE_SNP : 0);
    for (uint64_t i = 0; i < pages; i++) {
        volatile uint64_t *e = walk(t, iova + i * 4096, true);
        int err = !e ? IOPT_ENOMEM : (*e & (PTE_R | PTE_W)) ? IOPT_EEXIST : IOPT_OK;
        if (err) {
            if (i)
                iopt_unmap(t, iova, i);
            return err;
        }
        *e = ((pa + i * 4096) & PTE_ADDR) | leaf;
        flush(t, e);
        t->mapped++;
    }
    return IOPT_OK;
}

uint64_t iopt_unmap(struct iopt *t, uint64_t iova, uint64_t pages)
{
    uint64_t n = 0;
    if (iova & 0xFFF)
        return 0;
    for (uint64_t i = 0; i < pages; i++) {
        uint64_t a = iova + i * 4096;
        if (a >= limit_of(t))
            break;
        volatile uint64_t *e = walk(t, a, false);
        if (e && (*e & (PTE_R | PTE_W))) {
            *e = 0;
            flush(t, e);
            n++;
            t->mapped--;
        }
    }
    return n;
}

uint64_t iopt_lookup(const struct iopt *t, uint64_t iova, unsigned *prot)
{
    if (iova >= limit_of(t))
        return IOPT_NONE;
    volatile uint64_t *e = walk((struct iopt *)t, iova, false);
    if (!e || !(*e & (PTE_R | PTE_W)))
        return IOPT_NONE;
    if (prot)
        *prot = (*e & PTE_R ? IOPT_READ : 0) | (*e & PTE_W ? IOPT_WRITE : 0) | (*e & PTE_SNP ? IOPT_SNOOP : 0);
    return (*e & PTE_ADDR) | (iova & 0xFFF);
}

static void free_level(struct iopt *t, uint64_t table, int level)
{
    if (level > 1) {
        volatile uint64_t *e = (volatile uint64_t *)t->p2v(t->ctx, table);
        for (int i = 0; i < 512; i++)
            if (e[i] & (PTE_R | PTE_W))
                free_level(t, e[i] & PTE_ADDR, level - 1);
    }
    if (t->free_table)
        t->free_table(t->ctx, table);
    t->tables--;
}

void iopt_destroy(struct iopt *t)
{
    if (t->root)
        free_level(t, t->root, t->levels);
    t->root = 0;
    t->mapped = 0;
}
