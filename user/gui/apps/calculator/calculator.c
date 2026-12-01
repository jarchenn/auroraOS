/* Calculator (2.4): arithmetic with parentheses, powers and remainders
 * (calc_eval.c). Everything works from the keyboard: type the expression
 * (digits, + - * / % ^ ( ) and the decimal separator), Enter or = shows
 * the result, Backspace deletes, Escape clears, Ctrl+C copies the
 * result. Arrow keys move a focus ring over the buttons and Space or
 * Enter presses the focused one; the mouse clicks them. */
#include "desktop/desktop.h"
#include "gui/tk.h"
#include "apps/app_util.h"
#include "calc_eval.h"
#include "gui/i18n.h"
#include "lib.h"
#include <stdio.h>
#include <string.h>

#define COLS 4
#define ROWS 5
#define BTN_W 64
#define BTN_H 48
#define GAP 8
#define TOP 112

static const char *const keys_[ROWS][COLS] = {
    { "C", "(", ")", "/" }, { "7", "8", "9", "*" }, { "4", "5", "6", "-" }, { "1", "2", "3", "+" },
    { "0", ".", "^", "=" },
};

static struct {
    uint32_t win_id;
    char expr[128];
    char result[64];
    bool shown;       /* the result of the last Enter is on display */
    bool have_value;  /* ... and it is a number (value) */
    double value;
    int focus_r, focus_c;
    bool focus_on;    /* the arrow keys moved the focus ring onto the buttons */
    int pressed_r, pressed_c;
} C = { .pressed_r = -1 };

static struct rect btn_rect(int r, int c) { return rect_make(14 + c * (BTN_W + GAP), TOP + r * (BTN_H + GAP), BTN_W, BTN_H); }

static void evaluate(void)
{
    double v = 0;
    int err = calc_eval(C.expr, &v);
    if (err == CALC_OK)
        i18n_number(v, C.result, sizeof C.result);
    else
        str_copy(C.result, _(calc_strerror(err)), sizeof C.result);
    C.shown = true;
    C.have_value = err == CALC_OK;
    C.value = v;
    TEST_EVENT("CALC expr=\"%s\" err=%d result=\"%s\"", C.expr, err, C.result);
}

static void input(const char *t)
{
    if (!strcmp(t, "C")) {
        C.expr[0] = C.result[0] = 0;
        C.shown = false;
        TEST_EVENT("CALC clear");
        return;
    }
    if (!strcmp(t, "=")) {
        evaluate();
        return;
    }
    if (C.shown) { /* a new number starts over; an operator continues from the result */
        bool op = strchr("+-*/%^", t[0]) != NULL;
        if (op && C.have_value) {
            snprintf(C.expr, sizeof C.expr, "%.12g", C.value); /* the value, not its localized text */
        } else {
            C.expr[0] = 0;
        }
        C.result[0] = 0;
        C.shown = false;
    }
    str_append(C.expr, t, sizeof C.expr);
}

static void render(struct window *w, struct surface *s)
{
    (void)w;
    const struct theme *t = g_theme;
    draw_fill(s, rect_make(0, 0, s->w, s->h), t->win_bg);
    struct rect disp = rect_make(14, 14, s->w - 28, 84);
    draw_round_rect(s, disp, 10, t->field_bg, 255, 0xF);
    draw_round_frame(s, disp, 10, t->field_border, 255);
    const char *e = C.expr[0] ? C.expr : "0";
    text_draw_fit(s, FONT_UI, disp.x + disp.w - 12 - MIN(text_width(FONT_UI, e), disp.w - 24), disp.y + 12, e,
                  disp.w - 24, C.shown ? t->text_dim : t->text);
    if (C.result[0]) {
        int32_t rw = MIN(text_width(FONT_TITLE, C.result), disp.w - 24);
        text_draw_fit(s, FONT_TITLE, disp.x + disp.w - 12 - rw, disp.y + 44, C.result, disp.w - 24, t->text);
    }
    for (int r = 0; r < ROWS; r++)
        for (int c = 0; c < COLS; c++) {
            struct rect b = btn_rect(r, c);
            int style = keys_[r][c][0] == '=' ? BTN_PRIMARY : keys_[r][c][0] == 'C' ? BTN_DANGER : BTN_NORMAL;
            char dec[2] = { i18n_locale()->decimal, 0 }; /* the locale's decimal separator */
            widget_button(s, b, keys_[r][c][0] == '.' ? dec : keys_[r][c], style, C.pressed_r == r && C.pressed_c == c);
            if (C.focus_on && C.focus_r == r && C.focus_c == c)
                draw_round_frame(s, rect_inset(b, -2), 8, t->focus_ring, 255);
        }
}

static void key(struct window *w, const struct key_event *e)
{
    if ((e->mods & MOD_CTRL) && e->key == KEY_CHAR && (e->ascii | 0x20) == 'c') {
        const char *v = C.result[0] ? C.result : C.expr;
        ui_clipboard_set(v, strlen(v));
        TEST_EVENT("CALC copy=\"%s\"", v);
        return;
    }
    switch (e->key) {
    case KEY_ENTER:
        if (C.focus_on)
            input(keys_[C.focus_r][C.focus_c]);
        else
            evaluate();
        break;
    case KEY_ESC: input("C"); C.focus_on = false; break;
    case KEY_BACKSPACE: {
        size_t n = strlen(C.expr);
        if (n)
            C.expr[utf8_prev(C.expr, n)] = 0;
        C.shown = false;
        C.result[0] = 0;
        break;
    }
    case KEY_LEFT: C.focus_c = (C.focus_c + COLS - 1) % COLS; C.focus_on = true; break;
    case KEY_RIGHT: C.focus_c = (C.focus_c + 1) % COLS; C.focus_on = true; break;
    case KEY_UP: C.focus_r = (C.focus_r + ROWS - 1) % ROWS; C.focus_on = true; break;
    case KEY_DOWN: C.focus_r = (C.focus_r + 1) % ROWS; C.focus_on = true; break;
    default: return;
    }
    if (C.focus_on && e->key >= KEY_LEFT && e->key <= KEY_DOWN)
        TEST_EVENT("CALC focus=%s", keys_[C.focus_r][C.focus_c]);
    wm_invalidate(w);
}

static void text(struct window *w, const char *utf8)
{
    if (!strcmp(utf8, " ") && C.focus_on) {
        input(keys_[C.focus_r][C.focus_c]);
        wm_invalidate(w);
        return;
    }
    C.focus_on = false; /* typing: Enter evaluates again instead of pressing the focused button */
    if (!strcmp(utf8, "=")) {
        evaluate();
    } else if (strlen(utf8) == 1 && strchr("0123456789.,+-*/%^()xX", utf8[0])) {
        char c[2] = { utf8[0] == 'X' ? 'x' : utf8[0], 0 };
        input(c);
    } else {
        return;
    }
    wm_invalidate(w);
}

static void mouse(struct window *w, const struct win_mouse *m)
{
    if (m->kind == WM_MOUSE_UP && C.pressed_r >= 0) {
        if (rect_contains(btn_rect(C.pressed_r, C.pressed_c), m->x, m->y))
            input(keys_[C.pressed_r][C.pressed_c]);
        C.pressed_r = -1;
        wm_invalidate(w);
        return;
    }
    if (m->kind != WM_MOUSE_DOWN)
        return;
    for (int r = 0; r < ROWS; r++)
        for (int c = 0; c < COLS; c++)
            if (rect_contains(btn_rect(r, c), m->x, m->y)) {
                C.pressed_r = r;
                C.pressed_c = c;
                wm_invalidate(w);
            }
}

static int a11y(struct window *w, struct a11y_node *out, int max)
{
    struct surface *s = &w->content;
    int n = 0;
    if (n < max)
        a11y_node_set(&out[n++], A11Y_LABEL, 1, rect_make(14, 14, s->w - 28, 84), _("Result"),
                      C.result[0] ? C.result : C.expr, 0);
    for (int r = 0; r < ROWS; r++)
        for (int c = 0; c < COLS && n < max; c++)
            a11y_node_set(&out[n++], A11Y_BUTTON, 1, btn_rect(r, c), keys_[r][c], NULL,
                          C.focus_on && C.focus_r == r && C.focus_c == c ? A11Y_FOCUSED : 0);
    return n;
}

static void destroyed(struct window *w)
{
    (void)w;
    C.win_id = 0;
}

static const struct window_ops ops = { .render = render, .key = key, .text = text, .mouse = mouse, .a11y = a11y,
                                       .destroyed = destroyed };

static struct window *calc_open(const char *arg)
{
    struct window *w = wm_get(C.win_id);
    if (!w) {
        w = wm_create(APP_OTHER, _("Calculator"), 14 * 2 + COLS * BTN_W + (COLS - 1) * GAP,
                      TOP + ROWS * (BTN_H + GAP) + 6, &ops, NULL);
        if (!w)
            return NULL;
        C.win_id = w->id;
    }
    if (arg && arg[0]) {
        str_copy(C.expr, arg, sizeof C.expr);
        evaluate();
    }
    wm_focus(w);
    return w;
}

int main(int argc, char **argv)
{
    i18n_init("calculator");
    return app_main(APP_OTHER, "Calculator", calc_open, argc, argv);
}
