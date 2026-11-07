/* poweroff [-r]: syncs and switches the machine off (ACPI S5), or restarts
 * it with -r. The same as the Terminal's built-in commands, for scripts
 * run by sh (0.8: the installer test). Root only. */
#include <aurora.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    int how = (argc > 1 && !strcmp(argv[1], "-r")) ? 1 : 2;
    if (aurora_power(how) < 0) {
        fprintf(stderr, "poweroff: %s\n", strerror(errno));
        return 1;
    }
    return 0;
}
