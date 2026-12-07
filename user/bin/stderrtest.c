/* stderrtest: writes to stderr before any other stdio use (regression test
 * for 0.8: `install` crashed in vfprintf on its first fprintf(stderr)). */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "big")) {
        static char big[100000];
        big[0] = 1;
        fprintf(stderr, "stderrtest: big %d\n", big[0]);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "mixed")) {
        printf("stderrtest: stdout first\n");
        int fd = open("/dev/boot/nonexistent", O_RDONLY);
        fprintf(stderr, "stderrtest: then stderr (%d, %s)\n", fd, strerror(errno));
        return 0;
    }
    fprintf(stderr, "stderrtest: ok\n");
    return 0;
}
