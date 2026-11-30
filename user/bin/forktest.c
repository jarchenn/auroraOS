/* forktest [N]: N fork/exit cycles (default 1000). Each child touches some
 * memory (copy-on-write faults) and exits with i % 256; the parent checks
 * every status. The free page count is compared before and after: every
 * page of every child (data, stack, page tables, kernel stack) must come
 * back.
 *
 * forktest wide K [ROUNDS]: K children alive at the same time (each blocks
 * on a pipe until the parent closes it), ROUNDS times (default 3). The
 * first round raises the number of tasks above anything the system has
 * run before; the free page count must still return to the value before
 * it (kernel stacks of new task slots, their page tables, process
 * structures). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/wait.h>
#include <aurora.h>

static char data[16384] = "x";

struct snap {
    uint64_t free, heap_mapped, heap_allocs, ktables, others_kib, self_kib;
    char who[320]; /* name:KiB of every other process */
};

static struct aurora_procs procs;

static struct snap free_pages(void)
{
    /* The count must be read once the rest of the system is quiet: a dead
     * task's kernel stack is freed by the next context switch on its CPU,
     * and right after the Terminal started us the Terminal, the display
     * server and the kernel's message buffers are still reacting to the
     * command (a few pages, given back within a second unloaded but up to
     * minutes when the host starves the guest). Wait until the free count
     * has not changed for 2 s of guest time (at most 120 s). */
    struct snap n;
    struct aurora_sysinfo si;
    struct aurora_klog k;
    uint64_t last = UINT64_MAX;
    for (int stable = 0, i = 0; stable < 20 && i < 1200; i++) {
        usleep(100000);
        memset(&si, 0, sizeof si);
        aurora_sysinfo(&si);
        stable = si.free_pages == last ? stable + 1 : 0;
        last = si.free_pages;
    }
    memset(&k, 0, sizeof k);
    aurora_klog(&k);
    n.free = si.free_pages;
    n.heap_mapped = k.heap_mapped;
    n.heap_allocs = k.heap_allocs;
    n.ktables = k.kernel_table_pages;
    n.others_kib = n.self_kib = 0; /* resident memory of every other process, and ours */
    size_t w = 0;
    n.who[0] = 0;
    if (aurora_proclist(&procs) == 0)
        for (uint32_t i = 0; i < procs.n; i++) {
            if (procs.p[i].pid != getpid()) {
                n.others_kib += procs.p[i].mem_kib;
                if (w < sizeof n.who - 48)
                    w += (size_t)snprintf(n.who + w, sizeof n.who - w, " %s:%llu", procs.p[i].name,
                                          (unsigned long long)procs.p[i].mem_kib);
            } else
                n.self_kib += procs.p[i].mem_kib;
        }
    return n;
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

static int wide_round(int k)
{
    int fds[2];
    if (pipe(fds) != 0) {
        perror("forktest: pipe");
        return -1;
    }
    int started = 0;
    for (int i = 0; i < k; i++) {
        pid_t p = fork();
        if (p < 0)
            break;
        if (p == 0) {
            char c;
            close(fds[1]);
            (void)read(fds[0], &c, 1); /* EOF when the parent closes its end */
            _exit(7);
        }
        started++;
    }
    close(fds[0]);
    close(fds[1]);
    int bad = started != k;
    for (int i = 0; i < started; i++) {
        int st = 0;
        if (wait(&st) < 0 || !WIFEXITED(st) || WEXITSTATUS(st) != 7)
            bad = 1;
    }
    if (bad)
        printf("forktest: wide round: %d of %d children started or exited badly\n", started, k);
    return bad ? -1 : 0;
}

/* 1.0a: the kernel heap maps pages as it grows and, since 1.0, gives its
 * free top back (D-1.0-25): free pages plus the heap's mapped pages are what
 * must come back; the heap's object count shows a kernel leak. */
static long long conserved(struct snap s) { return (long long)s.free + (long long)(s.heap_mapped / 4096); }
static int restored(struct snap before, struct snap after)
{
    return conserved(before) == conserved(after) && after.heap_allocs <= before.heap_allocs + 16;
}

/* Where a difference went; none of these is forktest's own memory. */
static void report(const char *what, struct snap before, struct snap after)
{
    if (before.free == after.free)
        return;
    long long heap = ((long long)after.heap_mapped - (long long)before.heap_mapped) / 1024;
    long long tables = (long long)after.ktables - (long long)before.ktables;
    long long others = (long long)after.others_kib - (long long)before.others_kib;
    long long self = (long long)after.self_kib - (long long)before.self_kib;
    printf("forktest: %s: heap %+lld KiB, ktables %+lld, others %+lld KiB, self %+lld KiB\n", what, heap, tables, others, self);
    aurora_test_event("FORKTEST_LOSS what=%s pages=%lld heap_kib=%lld kernel_tables=%lld others_kib=%lld self_kib=%lld before%s after%s", what,
                      (long long)before.free - (long long)after.free, heap, tables, others, self, before.who,
                      after.who);
}

static int wide(int k, int rounds)
{
    struct snap after[16];
    if (rounds < 1 || rounds > 16)
        rounds = 3;
    /* The first line allocates stdout's buffer; the warm-up runs the code
     * paths of a round (pipe, fork, wait) once, so that pages forktest
     * itself touches for the first time are not counted. Nothing is
     * printed between the counts: the Terminal's scrollback would grow. */
    printf("forktest: wide: %d rounds of %d children alive at once\n", rounds, k);
    if (cycle(0) || wide_round(2))
        return 1;
    (void)free_pages(); /* the first call faults in `procs` after reading the count */
    struct snap before = free_pages();
    for (int r = 0; r < rounds; r++) {
        if (wide_round(k) != 0)
            return 1;
        after[r] = free_pages();
    }
    int bad = 0;
    for (int r = 0; r < rounds; r++) {
        printf("forktest: wide %d/%d, %d children: %llu -> %llu (%s)\n", r + 1, rounds, k,
               (unsigned long long)before.free, (unsigned long long)after[r].free,
               restored(before, after[r]) ? "baseline restored" : "LEAK");
        if (!restored(before, after[r]))
            report("wide", before, after[r]);
        bad |= !restored(before, after[r]);
    }
    return bad;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc > 2 && !strcmp(argv[1], "wide"))
        return wide(atoi(argv[2]), argc > 3 ? atoi(argv[3]) : 3);
    int n = argc > 1 ? atoi(argv[1]) : 1000;
    /* Warm up: stdio buffers, heap and page tables of the parent. */
    for (int i = 0; i < 3; i++)
        if (cycle(i))
            return 1;
    (void)free_pages(); /* the first call faults in `procs` after reading the count */
    struct snap before = free_pages();
    int bad = 0;
    for (int i = 0; i < n && !bad; i++)
        bad = cycle(i) != 0;
    struct snap after = free_pages();
    /* 0.9: the kernel heap keeps pages it has mapped (it never shrinks), so
     * a higher heap high-water mark during the loop takes pages from the
     * free count without anything leaking. Every page must come back except
     * exactly those the heap now holds in addition, and the heap object
     * count must be back at its baseline: a per-cycle object leak would add
     * 1000; the slack of 16 covers objects the idle desktop and network
     * task hold at either instant. */
    long long heap_grew = ((long long)after.heap_mapped - (long long)before.heap_mapped) / 4096;
    int ok = restored(before, after);
    /* two short lines: the Terminal wraps at 80 columns */
    printf("forktest: heap %+lld pages, objects %llu -> %llu\n", heap_grew,
           (unsigned long long)before.heap_allocs, (unsigned long long)after.heap_allocs);
    printf("forktest: %d cycles, free pages before %llu after %llu (%s)\n", n, (unsigned long long)before.free,
           (unsigned long long)after.free, ok ? "baseline restored" : "LEAK");
    if (!ok)
        report("fork", before, after);
    return bad || !ok;
}
