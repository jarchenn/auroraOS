/* 1.0b: the kernel is compiled against the frozen 1.0 ABI table. Every
 * structure layout, call number, errno value and constant listed in
 * tests/abi/abi-1.0.h is a _Static_assert here, so a kernel whose ABI
 * header changed or dropped any of them does not build (docs/abi/). The
 * same table is compiled into libc (user/libc/src/abi_check.c) and the
 * host tests (tests/host/test_abi.c). */
#include "abi/aurora_abi.h"
#include "../../tests/abi/abi-1.0.h"
