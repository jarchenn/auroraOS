/* 0.9c: minimal UBSan runtime for the kernel (test and fuzz builds compile
 * with -fsanitize=undefined minus the checks listed in tools/build.py).
 * A report is logged once per source location with "UBSAN:" (the guest test
 * suites fail on it) and counted; execution continues. A hardening self-test
 * may expect a report (core/harden.c). Never compiled with -fsanitize. */
#include "core/harden.h"
#include "core/log.h"
#include "lib.h"

struct src_loc {
    const char *file;
    uint32_t line, column;
};

static uint64_t reports;
uint64_t ubsan_reports(void) { return __atomic_load_n(&reports, __ATOMIC_RELAXED); }

#define SEEN_MAX 64
static const void *seen[SEEN_MAX];
static int nseen;

static void report(const char *what, const struct src_loc *loc)
{
    if (harden_ubsan_armed())
        harden_ubsan_report(what); /* does not return */
    __atomic_add_fetch(&reports, 1, __ATOMIC_RELAXED);
    for (int i = 0; i < nseen; i++)
        if (seen[i] == loc)
            return;
    if (nseen < SEEN_MAX)
        seen[nseen++] = loc;
    klog("UBSAN: %s at %s:%u:%u", what, loc ? loc->file : "?", loc ? loc->line : 0, loc ? loc->column : 0);
}

/* Every handler takes the source location as its first data member. */
#define H1(name, what) \
    void __ubsan_handle_##name(void *d); \
    void __ubsan_handle_##name(void *d) { report(what, (const struct src_loc *)d); }
#define H2(name, what) \
    void __ubsan_handle_##name(void *d, void *a); \
    void __ubsan_handle_##name(void *d, void *a) { (void)a; report(what, (const struct src_loc *)d); }
#define H3(name, what) \
    void __ubsan_handle_##name(void *d, void *a, void *b); \
    void __ubsan_handle_##name(void *d, void *a, void *b) { (void)a; (void)b; report(what, (const struct src_loc *)d); }

H2(type_mismatch_v1, "misaligned or null access")
H3(add_overflow, "signed addition overflow")
H3(sub_overflow, "signed subtraction overflow")
H3(mul_overflow, "signed multiplication overflow")
H2(negate_overflow, "signed negation overflow")
H3(divrem_overflow, "division overflow or by zero")
H3(shift_out_of_bounds, "shift out of bounds")
H2(out_of_bounds, "array index out of bounds")
H1(builtin_unreachable, "__builtin_unreachable reached")
H1(missing_return, "missing return value")
H2(vla_bound_not_positive, "non-positive VLA bound")
H2(load_invalid_value, "invalid bool or enum value")
H1(nonnull_arg, "null passed as nonnull argument")
H1(nonnull_return_v1, "null returned from nonnull function")
H3(pointer_overflow, "pointer arithmetic overflow")
H1(invalid_builtin, "invalid builtin argument")
H3(alignment_assumption, "alignment assumption violated")
H3(implicit_conversion, "implicit conversion changed the value")
H3(float_cast_overflow, "float cast overflow")
