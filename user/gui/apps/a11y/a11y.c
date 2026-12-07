/* a11y (1.6): prints the accessibility tree of every window (or of the
 * focused one with -f) as the display server collects it from the apps:
 * one line per node, indented by depth: role, name, value, state.
 *
 *   a11y [-f]
 *
 * It is an ordinary display client without a window. */
#include "desktop/desktop.h"
#include "lib.h"
#include <stdio.h>
#include <string.h>

static int windows_seen;

static void tree(void *ctx, const struct m_a11y_tree *t, const struct a11y_node *n, int count)
{
    (void)ctx;
    if (count < 0) {
        printf("a11y: %d window(s)\n", windows_seen);
        fflush(stdout);
        ui_quit();
        return;
    }
    windows_seen++;
    printf("window %u app=%s nodes=%d\n", t->window, t->app, count);
    for (int i = 0; i < count; i++) {
        char ind[40];
        int d = MIN((int)n[i].depth + 1, 18);
        memset(ind, ' ', (size_t)d * 2);
        ind[d * 2] = 0;
        printf("%s%s \"%s\"%s%s%s%s%s @%d,%d %dx%d\n", ind, a11y_role_name(n[i].role), n[i].name,
               n[i].value[0] ? " value=\"" : "", n[i].value, n[i].value[0] ? "\"" : "",
               (n[i].state & A11Y_FOCUSED) ? " focused" : "", (n[i].state & A11Y_SELECTED) ? " selected" : "",
               n[i].x, n[i].y, n[i].w, n[i].h);
    }
    fflush(stdout);
}

int main(int argc, char **argv)
{
    bool focused = argc > 1 && !strcmp(argv[1], "-f");
    if (!ui_init(APP_OTHER, "a11y")) {
        fprintf(stderr, "a11y: the display server is not running\n");
        return 1;
    }
    ui_keep_running(true);
    ui_a11y_query(focused ? 0xFFFFFFFFu : 0, tree, NULL);
    return ui_run();
}
