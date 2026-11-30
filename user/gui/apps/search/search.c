/* Search (2.4): finds files by name in the session's index (user/bin/
 * indexd.c). Ctrl+Alt+Space or the Apps menu opens it. Type to search;
 * Down (or Tab) moves to the results, Enter opens the selected file in
 * the app for its kind (app_for_path), Escape closes the window. */
#include "desktop/desktop.h"
#include "gui/tk.h"
#include "apps/app_util.h"
#include "lib.h"
#include <aurora.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAX_HITS 200
#define KEY_LEN 32

static struct {
    struct tk_panel panel;
    struct tk_widget *field, *list, *status;
    char *hits[MAX_HITS];
    int nhits;
    char buf[60001];
} S;

/* One query to indexd: "<key> <text>" -> newline-separated paths. */
static int ask(const char *q)
{
    char kp[256], k[KEY_LEN + 1] = "", name[48];
    snprintf(kp, sizeof kp, "%s/.searchkey", app_home());
    snprintf(name, sizeof name, "search.%u", (unsigned)getuid());
    int kfd = open(kp, O_RDONLY | O_CLOEXEC);
    long kn = kfd >= 0 ? read(kfd, k, KEY_LEN) : -1;
    if (kfd >= 0)
        close(kfd);
    if (kn != KEY_LEN)
        return -1;
    int s = aurora_local_connect(name, O_CLOEXEC);
    if (s < 0)
        return -1;
    char req[512];
    int l = snprintf(req, sizeof req, "%s %s", k, q);
    long n = -1;
    if (write(s, req, (size_t)l) == l)
        n = read(s, S.buf, sizeof S.buf - 1);
    close(s);
    if (n < 0)
        return -1;
    S.buf[n] = 0;
    return (int)n;
}

static const char *item(void *ctx, int i, int *icon)
{
    (void)ctx;
    *icon = !strcmp(app_for_path(S.hits[i]), "files") ? 1 : 2;
    return S.hits[i];
}

static void run_query(struct tk_widget *w, void *ctx)
{
    (void)w;
    (void)ctx;
    for (int i = 0; i < S.nhits; i++)
        free(S.hits[i]);
    S.nhits = 0;
    char st[96] = "Type part of a file name";
    if (S.field->text[0]) {
        int n = ask(S.field->text);
        if (n < 0) {
            str_copy(st, "The search service is not running", sizeof st);
        } else {
            for (char *s = S.buf; *s && S.nhits < MAX_HITS;) {
                char *nl = strchr(s, '\n');
                if (nl)
                    *nl = 0;
                if (*s == '/')
                    S.hits[S.nhits++] = strdup(s);
                if (!nl)
                    break;
                s = nl + 1;
            }
            snprintf(st, sizeof st, "%d match%s", S.nhits, S.nhits == 1 ? "" : "es");
        }
    }
    tk_set_text(S.status, st);
    tk_list_set(S.list, S.nhits, item, NULL);
    tk_list_select(S.list, S.nhits ? 0 : -1);
    TEST_EVENT("SEARCH query=\"%s\" hits=%d first=%s", S.field->text, S.nhits, S.nhits ? S.hits[0] : "-");
    wm_invalidate(S.panel.win);
}

static void open_hit(struct tk_widget *w, void *ctx)
{
    (void)w;
    (void)ctx;
    int i = S.list->selected;
    if (i < 0 || i >= S.nhits)
        return;
    const char *app = app_for_path(S.hits[i]);
    TEST_EVENT("SEARCH_OPEN path=%s app=%s", S.hits[i], app);
    ui_launch(app, S.hits[i]);
}

static void render(struct window *w, struct surface *s)
{
    (void)w;
    draw_fill(s, rect_make(0, 0, s->w, s->h), g_theme->win_bg);
    tk_render(&S.panel, s);
}

static void key(struct window *w, const struct key_event *e)
{
    if (e->key == KEY_DOWN && tk_focused(&S.panel) == S.field && S.nhits) {
        tk_focus(&S.panel, S.list);
        wm_invalidate(w);
        return;
    }
    if (e->key == KEY_ENTER && tk_focused(&S.panel) == S.field) {
        open_hit(NULL, NULL);
        return;
    }
    if (tk_key(&S.panel, e))
        wm_invalidate(w);
    else if (e->key == KEY_ESC)
        wm_request_close(w);
}

static void text(struct window *w, const char *utf8)
{
    if (tk_text(&S.panel, utf8))
        wm_invalidate(w);
}

static void mouse(struct window *w, const struct win_mouse *m)
{
    if (tk_mouse(&S.panel, m))
        wm_invalidate(w);
}

static void tick(struct window *w, uint64_t now)
{
    (void)w;
    tk_tick(&S.panel, now);
}

static void resized(struct window *w)
{
    struct surface *s = &w->content;
    S.field->r.w = s->w - 32;
    S.list->r = rect_make(16, 56, s->w - 32, s->h - 56 - 34);
    S.status->r = rect_make(16, s->h - 30, s->w - 32, 22);
    wm_invalidate(w);
}

static int a11y(struct window *w, struct a11y_node *out, int max)
{
    (void)w;
    return tk_a11y(&S.panel, out, max, 1);
}

static const struct window_ops ops = { .render = render, .key = key, .text = text, .mouse = mouse, .tick = tick,
                                       .resized = resized, .a11y = a11y };

static struct window *search_open(const char *arg)
{
    struct window *w = wm_first();
    if (!w) {
        w = wm_create_ex(APP_OTHER, "Search", 560, 380, WINF_RESIZABLE, 360, 200, 0, 0, &ops, NULL);
        if (!w)
            return NULL;
        tk_init(&S.panel, w);
        S.field = tk_add(&S.panel, TK_FIELD, rect_make(16, 16, 528, 30), "");
        str_copy(S.field->placeholder, "Search files by name", sizeof S.field->placeholder);
        S.field->on_change = run_query;
        S.field->on_activate = open_hit;
        S.list = tk_add(&S.panel, TK_LIST, rect_make(16, 56, 528, 290), NULL);
        S.list->on_activate = open_hit;
        S.status = tk_add(&S.panel, TK_LABEL, rect_make(16, 350, 528, 22), "Type part of a file name");
        S.status->style = 1;
    }
    if (arg) {
        tk_set_text(S.field, arg);
        run_query(NULL, NULL);
    }
    tk_focus(&S.panel, S.field);
    wm_focus(w);
    return w;
}

int main(int argc, char **argv) { return app_main(APP_OTHER, "Search", search_open, argc, argv); }
