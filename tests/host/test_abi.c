/* 1.0b: the frozen 1.0 interfaces, checked on the host.
 *
 * The tables in tests/abi/ were generated once, at the 1.0 freeze, by
 * tools/abi_freeze.py. Each line is compiled here twice: as a
 * _Static_assert (the build of this test fails when the headers changed
 * anything the table lists) and as a run-time check that counts and names
 * every item, so the result shows how much of the ABI is pinned. The same
 * tables are compiled into the kernel (kernel/core/abi_frozen.c), libc
 * (user/libc/src/abi_check.c) and the display protocol code
 * (user/gui/common/proto.c). The policy is in docs/abi/README.md. */
#include "harness.h"
#undef SYS_OPEN /* Windows' <stdio.h> defines one; the ABI's is an enum constant */
#include <stddef.h>
#include "abi/aurora_abi.h"
#include "gui/proto.h"
#include "../../user/bin/mixproto.h"

/* compile time */
#include "../abi/abi-1.0.h"
#include "../abi/proto-1.0.h"

/* run time: the same lines as counted checks */
static int n_size, n_off, n_const;
#undef ABI_SIZE
#undef ABI_ALIGN
#undef ABI_OFF
#undef ABI_CONST
#undef ABI_OFF0
#define ABI_SIZE(T, n) CHECK_EQ(sizeof(struct T), (n)); n_size++;
#define ABI_ALIGN(T, n) CHECK_EQ(_Alignof(struct T), (n));
#define ABI_OFF(T, f, o, n)                                  \
    CHECK_EQ(offsetof(struct T, f), (o));                    \
    CHECK_EQ(sizeof(((struct T *)0)->f), (n));               \
    n_off++;
#define ABI_OFF0(T, f, o) CHECK_EQ(offsetof(struct T, f), (o)); n_off++;
#define ABI_CONST(name, v) CHECK_EQ((unsigned long long)(name), (v)); n_const++;

TEST(frozen_abi_1_0)
{
#include "../abi/abi-1.0.h"
}

TEST(frozen_protocols_1_0)
{
#include "../abi/proto-1.0.h"
}

TEST(version_numbers)
{
    /* the major numbers are frozen; the minor numbers start at 0 in 1.0 */
    CHECK_EQ(AURORA_ABI_MAJOR, 1);
    CHECK_EQ(AURORA_ABI_VERSION >> 16, AURORA_ABI_MAJOR);
    CHECK_EQ(PROTO_VERSION_MAJOR(PROTO_VERSION), PROTO_MAJOR);
    CHECK_EQ(PROTO_MAJOR, 1);
    CHECK_EQ(MIX_PROTO_VERSION, 1);
}

TEST(spare_fields_are_last_and_aligned)
{
    /* output structures end in their spare words: 1.x appends meaning there */
    CHECK_EQ(offsetof(struct aurora_stat, spare) + sizeof(((struct aurora_stat *)0)->spare), sizeof(struct aurora_stat));
    CHECK_EQ(offsetof(struct aurora_sysinfo, spare) + 32, sizeof(struct aurora_sysinfo));
    CHECK_EQ(offsetof(struct aurora_spawn, spare) + 32, sizeof(struct aurora_spawn));
    CHECK_EQ(offsetof(struct aurora_thread, spare) + 32, sizeof(struct aurora_thread));
    CHECK_EQ(offsetof(struct aurora_msg, spare) + 16, sizeof(struct aurora_msg));
    CHECK_EQ(offsetof(struct aurora_spawn, pad), offsetof(struct aurora_spawn, fd_map) + 4 * AURORA_SPAWN_FDS);
}

const char *t_suite = "abi";

void run_tests(void)
{
    RUN(frozen_abi_1_0);
    RUN(frozen_protocols_1_0);
    RUN(version_numbers);
    RUN(spare_fields_are_last_and_aligned);
    printf("abi: %d structures, %d members, %d constants frozen\n", n_size, n_off, n_const);
}
