/* eject NAME: safe removal of the stick mounted at /media/NAME (1.7).
 * Writes everything back, flushes the device's cache and unmounts; fails
 * while a file on it is open. Same as `media eject NAME`. */
#include <aurora.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: eject NAME   (a name under /media; see `media`)\n");
        return 2;
    }
    const char *name = argv[1];
    if (!strncmp(name, "/media/", 7))
        name += 7;
    if (aurora_media_eject(name) != 0) {
        if (errno == EBUSY)
            fprintf(stderr, "eject: /media/%s: a file on it is still open; close it and try again\n", name);
        else
            fprintf(stderr, "eject: /media/%s: %s\n", name, strerror(errno));
        return 1;
    }
    printf("/media/%s can be removed safely\n", name);
    return 0;
}
