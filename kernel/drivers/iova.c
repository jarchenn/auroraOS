/* Portable IOVA allocator (see drivers/iova.h). */
#include "drivers/iova.h"
#include "lib.h"

static uint64_t up(uint64_t x) { return (x + IOVA_PAGE - 1) & ~(IOVA_PAGE - 1); }
static bool aligned(uint64_t x) { return (x & (IOVA_PAGE - 1)) == 0; }

int iova_init(struct iova_space *s, uint64_t base, uint64_t limit)
{
    memset(s, 0, sizeof *s);
    if (!aligned(base) || !aligned(limit) || base >= limit)
        return IOVA_EINVAL;
    if (base == 0)
        base = IOVA_PAGE; /* 0 is the failure value */
    if (base >= limit)
        return IOVA_EINVAL;
    s->base = base;
    s->limit = limit;
    s->free[0] = (struct iova_extent){ base, limit };
    s->n = 1;
    return IOVA_OK;
}

static void remove_at(struct iova_space *s, int i)
{
    memmove(&s->free[i], &s->free[i + 1], (size_t)(s->n - i - 1) * sizeof s->free[0]);
    s->n--;
}

static bool insert_at(struct iova_space *s, int i, uint64_t a, uint64_t b)
{
    if (s->n >= IOVA_MAX_EXTENTS)
        return false;
    memmove(&s->free[i + 1], &s->free[i], (size_t)(s->n - i) * sizeof s->free[0]);
    s->free[i] = (struct iova_extent){ a, b };
    s->n++;
    return true;
}

/* Takes [a, b) out of free extent i (which contains it). */
static int carve(struct iova_space *s, int i, uint64_t a, uint64_t b)
{
    struct iova_extent e = s->free[i];
    bool left = a > e.start, right = b < e.end;
    if (left && right) {
        if (s->n >= IOVA_MAX_EXTENTS)
            return IOVA_EFULL;
        s->free[i].end = a;
        insert_at(s, i + 1, b, e.end);
    } else if (left) {
        s->free[i].end = a;
    } else if (right) {
        s->free[i].start = b;
    } else {
        remove_at(s, i);
    }
    s->used_bytes += b - a;
    return IOVA_OK;
}

uint64_t iova_alloc(struct iova_space *s, uint64_t bytes, uint64_t guard, uint64_t align)
{
    if (!align)
        align = IOVA_PAGE;
    if (!bytes || align < IOVA_PAGE || (align & (align - 1)) || bytes > s->limit || guard > s->limit) {
        s->failures++;
        return 0;
    }
    uint64_t need = up(bytes) + up(guard);
    for (int i = 0; i < s->n; i++) {
        uint64_t a = (s->free[i].start + align - 1) & ~(align - 1);
        if (a < s->free[i].start || a >= s->free[i].end || s->free[i].end - a < need)
            continue;
        if (carve(s, i, a, a + need) != IOVA_OK)
            break;
        return a;
    }
    s->failures++;
    return 0;
}

int iova_free(struct iova_space *s, uint64_t start, uint64_t bytes)
{
    if (!aligned(start) || !bytes)
        return IOVA_EINVAL;
    uint64_t end = start + up(bytes);
    if (end < start || start < s->base || end > s->limit)
        return IOVA_EINVAL;
    int i = 0;
    while (i < s->n && s->free[i].end <= start)
        i++;
    /* free[i] is the first extent ending after start: it must not overlap. */
    if (i < s->n && s->free[i].start < end)
        return IOVA_EOVERLAP;
    bool join_left = i > 0 && s->free[i - 1].end == start;
    bool join_right = i < s->n && s->free[i].start == end;
    if (join_left && join_right) {
        s->free[i - 1].end = s->free[i].end;
        remove_at(s, i);
    } else if (join_left) {
        s->free[i - 1].end = end;
    } else if (join_right) {
        s->free[i].start = start;
    } else if (!insert_at(s, i, start, end)) {
        return IOVA_EFULL; /* the range stays allocated (leaked, never reused) */
    }
    s->used_bytes -= end - start;
    return IOVA_OK;
}

int iova_reserve(struct iova_space *s, uint64_t start, uint64_t bytes)
{
    if (!aligned(start) || !bytes)
        return IOVA_EINVAL;
    uint64_t end = start + up(bytes);
    if (end < start)
        return IOVA_EINVAL;
    for (int i = 0; i < s->n; i++)
        if (s->free[i].start <= start && end <= s->free[i].end)
            return carve(s, i, start, end);
    return IOVA_EOVERLAP;
}

uint64_t iova_free_bytes(const struct iova_space *s)
{
    uint64_t t = 0;
    for (int i = 0; i < s->n; i++)
        t += s->free[i].end - s->free[i].start;
    return t;
}
