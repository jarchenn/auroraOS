/* forktest [N]: N fork/exit cycles (default 1000). Each child touches some
 * memory (copy-on-write faults) and exits with i % 256; the parent checks
 * every status. The free page count is compared before and after: every
 * page of every child (data, stack, page tables, kernel stack) must come
 * back. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <aurora.h>

static char data[16384] = "x";

struct snap {
    uint64_t free_pages, heap_pages, heap_allocs;
};

static struct snap snapshot(void)
{
    /* A dead task's kernel stack is freed by the next context switch on its
     * CPU; give every CPU a moment so the count is not caught mid-way. */
    usleep(100000);
    struct aurora_sysinfo si;
    aurora_sysinfo(&si);
    struct aurora_klog k;
    memset(&k, 0, sizeof k);
    aurora_klog(&k);
    return (struct snap){ si.free_pages, k.heap_mapped / 4096, k.heap_allocs };
}

static int cycle(int i)
{
    pid_t p = fork();
    if (p < 0) {
        perror("forktest: fork");
        return -1;
    }
    if (p == 0) {
        for (size_t k = 0; k < sizeof data; k += 4096)
            data[k] = (char)i; /* copy-on-write */
        volatile char stack[8192];
        stack[0] = (char)i;
        _exit(i & 0xff);
    }
    int st = 0;
    if (waitpid(p, &st, 0) != p || !WIFEXITED(st) || WEXITSTATUS(st) != (i & 0xff)) {
        printf("forktest: cycle %d: bad status %#x\n", i, st);
        return -1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    int n = argc > 1 ? atoi(argv[1]) : 1000;
    setvbuf(stdout, NULL, _IOLBF, 0);
    /* Warm up: stdio buffers, heap and page tables of the parent. */
    for (int i = 0; i < 3; i++)
        if (cycle(i))
            return 1;
    struct snap b = snapshot();
    int bad = 0;
    for (int i = 0; i < n && !bad; i++)
        bad = cycle(i) != 0;
    struct snap a = snapshot();
    /* The kernel heap keeps pages it has mapped (it never shrinks), so a
     * higher heap high-water mark during the loop takes pages from the free
     * count without anything leaking (seen once at -smp 4 in the 0.9.0
     * merge run: one page). Every page must come back except exactly those
     * the heap now holds in addition, and the kernel heap object count must
     * be back at its baseline: a per-cycle object leak would add 1000, the
     * slack of 16 covers objects the idle desktop and network task hold
     * at either instant. */
    uint64_t heap_grew = a.heap_pages - b.heap_pages;
    int ok = a.free_pages + heap_grew == b.free_pages && a.heap_allocs <= b.heap_allocs + 16;
    /* two short lines: the Terminal wraps at 80 columns */
    printf("forktest: heap +%llu pages, objects %llu -> %llu\n", (unsigned long long)heap_grew,
           (unsigned long long)b.heap_allocs, (unsigned long long)a.heap_allocs);
    printf("forktest: %d cycles, free pages before %llu after %llu (%s)\n", n, (unsigned long long)b.free_pages,
           (unsigned long long)a.free_pages, ok ? "baseline restored" : "LEAK");
    return bad || !ok;
}
