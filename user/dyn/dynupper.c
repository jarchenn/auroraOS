/* 1.2 test program, dynamically linked: copies input lines to the output
 * in upper case (getline and toupper from the shared libc). */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>

int main(void)
{
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, stdin)) > 0) {
        for (ssize_t i = 0; i < n; i++)
            line[i] = (char)toupper((unsigned char)line[i]);
        fputs(line, stdout);
        if (line[n - 1] != '\n')
            putchar('\n');
    }
    free(line);
    return 0;
}
