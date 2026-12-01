/* stty: only `stty size`: prints the rows and columns of the terminal on
 * standard input, as POSIX stty does. */
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>

int main(int argc, char **argv)
{
    struct winsize w;
    if (argc != 2 || strcmp(argv[1], "size")) {
        fprintf(stderr, "usage: stty size\n");
        return 2;
    }
    if (ioctl(0, TIOCGWINSZ, &w) != 0) {
        fprintf(stderr, "stty: standard input is not a terminal\n");
        return 1;
    }
    printf("%u %u\n", w.ws_row, w.ws_col);
    return 0;
}
