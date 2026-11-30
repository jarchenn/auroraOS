/* Screen reader (2.4): says what has the focus, on 1.6's accessibility
 * trees. Ctrl+Alt+S turns it on (the display server starts this program)
 * and off. The server tells it when the focused window changes, a key
 * went to that window, a menu item is selected, a notification arrives or
 * the desktop changes (C_A11Y_WATCH / S_A11Y_EVENT); after a window change
 * or a key it asks for the focused window's tree and says the focused
 * control: name, role, value, state.
 *
 * Aurora has no speech synthesizer yet (D-2.4-11): the "spoken" text is
 * the output stream, one utterance per line, written to ~/.speech.log
 * (and the serial log of test builds), where a synthesizer or a braille
 * display driver would read it. */
#include "desktop/desktop.h"
#include "gui/i18n.h"
#include "apps/app_util.h"
#include "lib.h"
#include <stdio.h>
#include <string.h>

static struct {
    FILE *log;
    int timer;
    uint32_t window;
    char last[256];
} R = { .timer = -1 };

static void speak(const char *text)
{
    if (!text[0] || !strcmp(text, R.last))
        return;
    str_copy(R.last, text, sizeof R.last);
    if (R.log) {
        fprintf(R.log, "%llu %s\n", (unsigned long long)gui_now_ms(), text);
        fflush(R.log);
    }
    printf("reader: %s\n", text);
    fflush(stdout);
    TEST_EVENT("SPEAK text=%s", text);
}

/* The deepest focused node of the focused window, said as "name, role,
 * value, state". */
static void tree(void *ctx, const struct m_a11y_tree *t, const struct a11y_node *n, int count)
{
    (void)ctx;
    (void)t;
    if (count <= 0)
        return;
    int best = -1;
    for (int i = 0; i < count; i++)
        if ((n[i].state & A11Y_FOCUSED) && (best < 0 || n[i].depth >= n[best].depth))
            best = i;
    if (best < 0)
        return;
    const struct a11y_node *f = &n[best];
    char s[256];
    snprintf(s, sizeof s, "%s, %s%s%s%s%s", f->name[0] ? f->name : _("unnamed"), _(a11y_role_name(f->role)),
             f->value[0] ? ", " : "", f->value, (f->state & A11Y_SELECTED) ? _(", selected") : "",
             (f->state & A11Y_DISABLED) ? _(", dimmed") : "");
    speak(s);
}

static void look(void *ctx)
{
    (void)ctx;
    R.timer = -1;
    ui_a11y_query(0xFFFFFFFFu, tree, NULL);
}

static void look_soon(void)
{
    if (R.timer >= 0)
        ui_timer_cancel(R.timer);
    R.timer = ui_timer_add(150, false, look, NULL); /* after the app has handled the key */
}

static void event(const struct m_a11y_event *e)
{
    char s[256];
    switch (e->kind) {
    case A11Y_EV_FOCUS:
        R.window = e->window;
        snprintf(s, sizeof s, e->window ? _("%s, window") : "%s", e->window ? e->text : _("Desktop"));
        speak(s);
        look_soon();
        break;
    case A11Y_EV_KEY:
        look_soon();
        break;
    case A11Y_EV_MENU:
        snprintf(s, sizeof s, _("%s, menu item"), e->text);
        speak(s);
        break;
    case A11Y_EV_NOTIFY:
        snprintf(s, sizeof s, _("Notification. %s"), e->text);
        speak(s);
        break;
    case A11Y_EV_DESK:
        speak(e->text);
        break;
    case A11Y_EV_QUIT:
        speak(_("Screen reader off"));
        ui_quit();
        break;
    default:
        break;
    }
}

int main(void)
{
    i18n_init("reader");
    char path[160];
    snprintf(path, sizeof path, "%s/.speech.log", app_home());
    R.log = fopen(path, "a");
    if (!ui_init(APP_OTHER, "ScreenReader"))
        return 1;
    ui_keep_running(true);
    ui_a11y_watch(event);
    speak(_("Screen reader on"));
    look_soon();
    return ui_run();
}
