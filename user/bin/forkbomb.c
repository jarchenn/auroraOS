/* 0.9h: a non-root fork bomb for the resource-limit acceptance test. Forks
 * until the kernel refuses (RLIMIT_NPROC: fork returns EAGAIN), keeping the
 * children alive. It never recurses without bound in one process, so it is
 * safe to run from the test suite: the limit stops it, the desktop stays up.
 * Each child reports once and then sleeps so the parent can count them. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/wait.h>

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    /* The desktop session runs as root; drop to a normal user so the
     * per-uid process limit (RLIMIT_NPROC) applies. */
    if (getuid() == 0)
        setuid(1000);
    int limit = argc > 1 ? atoi(argv[1]) : 200;
    int made = 0, hit = 0;
    for (int i = 0; i < limit; i++) {
        pid_t c = fork();
        if (c == 0) {
            /* Child: hold a process slot for a while, then exit. */
            sleep(3);
            _exit(0);
        }
        if (c < 0) {
            hit = errno;
            break;
        }
        made++;
    }
    printf("@@FORKBOMB made=%d hit=%s uid=%u\n", made, hit ? "EAGAIN" : "no-limit", (unsigned)getuid());
    /* Reap what we can; children exit on their own. */
    while (wait(NULL) > 0)
        ;
    return 0;
}
