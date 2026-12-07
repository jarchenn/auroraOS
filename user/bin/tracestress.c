/* tracestress THREADS MARKS [SPIN]: load for the 1.8 trace acceptance test.
 * THREADS threads each emit MARKS user tracepoints (SYS_TRACE_MARK) with
 * id 100 + thread and arg = sequence number, doing SPIN iterations of busy
 * work between marks, and yield every 64 marks so the scheduler switches
 * (scheduler events). Prints the totals; the host compares them with the
 * records in the trace. */
#include <aurora.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>

static long marks, spin;

static void *worker(void *arg)
{
    long t = (long)arg;
    volatile uint64_t x = 0;
    for (long i = 0; i < marks; i++) {
        aurora_trace_mark(100 + (uint64_t)t, (uint64_t)i);
        for (long k = 0; k < spin; k++)
            x += (uint64_t)k;
        if ((i & 63) == 63)
            sched_yield();
    }
    return NULL;
}

int main(int argc, char **argv)
{
    long threads = argc > 1 ? atol(argv[1]) : 4;
    marks = argc > 2 ? atol(argv[2]) : 10000;
    spin = argc > 3 ? atol(argv[3]) : 200;
    if (threads < 1 || threads > 16)
        threads = 4;
    pthread_t th[16];
    for (long t = 0; t < threads; t++)
        pthread_create(&th[t], NULL, worker, (void *)t);
    for (long t = 0; t < threads; t++)
        pthread_join(th[t], NULL);
    printf("TRACESTRESS threads=%ld marks=%ld total=%ld\n", threads, marks, threads * marks);
    return 0;
}
