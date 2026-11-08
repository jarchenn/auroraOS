/* On-screen keyboard (osk.h, D-OSK-1..6). */
#include "osk.h"
#include "compose.h"
#include "lib.h"
#include <stdio.h>
#include <string.h>

/* ---- the layout: five rows of 60 quarter units (15 key widths) ---------------------- */

enum { K_TEXT = 0, K_FUNC, K_MOD };
enum { M_SHIFT = 0, M_CTRL, M_ALT, M_ALTGR, M_COUNT };

struct okey {
    uint16_t sc;      /* set-1 scan code (0x100 | code for E0 keys) */
    uint8_t q;        /* width in quarter units */
    uint8_t kind;
    const char *label;
    int8_t mod;       /* K_MOD: M_* */
};

#define T(sc) { sc, 4, K_TEXT, NULL, -1 }
static const struct okey row0[] = {
    T(0x29), T(0x02), T(0x03), T(0x04), T(0x05), T(0x06), T(0x07), T(0x08), T(0x09), T(0x0A), T(0x0B),
    T(0x0C), T(0x0D), { 0x0E, 8, K_FUNC, "Backspace", -1 },
};
static const struct okey row1[] = {
    { 0x0F, 6, K_FUNC, "Tab", -1 }, T(0x10), T(0x11), T(0x12), T(0x13), T(0x14), T(0x15), T(0x16), T(0x17),
    T(0x18), T(0x19), T(0x1A), T(0x1B), { 0x2B, 6, K_TEXT, NULL, -1 },
};
static const struct okey row2[] = {
    { 0x3A, 7, K_FUNC, "Caps Lock", -1 }, T(0x1E), T(0x1F), T(0x20), T(0x21), T(0x22), T(0x23), T(0x24),
    T(0x25), T(0x26), T(0x27), T(0x28), { 0x1C, 9, K_FUNC, "Enter", -1 },
};
static const struct okey row3[] = {
    { 0x2A, 8, K_MOD, "Shift", M_SHIFT }, T(0x2C), T(0x2D), T(0x2E), T(0x2F), T(0x30), T(0x31), T(0x32),
    T(0x33), T(0x34), T(0x35), { 0x153, 4, K_FUNC, "Del", -1 }, { 0x148, 4, K_FUNC, "\xE2\x86\x91", -1 },
    { 0x36, 4, K_MOD, "Shift", M_SHIFT },
};
static const struct okey row4[] = {
    { 0x01, 4, K_FUNC, "Esc", -1 }, { 0x1D, 5, K_MOD, "Ctrl", M_CTRL }, { 0x38, 5, K_MOD, "Alt", M_ALT },
    { 0x39, 29, K_TEXT, NULL, -1 }, { 0x138, 5, K_MOD, "AltGr", M_ALTGR },
    { 0x14B, 4, K_FUNC, "\xE2\x86\x90", -1 }, { 0x150, 4, K_FUNC, "\xE2\x86\x93", -1 },
    { 0x14D, 4, K_FUNC, "\xE2\x86\x92", -1 },
};
#undef T

static const struct { const struct okey *k; int n; } rows[5] = {
    { row0, (int)ARRAY_LEN(row0) }, { row1, (int)ARRAY_LEN(row1) }, { row2, (int)ARRAY_LEN(row2) },
    { row3, (int)ARRAY_LEN(row3) }, { row4, (int)ARRAY_LEN(row4) },
};
#define NKEYS 70
static const uint16_t mod_sc[M_COUNT] = { 0x2A, 0x1D, 0x38, 0x138 };
static const char *const mod_names[M_COUNT] = { "shift", "ctrl", "alt", "altgr" };

/* ---- state ------------------------------------------------------------------------- */

static struct {
    int mode;
    bool ready;             /* osk_init ran (the screen and outputs are known) */
    bool kbd_seen, session, autologin;
    int user;               /* -1: no choice; 0 hidden; 1 shown (menu bar / Aurora menu) */
    bool visible;
    struct rect panel, hide_btn;
    struct rect key[NKEYS]; /* cells, screen coordinates */
    const struct okey *def[NKEYS];
    int nkeys;
    int32_t rh;
    struct text_font *font;
    int pressed;            /* key index, -1 */
    bool hide_pressed;
    uint8_t mod[M_COUNT];   /* 0 up, 1 latched (one key), 2 locked */
    uint32_t taps;
} K = { .user = -1, .pressed = -1 };

const char *osk_mode_name(int mode) { return mode == OSK_ON ? "on" : mode == OSK_OFF ? "off" : "auto"; }

int osk_mode_from_name(const char *name)
{
    for (int m = OSK_AUTO; m <= OSK_OFF; m++)
        if (!strcmp(name, osk_mode_name(m)))
            return m;
    return -1;
}

int osk_mode(void) { return K.mode; }
bool osk_visible(void) { return K.visible; }
bool osk_keyboard_was_seen(void) { return K.kbd_seen; }
struct rect osk_rect(void) { return K.visible ? K.panel : rect_make(0, 0, 0, 0); }
bool osk_contains(int32_t x, int32_t y) { return K.visible && rect_contains(K.panel, x, y); }
bool osk_captured(void) { return K.pressed >= 0 || K.hide_pressed; }

static void damage(void)
{
    if (K.visible)
        compositor_damage(rect_inset(K.panel, -18));
}

static bool want_visible(const char **why)
{
    if (K.user >= 0) {
        *why = "user";
        return K.user == 1;
    }
    if (K.mode == OSK_ON) {
        *why = "mode-on";
        return true;
    }
    if (K.mode == OSK_OFF) {
        *why = "mode-off";
        return false;
    }
    /* auto: no physical keyboard yet. A test build's root autologin
     * (typed into by the harness's PS/2 keyboard) does not count. */
    *why = K.kbd_seen ? "keyboard" : K.session && K.autologin ? "autologin" : "no-keyboard";
    return !K.kbd_seen && !(K.session && K.autologin);
}

static void release_mods(bool locked_too)
{
    for (int m = 0; m < M_COUNT; m++)
        if (K.mod[m] == 1 || (locked_too && K.mod[m] == 2)) {
            K.mod[m] = 0;
            osk_inject(mod_sc[m], false);
            TEST_EVENT("OSK_MOD mod=%s state=up", mod_names[m]);
        }
}

static void report_layout(void)
{
    TEST_EVENT("OSK visible=%d x=%d y=%d w=%d h=%d mode=%s", K.visible ? 1 : 0, K.panel.x, K.panel.y, K.panel.w,
               K.panel.h, osk_mode_name(K.mode));
    if (!K.visible)
        return;
    for (int i = 0; i < K.nkeys; i++)
        TEST_EVENT("OSK_KEY sc=%x x=%d y=%d w=%d h=%d", K.def[i]->sc, K.key[i].x + K.key[i].w / 2,
                   K.key[i].y + K.key[i].h / 2, K.key[i].w, K.key[i].h);
    TEST_EVENT("OSK_HIDE x=%d y=%d", K.hide_btn.x + K.hide_btn.w / 2, K.hide_btn.y + K.hide_btn.h / 2);
}

/* Geometry for the primary output: 15 key widths across, five rows of
 * about a third of the screen height in all, above the dock (or at the
 * bottom of the screen on the login screen, which has no dock). */
static void compute(void)
{
    struct rect p = desktop_primary();
    int32_t q = CLAMP((p.w - 40) / 60, 7, 16);
    int32_t head = 28, pad = 8;
    int32_t rh = CLAMP((p.h * 30 / 100 - head - pad) / 5, 32, MIN(4 * q, 56));
    int32_t w = 60 * q + 2 * pad, h = head + 5 * rh + pad;
    int32_t bottom = K.session ? dock_rect().y - 6 : p.y + p.h - 6;
    K.panel = rect_make(p.x + (p.w - w) / 2, bottom - h, w, h);
    K.rh = rh;
    K.hide_btn = rect_make(K.panel.x + K.panel.w - pad - 64, K.panel.y + 4, 64, head - 8);
    K.nkeys = 0;
    for (int r = 0; r < 5; r++) {
        int32_t x = K.panel.x + pad;
        for (int i = 0; i < rows[r].n && K.nkeys < NKEYS; i++) {
            const struct okey *k = &rows[r].k[i];
            K.def[K.nkeys] = k;
            K.key[K.nkeys] = rect_make(x, K.panel.y + head + r * rh, k->q * q, rh);
            K.nkeys++;
            x += k->q * q;
        }
    }
    int px = rh >= 48 ? 20 : rh >= 40 ? 17 : rh >= 34 ? 15 : 13;
    K.font = text_font_at(0, px);
}

static void update(void)
{
    if (!K.ready)
        return;
    const char *why;
    bool v = want_visible(&why);
    if (v == K.visible)
        return;
    damage();
    if (!v) {
        /* a key held down on the OSK goes up first (no stuck key or repeat) */
        if (K.pressed >= 0 && K.def[K.pressed]->kind != K_MOD)
            osk_inject(K.def[K.pressed]->sc, false);
        release_mods(true);
        K.pressed = -1;
        K.hide_pressed = false;
    }
    K.visible = v;
    if (v)
        compute();
    damage();
    TEST_EVENT("OSK_SHOW visible=%d reason=%s", v ? 1 : 0, why);
    report_layout();
    osk_visibility_changed();
}

void osk_init(bool keyboard_seen)
{
    K.kbd_seen = keyboard_seen;
    K.ready = true;
    compute();
    update();
    if (!K.visible)
        report_layout();
}

void osk_set_mode(int mode)
{
    if (mode < OSK_AUTO || mode > OSK_OFF)
        return;
    K.mode = mode;
    K.user = -1; /* a new preference replaces a show/hide from the menu */
    update();
}

void osk_show(bool on)
{
    K.user = on ? 1 : 0;
    update();
}

void osk_toggle(void) { osk_show(!K.visible); }

void osk_keyboard_seen(void)
{
    if (K.kbd_seen)
        return;
    K.kbd_seen = true;
    TEST_EVENT("OSK_KEYBOARD_SEEN");
    update();
}

void osk_session(bool active, bool autologin)
{
    K.session = active;
    K.autologin = autologin;
    if (K.visible) {
        damage();
        compute();
        damage();
        report_layout();
        osk_visibility_changed();
    }
    update();
}

void osk_layout(void)
{
    if (!K.visible)
        return;
    compute();
    damage();
    report_layout();
}

void osk_keys_changed(void) { damage(); }

/* ---- pointer --------------------------------------------------------------------------- */

static int key_at(int32_t x, int32_t y)
{
    for (int i = 0; i < K.nkeys; i++)
        if (rect_contains(K.key[i], x, y))
            return i;
    return -1;
}

bool osk_press(int32_t x, int32_t y)
{
    if (!osk_contains(x, y))
        return false;
    if (rect_contains(K.hide_btn, x, y)) {
        K.hide_pressed = true;
        damage();
        return true;
    }
    int i = key_at(x, y);
    if (i < 0)
        return true; /* the panel's background: nothing, but not the window below */
    K.pressed = i;
    const struct okey *k = K.def[i];
    K.taps++;
    TEST_EVENT("OSK_TAP n=%u", K.taps); /* which key is not logged (D-OSK-4) */
    if (k->kind != K_MOD) {
        osk_inject(k->sc, true); /* held while the button is: the server's key repeat applies */
        osk_after_key();
    }
    damage();
    return true;
}

void osk_release(int32_t x, int32_t y)
{
    if (K.hide_pressed) {
        K.hide_pressed = false;
        damage();
        if (rect_contains(K.hide_btn, x, y))
            osk_show(false);
        return;
    }
    int i = K.pressed;
    if (i < 0)
        return;
    K.pressed = -1;
    const struct okey *k = K.def[i];
    if (k->kind == K_MOD) {
        /* Sticky: one click latches the modifier for the next key, a second
         * locks it, a third releases it. A release off the key cancels. */
        if (key_at(x, y) == i || (key_at(x, y) >= 0 && K.def[key_at(x, y)]->mod == k->mod)) {
            int m = k->mod;
            K.mod[m] = (uint8_t)((K.mod[m] + 1) % 3);
            if (K.mod[m] == 1)
                osk_inject(mod_sc[m], true);
            else if (K.mod[m] == 0)
                osk_inject(mod_sc[m], false);
            TEST_EVENT("OSK_MOD mod=%s state=%s", mod_names[m], K.mod[m] == 1 ? "latched" : K.mod[m] == 2 ? "locked" : "up");
        }
    } else {
        osk_inject(k->sc, false);
        release_mods(false);
    }
    damage();
}

/* ---- painting ---------------------------------------------------------------------------- */

static void center_text(struct surface *s, struct text_font *f, struct rect r, const char *t, uint32_t c)
{
    int32_t tw = text_width(f, t);
    text_draw(s, f, r.x + (r.w - tw) / 2, r.y + (r.h - text_height(f)) / 2, t, c);
}

void osk_paint(struct surface *s)
{
    if (!K.visible || !rect_overlaps(rect_inset(K.panel, -18), s->clip))
        return;
    const struct theme *t = g_theme;
    bool hc = t->mode == THEME_CONTRAST;
    uint32_t panel_bg = hc ? RGB(0, 0, 0) : t->dark ? RGB(0x22, 0x23, 0x2A) : RGB(0xE6, 0xE8, 0xEE);
    uint32_t key_bg = hc ? RGB(0, 0, 0) : t->dark ? RGB(0x3A, 0x3B, 0x45) : RGB(0xFF, 0xFF, 0xFF);
    uint32_t fn_bg = hc ? RGB(0, 0, 0) : t->dark ? RGB(0x2E, 0x2F, 0x38) : RGB(0xD4, 0xD7, 0xDF);
    uint32_t fg = hc ? RGB(0xFF, 0xFF, 0xFF) : t->text;
    draw_shadow(s, K.panel, 14, 16, 80);
    draw_round_rect(s, K.panel, 14, panel_bg, 250, 0xF);
    draw_round_frame(s, K.panel, 14, hc ? RGB(0xFF, 0xFF, 0xFF) : t->dock_border, hc ? 255 : 150);
    /* header: what it is, the layout, and Hide */
    char head[64];
    snprintf(head, sizeof head, "On-screen keyboard  \xC2\xB7  %s", keymap_name());
    text_draw(s, FONT_SMALL, K.panel.x + 14, K.panel.y + (28 - text_height(FONT_SMALL)) / 2 + 1, head, t->text_dim);
    struct rect hb = K.hide_btn;
    draw_round_rect(s, hb, 6, K.hide_pressed ? t->accent : fn_bg, 255, 0xF);
    if (hc)
        draw_round_frame(s, hb, 6, RGB(0xFF, 0xFF, 0xFF), 255);
    center_text(s, FONT_SMALL, hb, "Hide", K.hide_pressed ? t->accent_text : fg);

    uint8_t mods = keymap_mods();
    bool shift = (mods & MOD_SHIFT) != 0, gr = keymap_altgr_down(), has_gr = keymap_has_altgr();
    int layer = (gr ? 2 : 0) + (shift ? 1 : 0);
    for (int i = 0; i < K.nkeys; i++) {
        const struct okey *k = K.def[i];
        struct rect cell = K.key[i];
        if (!rect_overlaps(cell, s->clip))
            continue;
        struct rect r = rect_make(cell.x + 3, cell.y + 3, cell.w - 6, cell.h - 6);
        bool pressed = K.pressed == i;
        int mstate = k->kind == K_MOD ? K.mod[k->mod] : 0;
        bool caps_on = k->sc == 0x3A && keymap_caps();
        uint32_t bg = k->kind == K_TEXT ? key_bg : fn_bg, c = fg;
        if (pressed || mstate == 2) {
            bg = t->accent;
            c = t->accent_text;
        } else if (mstate == 1) {
            bg = color_mix(bg, t->accent, 90);
        }
        draw_round_rect(s, rect_make(r.x, r.y + 1, r.w, r.h), 6, RGB(0, 0, 0), t->dark ? 90 : 40, 0xF);
        draw_round_rect(s, r, 6, bg, 255, 0xF);
        if (hc || mstate)
            draw_round_frame(s, r, 6, hc ? (mstate ? t->focus_ring : RGB(0xFF, 0xFF, 0xFF)) : t->accent, 255);
        if (caps_on || mstate == 2)
            draw_round_rect(s, rect_make(r.x + 6, r.y + 5, 10, 3), 1, mstate == 2 ? c : t->accent, 255, 0xF);
        if (k->kind != K_TEXT) {
            const char *lbl = k->label;
            if (k->mod == M_ALTGR && !has_gr)
                lbl = "Alt";
            struct text_font *f = (lbl[0] & 0x80) ? K.font : FONT_UI;
            if (text_width(f, lbl) > r.w - 6)
                f = FONT_SMALL;
            center_text(s, f, r, lbl, c);
            continue;
        }
        if (k->sc == 0x39) {
            center_text(s, FONT_SMALL, r, "space", pressed ? c : t->text_dim);
            continue;
        }
        char cur[8], alt[8];
        bool dead = keymap_label(k->sc, layer, cur);
        if (!cur[0] && layer >= 2)
            dead = keymap_label(k->sc, layer - 2, cur);
        center_text(s, K.font, r, cur, dead && !pressed ? t->accent : c);
        /* the Shift symbol of a non-letter key, small in the corner */
        if (!shift && !gr && !keymap_is_letter_key(k->sc)) {
            keymap_label(k->sc, 1, alt);
            if (alt[0] && strcmp(alt, cur))
                text_draw(s, FONT_SMALL, r.x + 5, r.y + 3, alt, pressed ? c : t->text_dim);
        }
        if (has_gr && !gr) {
            keymap_label(k->sc, 2, alt);
            if (alt[0] && strcmp(alt, cur))
                text_draw(s, FONT_SMALL, r.x + r.w - 5 - text_width(FONT_SMALL, alt), r.y + r.h - 3 -
                          text_height(FONT_SMALL), alt, pressed ? c : t->text_dim);
        }
    }
}
