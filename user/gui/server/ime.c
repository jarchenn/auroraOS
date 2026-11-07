/* Input-method framework (ime.h). */
#include "ime.h"
#include "compose.h"
#include "lib.h"
#include <string.h>

static const struct ime_engine *const engines[] = { &ime_kana };
static const struct ime_engine *sel = &ime_kana; /* what Ctrl+Space turns on */
static bool selected_direct;
static bool on;
static struct rect caret = { 40, 80, 2, 18 };
static struct rect painted;

void ime_init(void)
{
    for (size_t i = 0; i < ARRAY_LEN(engines); i++)
        engines[i]->reset();
}

bool ime_select(const char *name)
{
    if (!strcmp(name, "direct")) {
        if (on)
            ime_toggle();
        selected_direct = true;
        TEST_EVENT("IME_SELECT engine=direct");
        return true;
    }
    for (size_t i = 0; i < ARRAY_LEN(engines); i++)
        if (!strcmp(engines[i]->name, name)) {
            sel = engines[i];
            selected_direct = false;
            TEST_EVENT("IME_SELECT engine=%s", name);
            return true;
        }
    return false;
}

const char *ime_selected(void) { return selected_direct ? "direct" : sel->name; }

int ime_list(char names[][32], int max)
{
    int n = 0;
    if (n < max)
        str_copy(names[n++], "direct", 32);
    for (size_t i = 0; i < ARRAY_LEN(engines) && n < max; i++)
        str_copy(names[n++], engines[i]->name, 32);
    return n;
}

bool ime_on(void) { return on; }
const char *ime_badge(void) { return on ? sel->badge : "A"; }

void ime_changed(void)
{
    compositor_damage(rect_inset(painted, -4));
    compositor_damage(rect_inset(ime_rect(), -4));
    compositor_damage(rect_make(0, 0, desktop_width(), MENUBAR_H));
    const char *cands[9];
    int s = -1;
    int n = on ? sel->candidates(cands, 9, &s) : 0;
    TEST_EVENT("IME_STATE on=%d engine=%s preedit=%s candidates=%d", on ? 1 : 0, sel->name, on ? sel->preedit() : "",
               n);
}

void ime_toggle(void)
{
    if (selected_direct) {
        on = false;
        return;
    }
    if (on) {
        /* Turning off commits what is being composed. */
        const char *p = sel->preedit();
        if (p[0])
            ime_commit(p);
        sel->reset();
    }
    on = !on;
    ime_changed();
}

void ime_commit(const char *utf8)
{
    if (!utf8[0])
        return;
    TEST_EVENT("IME_COMMIT text=%s", utf8);
    ime_deliver(utf8);
}

bool ime_key(const struct key_out *o)
{
    if (!o->key.pressed)
        return false;
    /* Ctrl+Space: on/off, whatever is focused. */
    if ((o->key.mods & MOD_CTRL) && !(o->key.mods & MOD_ALT) && o->key.key == KEY_CHAR && o->key.ascii == ' ') {
        ime_toggle();
        return true;
    }
    if (!on)
        return false;
    return sel->key(o);
}

void ime_focus_changed(void)
{
    if (!on)
        return;
    const char *p = sel->preedit();
    if (p[0])
        ime_commit(p);
    sel->reset();
    ime_changed();
}

void ime_set_caret(struct rect screen)
{
    if (screen.x == caret.x && screen.y == caret.y && screen.h == caret.h)
        return;
    compositor_damage(rect_inset(painted, -4));
    caret = screen;
    if (on)
        ime_changed();
}

#define CAND_H 22

struct rect ime_rect(void)
{
    if (!on)
        return rect_make(0, 0, 0, 0);
    const char *p = sel->preedit();
    if (!p[0])
        return rect_make(0, 0, 0, 0);
    const char *c[9];
    int s = -1;
    int n = sel->candidates(c, 9, &s);
    int32_t w = text_width(FONT_UI, p) + 12;
    for (int i = 0; i < n; i++)
        w = MAX(w, text_width(FONT_UI, c[i]) + 40);
    int32_t h = text_height(FONT_UI) + 8 + (n > 1 ? n * CAND_H + 8 : 0);
    int32_t x = CLAMP(caret.x, 0, MAX(0, desktop_width() - w));
    int32_t y = caret.y + caret.h + 2;
    if (y + h > desktop_height())
        y = MAX(0, caret.y - h - 2);
    return rect_make(x, y, w, h);
}

/* The composition window: the pre-edit text, underlined, then the
 * candidates (numbered, the current one highlighted). */
void ime_paint(struct surface *s)
{
    struct rect r = ime_rect();
    painted = r;
    if (!r.w)
        return;
    const struct theme *t = g_theme;
    const char *p = sel->preedit();
    draw_shadow(s, r, 6, 8, 70);
    draw_round_rect(s, r, 5, t->field_bg, 255, 0xF);
    draw_round_frame(s, r, 5, t->accent, 255);
    int32_t th = text_height(FONT_UI);
    int32_t tw = text_draw(s, FONT_UI, r.x + 6, r.y + 4, p, t->text);
    draw_fill(s, rect_make(r.x + 6, r.y + 4 + th, tw, 1), t->text);
    const char *c[9];
    int sl = -1;
    int n = sel->candidates(c, 9, &sl);
    if (n <= 1)
        return;
    int32_t y = r.y + th + 12;
    widget_separator(s, r.x + 4, y - 4, r.w - 8);
    for (int i = 0; i < n; i++) {
        struct rect it = rect_make(r.x + 4, y + i * CAND_H, r.w - 8, CAND_H);
        uint32_t fg = t->text;
        if (i == sl) {
            draw_round_rect(s, it, 4, t->accent, 255, 0xF);
            fg = t->accent_text;
        }
        char num[4] = { (char)('1' + i), '.', 0, 0 };
        text_draw(s, FONT_SMALL, it.x + 6, it.y + (CAND_H - text_height(FONT_SMALL)) / 2, num, fg);
        text_draw(s, FONT_UI, it.x + 26, it.y + (CAND_H - th) / 2, c[i], fg);
    }
}
