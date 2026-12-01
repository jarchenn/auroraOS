/* 2.0a VT-d second-level page tables (kernel/drivers/iopt.c): map, lookup,
 * permissions, unmap, all-or-nothing map, 3- and 4-level walks, table
 * accounting and teardown. A simple heap-backed table allocator stands in
 * for the kernel's page allocator. */
#include "harness.h"
#include "drivers/iopt.h"
#include <stdlib.h>
#include <string.h>

const char *t_suite = "iopt";

/* Tables live in a flat arena; the physical address is the byte offset, so
 * p2v is arena + pa. */
#define ARENA_PAGES 4096
static uint8_t *arena;
static int next_page;
static int freed;

static void *p2v(void *ctx, uint64_t pa) { (void)ctx; return arena + pa; }
static uint64_t talloc(void *ctx)
{
    (void)ctx;
    if (next_page + 1 >= ARENA_PAGES)
        return 0;
    uint64_t pa = (uint64_t)(++next_page) * 4096; /* never 0 */
    memset(arena + pa, 0, 4096);
    return pa;
}
static void tfree(void *ctx, uint64_t pa) { (void)ctx; (void)pa; freed++; }

static struct iopt mk(int levels)
{
    struct iopt t;
    memset(&t, 0, sizeof t);
    t.p2v = p2v;
    t.alloc_table = talloc;
    t.free_table = tfree;
    CHECK_EQ(iopt_init(&t, levels), IOPT_OK);
    return t;
}

TEST(map_lookup_unmap)
{
    next_page = freed = 0;
    struct iopt t = mk(4);
    CHECK_EQ(iopt_map(&t, 0x40000000, 0xABC000, 4, IOPT_READ | IOPT_WRITE), IOPT_OK);
    unsigned prot = 0;
    CHECK_EQ(iopt_lookup(&t, 0x40000000, &prot), 0xABC000);
    CHECK_EQ(prot & (IOPT_READ | IOPT_WRITE), IOPT_READ | IOPT_WRITE);
    CHECK_EQ(iopt_lookup(&t, 0x40000FFF, NULL), 0xABCFFF); /* offset kept */
    CHECK_EQ(iopt_lookup(&t, 0x40003000, NULL), 0xABF000);
    CHECK_EQ(iopt_unmap(&t, 0x40000000, 4), 4);
    CHECK_EQ(iopt_lookup(&t, 0x40000000, NULL), IOPT_NONE);
    iopt_destroy(&t);
}

TEST(permissions_are_recorded)
{
    next_page = freed = 0;
    struct iopt t = mk(4);
    CHECK_EQ(iopt_map(&t, 0x1000, 0x5000, 1, IOPT_READ), IOPT_OK);
    unsigned prot = 0;
    CHECK_EQ(iopt_lookup(&t, 0x1000, &prot), 0x5000);
    CHECK_EQ(prot & IOPT_WRITE, 0); /* read-only: a write would fault in hardware */
    CHECK_EQ(prot & IOPT_READ, IOPT_READ);
    iopt_destroy(&t);
}

TEST(double_map_is_refused_atomically)
{
    next_page = freed = 0;
    struct iopt t = mk(4);
    CHECK_EQ(iopt_map(&t, 0x8000, 0x10000, 1, IOPT_READ), IOPT_OK);
    /* overlapping the second page of a 3-page run: whole call must roll back */
    CHECK_EQ(iopt_map(&t, 0x7000, 0x20000, 3, IOPT_READ), IOPT_EEXIST);
    CHECK_EQ(iopt_lookup(&t, 0x7000, NULL), IOPT_NONE);   /* not left half-mapped */
    CHECK_EQ(iopt_lookup(&t, 0x8000, NULL), 0x10000);     /* the original is intact */
    CHECK_EQ(iopt_lookup(&t, 0x9000, NULL), IOPT_NONE);
    iopt_destroy(&t);
}

TEST(bad_arguments)
{
    next_page = freed = 0;
    struct iopt t = mk(4);
    CHECK_EQ(iopt_map(&t, 0x1001, 0x5000, 1, IOPT_READ), IOPT_EINVAL); /* unaligned iova */
    CHECK_EQ(iopt_map(&t, 0x1000, 0x5001, 1, IOPT_READ), IOPT_EINVAL); /* unaligned pa */
    CHECK_EQ(iopt_map(&t, 0x1000, 0x5000, 1, 0), IOPT_EINVAL);         /* no permission */
    iopt_destroy(&t);
}

TEST(three_level_has_a_smaller_reach)
{
    next_page = freed = 0;
    struct iopt t = mk(3);
    /* 3 levels cover 2^39; an IOVA beyond that is rejected. */
    CHECK_EQ(iopt_map(&t, (1ull << 39), 0x1000, 1, IOPT_READ), IOPT_EINVAL);
    CHECK_EQ(iopt_map(&t, (1ull << 39) - 0x1000, 0x1000, 1, IOPT_READ), IOPT_OK);
    iopt_destroy(&t);
}

TEST(destroy_frees_every_table)
{
    next_page = freed = 0;
    struct iopt t = mk(4);
    iopt_map(&t, 0x40000000, 0x100000, 16, IOPT_READ | IOPT_WRITE);
    iopt_map(&t, 0x80000000, 0x200000, 16, IOPT_READ | IOPT_WRITE);
    uint64_t tables = t.tables;
    CHECK(tables > 1);
    iopt_destroy(&t);
    CHECK_EQ((uint64_t)freed, tables); /* every allocated table was freed */
    CHECK_EQ(t.tables, 0);
}

void run_tests(void)
{
    arena = calloc(ARENA_PAGES, 4096);
    RUN(map_lookup_unmap);
    RUN(permissions_are_recorded);
    RUN(double_map_is_refused_atomically);
    RUN(bad_arguments);
    RUN(three_level_has_a_smaller_reach);
    RUN(destroy_frees_every_table);
    free(arena);
}
