/* notify (2.4): posts a notification to the notification centre.
 *
 *   notify TITLE [BODY]
 *
 * An ordinary display client without a window. */
#include "desktop/desktop.h"
#include <stdio.h>

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: notify TITLE [BODY]\n");
        return 2;
    }
    if (!ui_init(APP_OTHER, "notify")) {
        fprintf(stderr, "notify: the display server is not running\n");
        return 1;
    }
    ui_notify(argv[1], argc > 2 ? argv[2] : "");
    return 0;
}
