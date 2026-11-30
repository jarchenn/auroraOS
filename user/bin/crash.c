/* crash [null|kernel|ud|stack|gp|deep]: deliberately faults. 2.4: "deep"
 * writes through NULL three calls down (crash_level1 -> 2 -> 3), the
 * backtrace the crash-reporter test checks. The kernel turns
 * the fault into a signal (SIGSEGV, SIGILL) that ends only this process. */
#include <stdio.h>
#include <string.h>

__attribute__((noinline)) static int recurse(int depth)
{
    volatile char pad[512];
    pad[0] = (char)depth;
    if (depth > 1000000000)
        return 0; /* never true within the 8 MiB stack */
    return recurse(depth + 1) + pad[0];
}

__attribute__((noinline)) void crash_level3(volatile int *p)
{
    *p = 42; /* NULL write */
}

__attribute__((noinline)) void crash_level2(volatile int *p)
{
    crash_level3(p);
    __asm__ volatile("" ::: "memory"); /* not a tail call: keeps this frame */
}

__attribute__((noinline)) void crash_level1(volatile int *p)
{
    crash_level2(p);
    __asm__ volatile("" ::: "memory");
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "null";
    printf("crash: about to fault (%s)\n", mode);
    fflush(stdout);
    if (!strcmp(mode, "kernel"))
        return *(volatile int *)0xffffffff80000000ull; /* supervisor-only page */
    if (!strcmp(mode, "ud"))
        __asm__ volatile("ud2");
    if (!strcmp(mode, "stack"))
        return recurse(0); /* runs into the unmapped page below the stack */
    if (!strcmp(mode, "deep"))
        crash_level1((volatile int *)0);
    if (!strcmp(mode, "gp"))
        __asm__ volatile("cli"); /* privileged instruction */
    *(volatile int *)0 = 42; /* NULL write */
    printf("crash: still alive?!\n");
    return 1;
}
