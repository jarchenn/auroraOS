/* Welcome window: shows /system/welcome.txt from the read-only initramfs. */
#include "desktop/desktop.h"
#include "gui/tk.h"
#include "apps/app_util.h"
#include "fs/vfs.h"
#include "lib.h"

static struct {
    uint32_t win_id;
    char text[2048];
    bool loaded;
    bool hover;
} W;

static struct rect start_btn(struct surface *s) { return rect_make(s->w - 150, s->h - 46, 130, 30); }

static void render(struct window *w, struct surface *s)
{
    UNUSED(w);
    const struct theme *t = g_theme;
    draw_fill(s, rect_make(0, 0, s->w, s->h), t->win_bg);
    draw_round_rect_gradient(s, rect_make(24, 22, 56, 56), 14, RGB(0x8E, 0x7C, 0xFF), RGB(0x2A, 0x2F, 0x8A));
    logo_draw(s, 52, 50);
    text_draw(s, FONT_TITLE, 98, 24, "Welcome to Aurora", t->text);
    text_draw(s, FONT_UI, 98, 54, "An original experimental operating system", t->text_dim);
    int32_t y = 100;
    if (W.loaded)
        y = app_draw_wrapped(s, FONT_UI, 24, y, s->w - 48, 19, W.text, t->text);
    else
        y = app_draw_wrapped(s, FONT_UI, 24, y, s->w - 48, 18, "(/system/welcome.txt could not be read)", t->danger);
    struct rect note = rect_make(20, s->h - 92, s->w - 40, 34);
    draw_round_rect(s, note, 6, t->warning_bg, 255, 0xF);
    text_draw_fit(s, FONT_UI, note.x + 10, note.y + 9, app_storage_note(), note.w - 20, t->warning_text);
    widget_button(s, start_btn(s), "Get Started", BTN_PRIMARY, W.hover);
}

static void mouse(struct window *w, const struct win_mouse *m)
{
    bool h = rect_contains(start_btn(&w->content), m->x, m->y);
    if (h != W.hover) {
        W.hover = h;
        wm_invalidate(w);
    }
    if (m->kind == WM_MOUSE_DOWN && h)
        wm_request_close(w);
}

static void key(struct window *w, const struct key_event *e)
{
    if (e->key == KEY_ENTER || e->key == KEY_ESC)
        wm_request_close(w);
}

static void destroyed(struct window *w)
{
    UNUSED(w);
    W.win_id = 0;
}

static void resized(struct window *w) { wm_invalidate(w); }

/* 1.6: accessibility */
static int a11y(struct window *w, struct a11y_node *out, int max)
{
    if (max < 3)
        return 0;
    a11y_node_set(&out[0], A11Y_LABEL, 1, rect_make(98, 24, w->content.w - 120, 26), "Welcome to Aurora", NULL, 0);
    a11y_node_set(&out[1], A11Y_LABEL, 1, rect_make(24, 100, w->content.w - 48, w->content.h - 200), "Introduction",
                  W.text, 0);
    a11y_node_set(&out[2], A11Y_BUTTON, 1, start_btn(&w->content), "Get Started", NULL, A11Y_FOCUSED);
    return 3;
}

static const struct window_ops ops = { .render = render, .mouse = mouse, .key = key, .destroyed = destroyed,
                                       .resized = resized, .a11y = a11y };

static struct window *welcome_open(const char *arg)
{
    (void)arg;
    struct window *w = wm_get(W.win_id);
    if (w) {
        wm_focus(w);
        return w;
    }
    size_t len = 0;
    W.loaded = vfs_read_file("/system/welcome.txt", W.text, sizeof W.text - 1, &len) == VFS_OK;
    W.text[W.loaded ? len : 0] = '\0';
    w = wm_create_ex(APP_WELCOME, "Welcome", 560, 470, 0, 0, 0, 0, 0, &ops, NULL);
    if (w)
        W.win_id = w->id;
    return w;
}

int main(int argc, char **argv) { return app_main(APP_WELCOME, "Welcome", welcome_open, argc, argv); }
