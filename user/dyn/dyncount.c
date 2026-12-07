/* 1.2 test program, dynamically linked: prints "<bytes> <line>" for every
 * input line, the byte count excluding the newline (getline, printf). */
#include <stdio.h>
#include <stdlib.h>

int main(void)
{
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    long total = 0;
    while ((n = getline(&line, &cap, stdin)) > 0) {
        if (line[n - 1] == '\n')
            line[--n] = 0;
        printf("%zd %s\n", n, line);
        total += n;
    }
    printf("total %ld\n", total);
    free(line);
    return 0;
}
