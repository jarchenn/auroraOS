/* media: removable media mounted at /media (1.7).
 *   media                 list mounted sticks
 *   media eject NAME      write everything back and unmount (also `eject NAME`)
 *   media mount DEVICE    mount a device by hand (root), e.g. usb0p1
 * Exit status 0 on success; eject fails (EBUSY) while a file on the stick
 * is open. */
#include <aurora.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

static int list(void)
{
    struct aurora_media m[8];
    int n = aurora_media_list(m, 8);
    if (n < 0) {
        perror("media");
        return 1;
    }
    if (n == 0)
        printf("no removable media mounted\n");
    for (int i = 0; i < n && i < 8; i++)
        printf("/media/%s  %s  %s%s  %u files  %u folders  label \"%s\"%s\n", m[i].name, m[i].dev, m[i].type,
               (m[i].flags & AURORA_MEDIA_RO) ? " (read-only)" : "", m[i].files, m[i].dirs, m[i].label,
               m[i].skipped ? "  (some entries not shown)" : "");
    return 0;
}

static int eject(const char *name)
{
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

int main(int argc, char **argv)
{
    const char *self = strrchr(argv[0], '/') ? strrchr(argv[0], '/') + 1 : argv[0];
    if (!strcmp(self, "eject")) {
        if (argc != 2) {
            fprintf(stderr, "usage: eject NAME\n");
            return 2;
        }
        return eject(argv[1]);
    }
    if (argc == 1)
        return list();
    if (argc == 3 && !strcmp(argv[1], "eject"))
        return eject(argv[2]);
    if (argc == 3 && !strcmp(argv[1], "mount")) {
        if (aurora_media_mount(argv[2]) != 0) {
            fprintf(stderr, "media mount %s: %s\n", argv[2], strerror(errno));
            return 1;
        }
        return list();
    }
    fprintf(stderr, "usage: media | media eject NAME | media mount DEVICE\n");
    return 2;
}
