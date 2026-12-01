/* 2.4: the notification centre. Apps post with C_NOTIFY (struct
 * m_notify); a banner shows the newest one for a few seconds at the top
 * right of the primary output, and the centre (the bell in the menu bar,
 * or Ctrl+Alt+N) lists the last NOTIFY_MAX of them. From the keyboard:
 * Up/Down select, Delete dismisses one, Shift+Delete clears all, Escape
 * closes. Kept in memory only (D-2.4-3). */
#include "server.h"
#include "notify.h"
#include "compose.h"
#include "lib.h"
#include "gui/i18n.h"
#include <stdio.h>
#include <string.h>

#define NOTIFY_MAX 32
#define BANNER_MS 5000
#define PANEL_W 330
#define ITEM_H 66

struct note {
    char app[32], title[64], body[160];
    uint64_t at;
};

static struct note notes[NOTIFY_MAX]; /* [0] = newest */
static int nnotes, unread, selected;
static bool panel_open;
static uint64_t banner_until;

int notify_count(void) { return nnotes; }
int notify_unread(void) { return unread; }
bool notify_panel_open(void) { return panel_open; }

static struct rect panel_rect(void)
{
    struct rect wa = wm_work_area();
    struct rect p = desktop_primary();
    return rect_make(p.x + p.w - PANEL_W - 8, wa.y + 6, PANEL_W, wa.h - 12);
}

static struct rect banner_rect(void)
{
    struct rect p = desktop_primary();
    return rect_make(p.x + p.w - PANEL_W - 8, MENUBAR_H + 8, PANEL_W, ITEM_H);
}

static void damage(void)
{
    compositor_damage(rect_inset(panel_rect(), -16));
    compositor_damage(rect_inset(banner_rect(), -16));
    compositor_damage(rect_make(0, 0, desktop_width(), MENUBAR_H));
}

static void clean(char *dst, const char *src, size_t cap)
{
    str_copy(dst, src, cap);
    for (char *c = dst; *c; c++)
        if ((unsigned char)*c < 0x20)
            *c = ' ';
}

void notify_post(const char *app, const char *title, const char *body)
{
    if (nnotes == NOTIFY_MAX)
        nnotes--;
    memmove(&notes[1], &notes[0], (size_t)nnotes * sizeof notes[0]);
    struct note *n = &notes[0];
    memset(n, 0, sizeof *n);
    clean(n->app, app, sizeof n->app);
    clean(n->title, title, sizeof n->title);
    clean(n->body, body, sizeof n->body);
    n->at = gui_now_ms();
    nnotes++;
    if (!panel_open) {
        unread++;
        banner_until = n->at + BANNER_MS;
    } else {
        selected = 0;
    }
    damage();
    TEST_EVENT("NOTIFY n=%d app=%s title=\"%s\" body=\"%s\"", nnotes, n->app, n->title, n->body);
    char said[160];
    snprintf(said, sizeof said, "%s: %s", n->title, n->body);
    a11y_announce(A11Y_EV_NOTIFY, NULL, said); /* 2.4: screen readers say it */
}

void notify_toggle(void)
{
    damage();
    panel_open = !panel_open;
    if (panel_open) {
        unread = 0;
        banner_until = 0;
        selected = 0;
    }
    damage();
    TEST_EVENT("NOTIFY_CENTER open=%d n=%d", panel_open ? 1 : 0, nnotes);
}

static void dismiss(int i)
{
    if (i < 0 || i >= nnotes)
        return;
    memmove(&notes[i], &notes[i + 1], (size_t)(nnotes - i - 1) * sizeof notes[0]);
    nnotes--;
    if (selected >= nnotes)
        selected = MAX(nnotes - 1, 0);
    damage();
    TEST_EVENT("NOTIFY_DISMISS n=%d", nnotes);
}

bool notify_key(const struct key_event *e)
{
    if (!panel_open || !e->pressed)
        return false;
    switch (e->key) {
    case KEY_ESC: notify_toggle(); break;
    case KEY_UP: if (selected > 0) selected--; break;
    case KEY_DOWN: if (selected + 1 < nnotes) selected++; break;
    case KEY_DELETE: case KEY_BACKSPACE:
        if (e->mods & MOD_SHIFT) {
            nnotes = selected = 0;
            TEST_EVENT("NOTIFY_DISMISS n=0");
        } else {
            dismiss(selected);
        }
        break;
    default: return true; /* the open centre has the keyboard */
    }
    damage();
    if (panel_open && nnotes)
        TEST_EVENT("NOTIFY_SELECT index=%d title=\"%s\"", selected, notes[selected].title);
    return true;
}

bool notify_press(int32_t x, int32_t y)
{
    if (!panel_open)
        return false;
    struct rect p = panel_rect();
    if (!rect_contains(p, x, y)) {
        notify_toggle(); /* a click elsewhere closes it */
        return false;
    }
    int i = (y - (p.y + 44)) / ITEM_H;
    if (y >= p.y + 44 && i < nnotes) {
        struct rect close = rect_make(p.x + p.w - 30, p.y + 44 + i * ITEM_H + 8, 20, 20);
        if (rect_contains(close, x, y))
            dismiss(i);
        else
            selected = i;
        damage();
    } else if (y < p.y + 40 && x > p.x + p.w - 90 && nnotes) {
        nnotes = selected = 0; /* "Clear all" */
        TEST_EVENT("NOTIFY_DISMISS n=0");
        damage();
    }
    return true;
}

void notify_tick(uint64_t now)
{
    if (banner_until && now >= banner_until) {
        banner_until = 0;
        damage();
    }
}


static void paint_note(struct surface *s, const struct note *n, struct rect r, bool sel, bool closable)
{
    const struct theme *t = g_theme;
    if (sel)
        draw_round_rect(s, rect_inset(r, 2), 8, t->accent, t->mode == THEME_CONTRAST ? 255 : 60, 0xF);
    uint32_t fg = sel && t->mode == THEME_CONTRAST ? t->accent_text : t->text;
    uint32_t dim = sel && t->mode == THEME_CONTRAST ? t->accent_text : t->text_dim;
    int32_t lh = text_height(FONT_UI) + 3;
    text_draw_fit(s, FONT_UI, r.x + 12, r.y + 6, n->app, r.w - 60, dim);
    text_draw_fit(s, FONT_UI_BOLD, r.x + 12, r.y + 6 + lh, n->title, r.w - 24, fg);
    text_draw_fit(s, FONT_UI, r.x + 12, r.y + 6 + 2 * lh, n->body, r.w - 24, fg);
    if (closable)
        text_draw(s, FONT_UI_BOLD, r.x + r.w - 24, r.y + 8, "x", dim);
}

static void panel_bg(struct surface *s, struct rect r)
{
    const struct theme *t = g_theme;
    draw_shadow(s, r, 12, 14, 80);
    draw_round_rect(s, r, 12, t->mode == THEME_CONTRAST ? RGB(0, 0, 0) : t->dark ? RGB(0x2B, 0x2C, 0x34)
                                                                               : RGB(0xFA, 0xFA, 0xFC), 255, 0xF);
    draw_round_frame(s, r, 12, t->mode == THEME_CONTRAST ? t->focus_ring : RGB(0, 0, 0),
                     t->mode == THEME_CONTRAST ? 255 : 60);
}

void notify_paint(struct surface *s)
{
    const struct theme *t = g_theme;
    if (panel_open) {
        struct rect p = panel_rect();
        panel_bg(s, p);
        text_draw(s, FONT_UI_BOLD, p.x + 14, p.y + 12, _("Notifications"), t->text);
        if (nnotes)
            text_draw(s, FONT_UI, p.x + p.w - 80, p.y + 12, _("Clear all"), t->accent);
        widget_separator(s, p.x + 8, p.y + 38, p.w - 16);
        if (!nnotes)
            text_draw(s, FONT_UI, p.x + 14, p.y + 54, _("No notifications"), t->text_dim);
        int fit = (p.h - 70) / ITEM_H;
        for (int i = 0; i < nnotes && i < fit; i++)
            paint_note(s, &notes[i], rect_make(p.x + 6, p.y + 44 + i * ITEM_H, p.w - 12, ITEM_H), i == selected, true);
        text_draw_fit(s, FONT_UI, p.x + 14, p.y + p.h - 24, _("Del: dismiss  Shift+Del: clear  Esc: close"), p.w - 28,
                      t->text_dim);
        return;
    }
    if (banner_until && nnotes) {
        struct rect b = banner_rect();
        panel_bg(s, b);
        paint_note(s, &notes[0], b, false, false);
    }
}

/* The menu-bar bell: an outline bell, a dot while something is unread. */
void notify_paint_bell(struct surface *s, struct rect r)
{
    const struct theme *t = g_theme;
    if (panel_open)
        draw_round_rect(s, r, 4, t->accent, 255, 0xF);
    uint32_t c = panel_open ? t->accent_text : t->menubar_text;
    int32_t cx = r.x + r.w / 2, top = r.y + 4;
    draw_round_rect(s, rect_make(cx - 5, top + 2, 10, 9), 4, c, 255, 1 | 2);
    draw_fill(s, rect_make(cx - 7, top + 11, 14, 2), c);
    draw_fill(s, rect_make(cx - 1, top, 2, 2), c);
    draw_fill(s, rect_make(cx - 2, top + 14, 4, 2), c);
    if (unread)
        draw_circle(s, r.x + r.w - 4, r.y + 4, 3, RGB(0xE0, 0x40, 0x40), 255);
}

