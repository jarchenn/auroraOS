/* D-OSK-6: the boot passphrase prompt's on-screen keypad (bootpad.h). */
#include "drivers/bootpad.h"
#include "drivers/framebuffer.h"
#include "graphics/console.h"
#include "graphics/font.h"
#include "core/log.h"
#include "lib.h"

#define PAD_BG 0x161C2C
#define KEY_BG 0x2C3550
#define KEY_FN 0x222A40
#define KEY_EDGE 0x56607E
#define KEY_ON 0x3D7BF0
#define TEXT 0xE8ECF4
#define TEXT_DIM 0x9AA4BC

enum { K_CHAR = 0, K_SHIFT, K_BKSP, K_ENTER, K_SPACE };

struct pkey {
    char c;        /* K_CHAR: the unshifted character */
    uint8_t units; /* width in key units */
    uint8_t kind;
};

#define C(ch) { ch, 1, K_CHAR }
static const struct pkey row0[] = { C('`'), C('1'), C('2'), C('3'), C('4'), C('5'), C('6'), C('7'), C('8'),
                                    C('9'), C('0'), C('-'), C('='), { 0, 2, K_BKSP } };
static const struct pkey row1[] = { C('q'), C('w'), C('e'), C('r'), C('t'), C('y'), C('u'), C('i'), C('o'),
                                    C('p'), C('['), C(']'), C('\\') };
static const struct pkey row2[] = { C('a'), C('s'), C('d'), C('f'), C('g'), C('h'), C('j'), C('k'), C('l'),
                                    C(';'), C('\''), { 0, 2, K_ENTER } };
static const struct pkey row3[] = { { 0, 2, K_SHIFT }, C('z'), C('x'), C('c'), C('v'), C('b'), C('n'), C('m'),
                                    C(','), C('.'), C('/'), { 0, 3, K_SPACE } };
#undef C
static const struct { const struct pkey *k; int n; } rows[4] = {
    { row0, (int)(sizeof row0 / sizeof row0[0]) }, { row1, (int)(sizeof row1 / sizeof row1[0]) },
    { row2, (int)(sizeof row2 / sizeof row2[0]) }, { row3, (int)(sizeof row3 / sizeof row3[0]) },
};
#define NKEYS 56

static const char shift_from[] = "`1234567890-=[]\\;',./";
static const char shift_to[] = "~!@#$%^&*()_+{}|:\"<>?";

static struct {
    bool open;
    int32_t w, h;
    struct rect panel;
    struct rect cell[NKEYS];
    const struct pkey *def[NKEYS];
    int nkeys;
    int32_t cx, cy;      /* cursor */
    bool cursor_shown;
    uint32_t under[19][12];
    uint8_t buttons;
    int pressed;         /* key index while the button is down, -1 */
    bool shift;
} P;

/* ---- drawing ------------------------------------------------------------------------ */

static const char *const arrow[19] = {
    "X", "XX", "XoX", "XooX", "XoooX", "XooooX", "XoooooX", "XooooooX", "XoooooooX", "XooooooooX",
    "XoooooooooX", "XooooooXXXX", "XoooXooX", "XooXXooX", "XoX XooX", "XX   XooX", "X    XooX", "      XooX",
    "       XX",
};

static volatile uint32_t *raw(int32_t x, int32_t y)
{
    return (volatile uint32_t *)(g_fb.base + (uint64_t)y * g_fb.pitch + (uint64_t)x * 4);
}

static void cursor_hide(void)
{
    if (!P.cursor_shown)
        return;
    P.cursor_shown = false;
    if (g_fb.bpp != 32)
        return;
    for (int y = 0; y < 19; y++)
        for (int x = 0; x < 12; x++) {
            int32_t px = P.cx + x, py = P.cy + y;
            if (px < P.w && py < P.h)
                *raw(px, py) = P.under[y][x];
        }
}

static void cursor_show(void)
{
    if (P.cursor_shown)
        return;
    P.cursor_shown = true;
    for (int y = 0; y < 19; y++)
        for (int x = 0; x < 12; x++) {
            int32_t px = P.cx + x, py = P.cy + y;
            if (px >= P.w || py >= P.h)
                continue;
            if (g_fb.bpp == 32)
                P.under[y][x] = *raw(px, py);
            char c = x < (int)strlen(arrow[y]) ? arrow[y][x] : ' ';
            if (c != ' ')
                fb_put_pixel(px, py, c == 'X' ? 0x101014 : 0xFFFFFF);
        }
}

static void glyph(const struct font_data *f, int32_t x, int32_t y, char c, uint32_t fg)
{
    const uint16_t *g = font_glyph(f, c);
    for (int r = 0; r < f->height; r++)
        for (int b = 0; b < f->width; b++)
            if (g[r] & (0x8000u >> b))
                fb_put_pixel(x + b, y + r, fg);
}

static void label(struct rect r, const char *s, uint32_t fg)
{
    const struct font_data *f = &font_spleen_12x24;
    int32_t n = (int32_t)strlen(s);
    if (n * f->width > r.w - 4)
        f = &font_spleen_8x16;
    int32_t x = r.x + (r.w - n * f->width) / 2, y = r.y + (r.h - f->height) / 2;
    for (int32_t i = 0; i < n; i++)
        glyph(f, x + i * f->width, y, s[i], fg);
}

static char shifted(char c)
{
    if (c >= 'a' && c <= 'z')
        return (char)(c - 'a' + 'A');
    for (int i = 0; shift_from[i]; i++)
        if (shift_from[i] == c)
            return shift_to[i];
    return c;
}

static void draw_key(int i)
{
    const struct pkey *k = P.def[i];
    struct rect c = P.cell[i];
    struct rect r = rect_make(c.x + 3, c.y + 3, c.w - 6, c.h - 6);
    bool on = P.pressed == i || (k->kind == K_SHIFT && P.shift);
    fb_fill_rect(r, on ? KEY_ON : k->kind == K_CHAR ? KEY_BG : KEY_FN);
    fb_fill_rect(rect_make(r.x, r.y + r.h - 1, r.w, 1), KEY_EDGE);
    char s[2] = { 0, 0 };
    const char *t = s;
    switch (k->kind) {
    case K_SHIFT: t = "Shift"; break;
    case K_BKSP: t = "Bksp"; break;
    case K_ENTER: t = "Enter"; break;
    case K_SPACE: t = "Space"; break;
    default: s[0] = P.shift ? shifted(k->c) : k->c; break;
    }
    label(r, t, TEXT);
}

static void draw_all(void)
{
    bool had = P.cursor_shown;
    cursor_hide();
    fb_fill_rect(P.panel, PAD_BG);
    fb_fill_rect(rect_make(P.panel.x, P.panel.y, P.panel.w, 1), KEY_EDGE);
    const char *hint = "Passphrase keypad: click the keys (a keyboard works too)";
    int32_t n = (int32_t)strlen(hint);
    for (int32_t i = 0; i < n; i++)
        glyph(&font_spleen_8x16, P.panel.x + (P.panel.w - n * 8) / 2 + i * 8, P.panel.y + 8, hint[i], TEXT_DIM);
    for (int i = 0; i < P.nkeys; i++)
        draw_key(i);
    if (had)
        cursor_show();
}

/* ---- layout ------------------------------------------------------------------------- */

void bootpad_open(void)
{
    if (!fb_ready() || P.open)
        return;
    P.w = (int32_t)g_fb.width;
    P.h = (int32_t)g_fb.height;
    int32_t u = (P.w - 40) / 15;
    if (u > 64)
        u = 64;
    if (u < 24)
        u = 24;
    int32_t kh = P.h / 14;
    if (kh > 52)
        kh = 52;
    if (kh < 30)
        kh = 30;
    int32_t head = 32, ph = head + 4 * kh + 12;
    P.panel = rect_make(0, P.h - ph, P.w, ph);
    P.nkeys = 0;
    for (int r = 0; r < 4; r++) {
        int32_t units = 0;
        for (int i = 0; i < rows[r].n; i++)
            units += rows[r].k[i].units;
        int32_t x = (P.w - units * u) / 2;
        for (int i = 0; i < rows[r].n && P.nkeys < NKEYS; i++) {
            P.def[P.nkeys] = &rows[r].k[i];
            P.cell[P.nkeys] = rect_make(x, P.panel.y + head + r * kh, rows[r].k[i].units * u, kh);
            x += rows[r].k[i].units * u;
            P.nkeys++;
        }
    }
    P.open = true;
    P.pressed = -1;
    P.shift = false;
    P.buttons = 0;
    static bool placed; /* the cursor stays where it was between prompts */
    if (!placed || P.cx >= P.w || P.cy >= P.h) {
        P.cx = P.w / 2;
        P.cy = P.panel.y - 60;
        placed = true;
    }
    console_reserve_bottom(ph);
    draw_all();
    cursor_show();
    TEST_EVENT("BOOTPAD_SHOW w=%d h=%d", P.w, P.h);
    for (int i = 0; i < P.nkeys; i++) {
        const struct pkey *k = P.def[i];
        char id[2] = { k->c, 0 };
        const char *name = k->kind == K_SHIFT ? "shift" : k->kind == K_BKSP ? "backspace" : k->kind == K_ENTER ? "enter"
                         : k->kind == K_SPACE ? "space" : id;
        UNUSED(name); /* only the test event uses it */
        TEST_EVENT("BOOTPAD_KEY id=%s x=%d y=%d", name, P.cell[i].x + P.cell[i].w / 2, P.cell[i].y + P.cell[i].h / 2);
    }
    TEST_EVENT("BOOTPAD_CURSOR x=%d y=%d", P.cx, P.cy);
}

void bootpad_close(void)
{
    if (!P.open)
        return;
    cursor_hide();
    fb_fill_rect(P.panel, 0x0A1020); /* the console's background */
    console_reserve_bottom(0);
    P.open = false;
    TEST_EVENT("BOOTPAD_CLOSE");
}

void bootpad_redraw(void)
{
    if (P.open)
        draw_all();
}

static int key_at(int32_t x, int32_t y)
{
    for (int i = 0; i < P.nkeys; i++)
        if (rect_contains(P.cell[i], x, y))
            return i;
    return -1;
}

char bootpad_pointer(int32_t dx, int32_t dy, uint8_t buttons)
{
    if (!P.open)
        return 0;
    char out = 0;
    if (dx || dy) {
        cursor_hide();
        P.cx += dx;
        P.cy += dy;
        if (P.cx < 0)
            P.cx = 0;
        if (P.cy < 0)
            P.cy = 0;
        if (P.cx > P.w - 1)
            P.cx = P.w - 1;
        if (P.cy > P.h - 1)
            P.cy = P.h - 1;
        cursor_show();
        TEST_EVENT("BOOTPAD_CURSOR x=%d y=%d", P.cx, P.cy);
    }
    bool was = P.buttons & 1, now = buttons & 1;
    P.buttons = buttons;
    if (now && !was) {
        P.pressed = key_at(P.cx, P.cy);
        if (P.pressed >= 0) {
            cursor_hide();
            draw_key(P.pressed);
            cursor_show();
        }
    } else if (!now && was && P.pressed >= 0) {
        int i = P.pressed;
        P.pressed = -1;
        if (key_at(P.cx, P.cy) == i) {
            const struct pkey *k = P.def[i];
            TEST_EVENT("KEY key=* src=crypt-keypad"); /* which key is not logged: a passphrase */
            switch (k->kind) {
            case K_SHIFT: P.shift = !P.shift; break;
            case K_BKSP: out = '\b'; break;
            case K_ENTER: out = '\n'; break;
            case K_SPACE: out = ' '; P.shift = false; break;
            default:
                out = P.shift ? shifted(k->c) : k->c;
                P.shift = false;
                break;
            }
            draw_all();
        } else {
            cursor_hide();
            draw_key(i);
            cursor_show();
        }
    }
    return out;
}
