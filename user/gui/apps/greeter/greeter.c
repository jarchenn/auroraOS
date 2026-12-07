/* Greeter: the worked example of docs/developer-guide.md ("Write a toolkit
 * app"). A window with a text field, two buttons and two labels, built
 * with the toolkit (gui/tk.h). Type a name, press Enter or click Greet:
 * the greeting and a counter update. Reset clears both. Started from the
 * Terminal with `greeter` (it is an ordinary process that talks to the
 * display server). Test builds report each greeting on the serial log
 * (tools/guide_test.py checks them). */
#include "desktop/desktop.h"
#include "gui/tk.h"
#include "apps/app_util.h"
#include "lib.h"
#include <aurora.h>
#include <stdio.h>

static struct {
    struct tk_panel panel;              /* owns every widget of the window */
    struct tk_widget *name, *greeting, *count;
    int greeted;
} G;

static void update_count(void)
{
    char buf[64];
    snprintf(buf, sizeof buf, "Greetings so far: %d", G.greeted);
    tk_set_text(G.count, buf);
}

/* Callbacks: the toolkit calls them with the widget and its ctx. */
static void greet(struct tk_widget *w, void *ctx)
{
    (void)w;
    (void)ctx;
    const char *who = G.name->text[0] ? G.name->text : "world";
    char buf[TK_TEXT_MAX];
    snprintf(buf, sizeof buf, "Hello, %s!", who);
    tk_set_text(G.greeting, buf);
    G.greeted++;
    update_count();
#ifdef AURORA_TEST
    aurora_test_event("GREETER greeting=\"%s\" count=%d", buf, G.greeted);
#endif
    wm_invalidate(G.panel.win);
}

static void reset(struct tk_widget *w, void *ctx)
{
    (void)w;
    (void)ctx;
    tk_set_text(G.name, "");
    tk_set_text(G.greeting, "Type a name and press Enter.");
    G.greeted = 0;
    update_count();
    tk_focus(&G.panel, G.name);
#ifdef AURORA_TEST
    aurora_test_event("GREETER reset=1");
#endif
    wm_invalidate(G.panel.win);
}

/* Window callbacks: draw the background, hand everything else to the panel. */
static void render(struct window *w, struct surface *s)
{
    (void)w;
    draw_fill(s, rect_make(0, 0, s->w, s->h), g_theme->win_bg);
    tk_render(&G.panel, s);
}

static void key(struct window *w, const struct key_event *e)
{
    if (tk_key(&G.panel, e))
        wm_invalidate(w);
    else if (e->key == KEY_ESC)
        wm_request_close(w);
}

static void text(struct window *w, const char *utf8)
{
    if (tk_text(&G.panel, utf8))
        wm_invalidate(w);
}

static void mouse(struct window *w, const struct win_mouse *m)
{
    if (tk_mouse(&G.panel, m))
        wm_invalidate(w);
}

static void tick(struct window *w, uint64_t now)
{
    (void)w;
    tk_tick(&G.panel, now); /* blinks the caret */
}

static const struct window_ops ops = { .render = render, .key = key, .text = text, .mouse = mouse, .tick = tick };

static struct window *greeter_open(const char *arg)
{
    struct window *w = wm_create(APP_OTHER, "Greeter", 420, 220, &ops, NULL);
    if (!w)
        return NULL;
    tk_init(&G.panel, w);
    struct tk_widget *title = tk_add(&G.panel, TK_LABEL, rect_make(24, 20, 372, 28), "Hello, toolkit");
    title->style = 3; /* title */
    G.name = tk_add(&G.panel, TK_FIELD, rect_make(24, 64, 260, 28), arg ? arg : "");
    str_copy(G.name->placeholder, "Your name", sizeof G.name->placeholder);
    G.name->on_activate = greet; /* Enter in the field */
    struct tk_widget *b = tk_add(&G.panel, TK_BUTTON, rect_make(296, 64, 100, 28), "Greet");
    b->style = BTN_PRIMARY;
    b->on_activate = greet;
    G.greeting = tk_add(&G.panel, TK_LABEL, rect_make(24, 110, 372, 24), "Type a name and press Enter.");
    G.count = tk_add(&G.panel, TK_LABEL, rect_make(24, 140, 260, 22), "");
    G.count->style = 1; /* dim */
    struct tk_widget *r = tk_add(&G.panel, TK_BUTTON, rect_make(296, 170, 100, 28), "Reset");
    r->on_activate = reset;
    update_count();
    tk_focus(&G.panel, G.name);
#ifdef AURORA_TEST
    aurora_test_event("GREETER open=1");
#endif
    return w;
}

int main(int argc, char **argv) { return app_main(APP_OTHER, "Greeter", greeter_open, argc, argv); }
