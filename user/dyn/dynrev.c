/* 1.2 test program, dynamically linked: prints each input line reversed
 * (lines read with getline from the shared libc). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, stdin)) > 0) {
        if (line[n - 1] == '\n')
            line[--n] = 0;
        for (ssize_t i = n - 1; i >= 0; i--)
            putchar(line[i]);
        putchar('\n');
    }
    free(line);
    return 0;
}
