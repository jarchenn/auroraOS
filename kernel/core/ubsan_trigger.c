/* 0.9c: deliberate undefined behaviour for the UBSan self-test. This file
 * IS compiled with -fsanitize=undefined (unlike the UBSan runtime itself),
 * so the shift below is instrumented and reported. Test builds only. */
#include "types.h"

#ifdef AURORA_TEST
uint32_t harden_ubsan_trigger(volatile int shift);
uint32_t harden_ubsan_trigger(volatile int shift)
{
    volatile uint32_t x = 1;
    return x << shift; /* shift >= 32: shift exponent too large */
}
#endif
