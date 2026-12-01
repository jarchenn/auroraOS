/* tlsalign: TLS layout check for a 64-byte-aligned TLS segment (merge
 * 0.8+0.9). 0.8 fixed the TLS block rounding for 8-aligned segments
 * (stderrtest); 0.9 made programs static PIE, so the TLS image is found
 * through AT_BASE. This program has a TLS segment with p_align 64 and a
 * size that is not a multiple of 64, and checks in the main thread and in
 * a second thread that every variable is aligned and holds its initial
 * value (a wrong rounding or a missing load bias shows up here).
 *   tlsalign            prints "tlsalign: ok ..." or "tlsalign: FAIL ..." */
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static _Thread_local _Alignas(64) unsigned char big[100] = { 1, 2, 3, 4, 5 };
static _Thread_local long eight = 0x0123456789abcdefL;
static _Thread_local int zero;
static _Thread_local char tail[3] = "ok";

static int check(const char *who)
{
    int bad = 0;
    if ((uintptr_t)big % 64) {
        printf("tlsalign: FAIL %s: big at %% 64 = %u\n", who, (unsigned)((uintptr_t)big % 64));
        bad++;
    }
    if ((uintptr_t)&eight % 8) {
        printf("tlsalign: FAIL %s: long misaligned\n", who);
        bad++;
    }
    if (big[0] != 1 || big[4] != 5 || big[99] != 0 || eight != 0x0123456789abcdefL || zero != 0 ||
        strcmp(tail, "ok")) {
        printf("tlsalign: FAIL %s: initial values wrong (big[0]=%u eight=%lx zero=%d tail=%.2s)\n", who, big[0],
               (unsigned long)eight, zero, tail);
        bad++;
    }
    /* each thread has its own copy */
    big[0] = 9;
    zero = 7;
    errno = 0;
    return bad;
}

static void *thread(void *arg)
{
    (void)arg;
    return (void *)(intptr_t)check("thread");
}

int main(void)
{
    int bad = check("main");
    pthread_t t;
    void *r = NULL;
    if (pthread_create(&t, NULL, thread, NULL) || pthread_join(t, &r)) {
        printf("tlsalign: FAIL cannot run a thread\n");
        return 1;
    }
    bad += (int)(intptr_t)r;
    if (big[0] != 9 || zero != 7) {
        printf("tlsalign: FAIL main's copy changed by the thread\n");
        bad++;
    }
    if (!bad)
        printf("tlsalign: ok (64-aligned TLS segment, main thread and a second thread)\n");
    return bad ? 1 : 0;
}
