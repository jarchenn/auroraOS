/* 1.2 test program, dynamically linked: shows lazy binding and ASLR.
 *
 *   dlprobe          "before", then the first call of strtol() (bound by
 *                    ld.so at that moment when lazy), then "after", then
 *                    the addresses of libc's strtol and environ, a TLS
 *                    variable (errno) and a thread's errno, and the result
 *                    of a constructor and of printf with doubles.
 * Run with LD_DEBUG=bindings (or LD_BIND_NOW=1) by tools/dynlink_test.py;
 * markers go to standard error, unbuffered, so they interleave with
 * ld.so's own messages in order. */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern char **environ;
static int ctor_ran;
__attribute__((constructor)) static void ctor(void) { ctor_ran = 42; }

static void mark(const char *s) { write(2, s, strlen(s)); }

static void *thread_main(void *arg)
{
    (void)arg;
    errno = 7;
    return (void *)(long)errno;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    mark("dlprobe: before\n");
    static volatile char num[] = "-1234"; /* not a constant: the call stays */
    long v = labs(strtol((const char *)num, NULL, 10));
    mark("dlprobe: after\n");
    errno = 3;
    pthread_t t;
    void *res = NULL;
    if (pthread_create(&t, NULL, thread_main, NULL) == 0)
        pthread_join(t, &res);
    printf("labs %ld ctor %d errno %d thread-errno %ld float %.3f\n", v, ctor_ran, errno, (long)res, 3.14159 * 2);
    printf("addr strtol %p environ %p errno %p\n", (void *)strtol, (void *)&environ, (void *)&errno);
    return 0;
}
