/* tty: prints the name of the terminal on standard input, or "not a tty"
 * (status 1). Aurora's terminals have no file-system name of their own;
 * the controlling terminal is /dev/tty. */
#include <stdio.h>
#include <unistd.h>

int main(void)
{
    const char *n = ttyname(0);
    puts(n ? n : "not a tty");
    return n ? 0 : 1;
}
