/* memwatch SECONDS [INTERVAL]: where do free pages go while the system
 * idles? Samples the free-page count, the kernel heap's mapped size and
 * every user process's resident pages every INTERVAL seconds (default 10),
 * writes each sample as a test event (serial only, so the Terminal's own
 * scrollback does not grow while it watches), and prints one summary line:
 *
 *   memwatch: N s, free pages A -> B (delta), heap mapped KiB X -> Y,
 *             user resident KiB U -> V, kernel tables +T, unaccounted P pages
 *
 * "unaccounted" is the free-page loss that neither the kernel heap, the
 * kernel's page tables nor user resident memory explains. Exit status 0 when the free count is at or above
 * its first sample. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <aurora.h>

static struct aurora_procs procs;

struct sample {
    uint64_t free, heap_mapped, heap_used, user_kib, ktables;
};

static void take(struct sample *s, int self, int verbose, unsigned t)
{
    struct aurora_sysinfo si;
    struct aurora_klog k;
    memset(&si, 0, sizeof si);
    memset(&k, 0, sizeof k);
    aurora_sysinfo(&si);
    aurora_klog(&k);
    s->free = si.free_pages;
    s->heap_mapped = k.heap_mapped;
    s->heap_used = k.heap_used;
    s->ktables = k.kernel_table_pages;
    s->user_kib = 0;
    char line[600];
    size_t n = 0;
    line[0] = 0;
    if (aurora_proclist(&procs) == 0)
        for (uint32_t i = 0; i < procs.n; i++) {
            if (procs.p[i].pid == self)
                continue; /* our own pages do not change between samples */
            s->user_kib += procs.p[i].mem_kib;
            if (n < sizeof line - 48)
                n += (size_t)snprintf(line + n, sizeof line - n, " %s:%llu", procs.p[i].name,
                                      (unsigned long long)procs.p[i].mem_kib);
        }
    if (verbose)
        aurora_test_event("MEMWATCH t=%u free=%llu heap_mapped=%llu heap_used=%llu ktables=%llu user_kib=%llu%s", t,
                          (unsigned long long)s->free, (unsigned long long)s->heap_mapped,
                          (unsigned long long)s->heap_used, (unsigned long long)s->ktables,
                          (unsigned long long)s->user_kib, line);
}

int main(int argc, char **argv)
{
    unsigned secs = argc > 1 ? (unsigned)atoi(argv[1]) : 60;
    unsigned step = argc > 2 ? (unsigned)atoi(argv[2]) : 10;
    if (!step)
        step = 1;
    setvbuf(stdout, NULL, _IOLBF, 0);
    int self = getpid();
    struct sample first, s;
    /* The Terminal and the display server are still reacting to our own
     * start for a moment: begin once the free count held still for 2 s. */
    /* One untimed sample and sleep first, so that our own first use of
     * those paths (stack, stdio, the sample buffers) is not counted. */
    take(&first, self, 0, 0);
    sleep(1);
    uint64_t last = UINT64_MAX;
    for (int stable = 0, i = 0; stable < 20 && i < 1200; i++) {
        usleep(100000);
        struct aurora_sysinfo si;
        memset(&si, 0, sizeof si);
        aurora_sysinfo(&si);
        stable = si.free_pages == last ? stable + 1 : 0;
        last = si.free_pages;
    }
    take(&first, self, 1, 0);
    s = first;
    for (unsigned t = step; t <= secs; t += step) {
        sleep(step);
        take(&s, self, 1, t);
    }
    long long dfree = (long long)s.free - (long long)first.free;
    long long dheap = ((long long)s.heap_mapped - (long long)first.heap_mapped) / 4096;
    long long duser = ((long long)s.user_kib - (long long)first.user_kib) / 4;
    long long dtab = (long long)s.ktables - (long long)first.ktables;
    printf("memwatch: %u s, free pages %llu -> %llu (%+lld), heap mapped KiB %llu -> %llu, user resident KiB "
           "%llu -> %llu, kernel tables %+lld, unaccounted %lld pages\n",
           secs, (unsigned long long)first.free, (unsigned long long)s.free, dfree,
           (unsigned long long)(first.heap_mapped / 1024), (unsigned long long)(s.heap_mapped / 1024),
           (unsigned long long)first.user_kib, (unsigned long long)s.user_kib, dtab, -dfree - dheap - duser - dtab);
    return s.free >= first.free ? 0 : 1; /* 1.0a: none lost (the heap may give pages back) */
}
