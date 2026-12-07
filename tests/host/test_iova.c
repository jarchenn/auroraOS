/* 2.0a IOVA allocator (kernel/drivers/iova.c): allocation, guard pages,
 * alignment, coalescing on free, double-free refusal, reservations. */
#include "harness.h"
#include "drivers/iova.h"

const char *t_suite = "iova";

#define BASE 0x100000ull
#define LIMIT 0x200000ull /* 1 MiB window = 256 pages */

TEST(init_rejects_bad_windows)
{
    struct iova_space s;
    CHECK_EQ(iova_init(&s, 0x1000, 0x1000), IOVA_EINVAL);   /* empty */
    CHECK_EQ(iova_init(&s, 0x1800, 0x4000), IOVA_EINVAL);   /* unaligned base */
    CHECK_EQ(iova_init(&s, 0x4000, 0x4800), IOVA_EINVAL);   /* unaligned limit */
    CHECK_EQ(iova_init(&s, BASE, LIMIT), IOVA_OK);
    CHECK_EQ(iova_free_bytes(&s), LIMIT - BASE);
}

TEST(alloc_adds_a_guard_page)
{
    struct iova_space s;
    iova_init(&s, BASE, LIMIT);
    uint64_t a = iova_alloc(&s, 4096, 4096, 0);
    CHECK(a != 0);
    /* The next allocation must not touch the guard page after the first. */
    uint64_t b = iova_alloc(&s, 4096, 4096, 0);
    CHECK(b >= a + 4096 * 2);
    CHECK_EQ(s.used_bytes, 4 * 4096); /* 2 x (page + guard) */
}

TEST(alloc_honours_alignment)
{
    struct iova_space s;
    iova_init(&s, BASE, LIMIT);
    (void)iova_alloc(&s, 4096, 0, 0); /* nudge the next start off a big boundary */
    uint64_t a = iova_alloc(&s, 4096, 0, 0x10000);
    CHECK(a != 0);
    CHECK_EQ(a & 0xFFFF, 0);
}

TEST(free_coalesces)
{
    struct iova_space s;
    iova_init(&s, BASE, LIMIT);
    uint64_t a = iova_alloc(&s, 4096, 0, 0);
    uint64_t b = iova_alloc(&s, 4096, 0, 0);
    uint64_t c = iova_alloc(&s, 4096, 0, 0);
    CHECK(a && b && c);
    CHECK_EQ(iova_free(&s, b, 4096), IOVA_OK);
    CHECK_EQ(iova_free(&s, a, 4096), IOVA_OK);
    CHECK_EQ(iova_free(&s, c, 4096), IOVA_OK);
    /* Everything back: one free extent spanning the whole window. */
    CHECK_EQ(iova_free_bytes(&s), LIMIT - BASE);
    CHECK_EQ(s.n, 1);
}

TEST(double_free_is_refused)
{
    struct iova_space s;
    iova_init(&s, BASE, LIMIT);
    uint64_t a = iova_alloc(&s, 8192, 0, 0);
    CHECK(a != 0);
    CHECK_EQ(iova_free(&s, a, 8192), IOVA_OK);
    CHECK_EQ(iova_free(&s, a, 8192), IOVA_EOVERLAP); /* already free */
    CHECK_EQ(iova_free(&s, 0x2000, 4096), IOVA_EINVAL); /* outside the window */
}

TEST(exhaustion_fails_cleanly)
{
    struct iova_space s;
    iova_init(&s, BASE, BASE + 4096 * 4);
    /* each alloc takes a page + a guard: only 2 fit */
    CHECK(iova_alloc(&s, 4096, 4096, 0) != 0);
    CHECK(iova_alloc(&s, 4096, 4096, 0) != 0);
    CHECK_EQ(iova_alloc(&s, 4096, 4096, 0), 0);
    CHECK(s.failures >= 1);
}

TEST(reserve_removes_a_range)
{
    struct iova_space s;
    iova_init(&s, BASE, LIMIT);
    CHECK_EQ(iova_reserve(&s, BASE + 0x10000, 0x2000), IOVA_OK);
    /* the reserved range is no longer handed out: free bytes dropped by it */
    CHECK_EQ(iova_free_bytes(&s), (LIMIT - BASE) - 0x2000);
    CHECK_EQ(iova_reserve(&s, BASE + 0x10000, 0x1000), IOVA_EOVERLAP); /* already taken */
}

void run_tests(void)
{
    RUN(init_rejects_bad_windows);
    RUN(alloc_adds_a_guard_page);
    RUN(alloc_honours_alignment);
    RUN(free_coalesces);
    RUN(double_free_is_refused);
    RUN(exhaustion_fails_cleanly);
    RUN(reserve_removes_a_range);
}
