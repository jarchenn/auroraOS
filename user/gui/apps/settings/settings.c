/* Settings (0.7, on the toolkit): appearance, display resolution,
 * keyboard layout and repeat, shortcuts, and an About page with real
 * system information. Every control does something. 1.6: a Language page
 * (input method, sample text in Arabic, Hebrew and Japanese), an
 * Accessibility page, the high-contrast theme, and keyboard access to
 * every control. */
#include "desktop/desktop.h"
#include "gui/tk.h"
#include "gui/i18n.h"
#include "apps/app_util.h"
#include "fs/vfs.h"
#include "lib.h"
#include <aurora.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <sys/utsname.h>
#include <unistd.h>
#include "btproto.h"
#include "../../../bin/mixproto.h"

/* Merge of 2.1 with 1.6: 1.6's seven tabs plus 2.1's Bluetooth, eight of
 * 84 px (672 px; the window is at least 680 px wide). */
enum { TAB_APPEARANCE = 0, TAB_DISPLAY, TAB_KEYBOARD, TAB_LANGUAGE, TAB_ACCESS, TAB_SHORTCUTS, TAB_BLUETOOTH, TAB_ABOUT, NTABS };
static const char *const tab_names[NTABS] = { "Appearance", "Display", "Keyboard", "Language", "Accessibility",
                                              "Shortcuts", "Bluetooth", "About" };
#define TAB_W 84
#define NCARDS 3

/* 1.6: sample text (also the Arabic and Japanese golden screenshots). */
static const char *const samples[][2] = {
    { "Arabic", "\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7 \xD8\xA8\xD8\xA7\xD9\x84\xD8\xB9\xD8\xA7\xD9\x84\xD9\x85" },
    { "Mixed", "\xD8\xA7\xD9\x84\xD9\x86\xD8\xB8\xD8\xA7\xD9\x85 Aurora 1.6 \xD9\x8A\xD8\xAF\xD8\xB9\xD9\x85 "
               "\xD8\xA7\xD9\x84\xD8\xB9\xD8\xB1\xD8\xA8\xD9\x8A\xD8\xA9 (\xD9\xA2\xD9\xA0\xD9\xA2\xD9\xA6)" },
    { "Hebrew", "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D \xD7\xA2\xD7\x95\xD7\x9C\xD7\x9D" },
    { "Japanese", "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E\xE3\x81\xAE\xE3\x83\x86\xE3\x82\xAD\xE3\x82\xB9"
                  "\xE3\x83\x88\xE3\x80\x81\xE3\x81\x93\xE3\x82\x93\xE3\x81\xAB\xE3\x81\xA1\xE3\x81\xAF"
                  "\xE4\xB8\x96\xE7\x95\x8C\xE3\x80\x82" },
    { "Mixed", "\xE3\x82\xA2\xE3\x82\xA6\xE3\x83\xAD\xE3\x83\xA9 OS \xE3\x81\xA7\xE6\x97\xA5\xE6\x9C\xAC"
               "\xE8\xAA\x9E\xE3\x82\x92\xE5\x85\xA5\xE5\x8A\x9B\xE3\x81\x99\xE3\x82\x8B" },
};

static struct {
    uint32_t win_id;
    int tab;
    int hover; /* 1..NTABS tabs, 10/11 theme cards */
    struct m_settings set;
    struct m_settings_osk osk;
    bool have_settings;
    struct tk_panel disp, kbd;
    struct tk_widget *mode_list, *mode_apply, *mode_note;
    struct tk_widget *sleep_btn; /* 1.4 */
    struct tk_widget *map_list, *map_apply, *delay_menu, *rate_menu, *kbd_note, *test_field;
    struct tk_widget *osk_menu, *osk_note; /* OSK */
    char mode_names[SETTINGS_MODES][24];
    char map_names[8][40];
    /* 1.6 */
    struct tk_panel lang, access;
    struct tk_widget *ime_list, *ime_apply, *lang_field, *hc_button, *hc_note;
    struct tk_widget *region_menu; /* 2.4 */
    char ime_names[4][48];
    int card_focus;      /* Appearance: keyboard focus on a theme card, -1 = none */
} S;

static const char *const delays[] = { "250 ms", "400 ms", "500 ms", "750 ms", "1000 ms" };
static const uint32_t delay_ms[] = { 250, 400, 500, 750, 1000 };
static const char *const rates[] = { "Off", "10 per second", "20 per second", "30 per second", "40 per second" };
static const uint32_t rate_hz[] = { 0, 10, 20, 30, 40 };

static struct rect tab_rect(struct surface *s, int i)
{
    int32_t w = TAB_W, total = w * NTABS;
    return rect_make((s->w - total) / 2 + i * w, 12, w, 26);
}

static void render_bluetooth(struct surface *s); /* 2.1f, below */

static struct rect theme_card(int mode) { return rect_make(24 + mode * 196, 96, 180, 130); }

static void row(struct surface *s, int32_t *y, const char *k, const char *v)
{
    text_draw(s, FONT_UI, 24, *y, k, g_theme->text_dim);
    text_draw_fit(s, FONT_UI, 190, *y, v, s->w - 214, g_theme->text);
    *y += 20;
}

/* 2.3: a value from /dev/bootstate ("key=value" lines), "" if absent. */
static const char *bootstate_get(const char *text, const char *key, char *out, size_t cap)
{
    size_t kl = strlen(key);
    out[0] = 0;
    for (const char *p = text; p && *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL)
        if (!strncmp(p, key, kl) && p[kl] == '=') {
            size_t n = strcspn(p + kl + 1, "\n");
            if (n >= cap)
                n = cap - 1;
            memcpy(out, p + kl + 1, n);
            out[n] = 0;
            break;
        }
    return out;
}

/* 2.3: "Software update" row, and a notice after an automatic rollback.
 * Only on an installed system (the record exists), so live and test images
 * look as before. Returns true if the rollback notice replaced the box. */
static bool render_update(struct surface *s, int32_t *y, int32_t box_y)
{
    char text[1024], st[24], gv[48], tv[48], gen[16], fr[16], area[8];
    int fd = open("/dev/bootstate", O_RDONLY);
    long n = fd >= 0 ? read(fd, text, sizeof text - 1) : -1;
    if (fd >= 0)
        close(fd);
    if (n <= 0)
        return false;
    text[n] = 0;
    if (strcmp(bootstate_get(text, "area", area, sizeof area), "yes"))
        return false;
    bootstate_get(text, "state", st, sizeof st);
    bootstate_get(text, "good_version", gv, sizeof gv);
    bootstate_get(text, "trial_version", tv, sizeof tv);
    bootstate_get(text, "booted_gen", gen, sizeof gen);
    bootstate_get(text, "failed_release", fr, sizeof fr);
    char buf[160];
    if (!strcmp(st, "trial"))
        snprintf(buf, sizeof buf, "%s on trial (generation %s); 'update status' in Terminal", tv, gen);
    else if (!strcmp(st, "rolled-back"))
        snprintf(buf, sizeof buf, "rolled back to %s (generation %s)", gv, gen);
    else
        snprintf(buf, sizeof buf, "generation %s; 'update check' in Terminal", gen);
    row(s, y, "Software update", buf);
    static bool reported, noticed;
    if (!reported)
        TEST_EVENT("SETTINGS_UPDATE state=%s gen=%s", st, gen);
    reported = true;
    if (strcmp(st, "rolled-back"))
        return false;
    const struct theme *t = g_theme;
    char msg[320];
    snprintf(msg, sizeof msg,
             "The update to %s did not start twice, so Aurora went back to %s automatically. "
             "Your files were not changed. 'update status' in Terminal has the details.",
             tv, gv);
    text_draw(s, FONT_UI_BOLD, 24, box_y, "Update rolled back", t->text);
    draw_round_rect(s, rect_make(20, box_y + 16, s->w - 40, 60), 6, t->warning_bg, 255, 0xF);
    app_draw_wrapped(s, FONT_UI, 30, box_y + 22, s->w - 60, 17, msg, t->warning_text);
    if (!noticed)
        TEST_EVENT("SETTINGS_UPDATE_NOTICE failed_release=%s", fr);
    noticed = true;
    return true;
}

static void render_about(struct surface *s)
{
    const struct theme *t = g_theme;
    int32_t y = 58;
    draw_round_rect_gradient(s, rect_make(24, y, 48, 48), 12, RGB(0x8E, 0x7C, 0xFF), RGB(0x2A, 0x2F, 0x8A));
    logo_draw(s, 48, y + 24);
    text_draw(s, FONT_TITLE, 88, y + 2, "Aurora OS", t->text);
    struct utsname u;
    char buf[160];
    if (uname(&u) == 0)
        snprintf(buf, sizeof buf, "Version %s  (%s)", u.release, u.version);
    else
        snprintf(buf, sizeof buf, "Version %s", AURORA_VERSION);
    text_draw_fit(s, FONT_UI, 88, y + 30, buf, s->w - 112, t->text_dim);
    y += 64;
    struct aurora_sysinfo si;
    memset(&si, 0, sizeof si);
    aurora_sysinfo(&si);
    snprintf(buf, sizeof buf, "x86_64, %u CPU%s (QEMU pc)", si.cpus, si.cpus == 1 ? "" : "s");
    row(s, &y, "Architecture", buf);
    row(s, &y, "Firmware", app_firmware_name());
    if (S.have_settings)
        snprintf(buf, sizeof buf, "%dx%d, 32 bpp%s", S.set.screen_w, S.set.screen_h,
                 S.set.can_set_mode ? ", resolution can change" : "");
    else
        snprintf(buf, sizeof buf, "%dx%d", desktop_width(), desktop_height());
    row(s, &y, "Display", buf);
    uint64_t sec = si.uptime_ms / 1000;
    snprintf(buf, sizeof buf, "%u:%02u:%02u", (unsigned)(sec / 3600), (unsigned)(sec / 60 % 60), (unsigned)(sec % 60));
    row(s, &y, "Uptime", buf);
    snprintf(buf, sizeof buf, "%llu MiB, %llu MiB free", (unsigned long long)(si.total_pages * 4 / 1024),
             (unsigned long long)(si.free_pages * 4 / 1024));
    row(s, &y, "Memory", buf);
    struct aurora_klog k;
    memset(&k, 0, sizeof k);
    aurora_klog(&k);
    snprintf(buf, sizeof buf, "%llu KiB in use", (unsigned long long)(k.heap_used / 1024));
    row(s, &y, "Kernel heap", buf);
    if (k.home_persistent)
        snprintf(buf, sizeof buf, "data disk, %u of %u KiB used", k.pfs_used_blocks * 4, k.pfs_total_blocks * 4);
    else
        snprintf(buf, sizeof buf, "RAM only, %u KiB used", k.ram_bytes / 1024);
    row(s, &y, "/home storage", buf);
    snprintf(buf, sizeof buf, "%u processes, %u threads", si.procs, si.threads);
    row(s, &y, "Running", buf);
    snprintf(buf, sizeof buf, "%s", text_font_is_bitmap(FONT_UI) ? "bitmap fallback (Spleen)" : "DejaVu (TrueType)");
    row(s, &y, "Fonts", buf);
    int32_t box_y = y + 16;
    if (render_update(s, &y, box_y + 20))
        return;
    y += 6;
    widget_separator(s, 24, y, s->w - 48);
    y += 10;
    text_draw(s, FONT_UI_BOLD, 24, y, "Limitations", t->text);
    y += 20;
    draw_round_rect(s, rect_make(20, y - 4, s->w - 40, 60), 6, t->warning_bg, 255, 0xF);
    app_draw_wrapped(s, FONT_UI, 30, y + 2, s->w - 60, 17,
                     "Software rendering only. Text shaping covers the scripts of the shipped fonts "
                     "(Latin, Greek, Cyrillic, Arabic, Hebrew, Japanese). Bluetooth: keyboards, mice and "
                     "headphones (sound output only). Tested only in QEMU.",
                     t->warning_text);
}

static void render_shortcuts(struct surface *s)
{
    const struct theme *t = g_theme;
    static const char *const keys[][2] = {
        { "Alt+Tab", "Bring the next window to the front" },
        { "Ctrl+W", "Close the focused window" },
        { "Ctrl+M", "Minimize the focused window" },
        { "Ctrl+1 .. Ctrl+4", "Open Terminal, Files, Notes, Settings" },
        { "Dock click", "Open, focus or restore an app" },
        { "Ctrl+S", "Notes: save (Ctrl+Shift+S: save as)" },
        { "Ctrl+N / Ctrl+O", "Notes: new note / open a file" },
        { "Ctrl+C / X / V", "Copy, cut, paste (Terminal: Ctrl+V)" },
        { "Enter / Backspace", "Files: open item / go up" },
        { "Up / Down", "Terminal: command history" },
        { "PgUp / PgDn, wheel", "Scroll back" },
        { "Esc", "Close a menu or dialog" },
        { "Ctrl+5", "Open Images" },
        { "Ctrl+Space", "Input method on / off (Japanese)" },
        { "F10", "Menu bar (arrows, Enter)" },
        { "Ctrl+Alt+Up", "Maximize or restore the focused window" },
    };
    int32_t y = 60;
    for (size_t i = 0; i < ARRAY_LEN(keys); i++) {
        widget_badge(s, 24, y - 1, keys[i][0], t->sidebar_bg, t->text);
        text_draw(s, FONT_UI, 200, y, keys[i][1], t->text);
        y += 24;
    }
}

static void render_appearance(struct surface *s)
{
    const struct theme *t = g_theme;
    text_draw(s, FONT_UI_BOLD, 24, 62, "Theme", t->text);
    for (int d = 0; d < NCARDS; d++) {
        struct rect c = theme_card(d);
        bool sel = t->mode == d;
        draw_round_rect(s, c, 10, t->field_bg, 255, 0xF);
        draw_round_frame(s, c, 10, sel ? t->accent : t->field_border, 255);
        if (sel)
            draw_round_frame(s, rect_inset(c, 1), 9, t->accent, 255);
        else if (S.hover == 10 + d)
            draw_round_frame(s, rect_inset(c, 1), 9, t->field_border, 255);
        if (S.card_focus == d) /* 1.6: keyboard focus */
            draw_round_frame(s, rect_inset(c, -3), 13, t->focus_ring, 255);
        struct rect pv = rect_make(c.x + 14, c.y + 14, c.w - 28, 74);
        if (d == THEME_CONTRAST)
            draw_round_rect(s, pv, 6, RGB(0, 0, 0), 255, 0xF);
        else
            draw_round_rect_gradient(s, pv, 6, RGB(0x10, 0x1A, 0x48), RGB(0x46, 0x2C, 0x78));
        uint32_t wbg = d == THEME_DARK ? RGB(0x24, 0x25, 0x2B) : d ? RGB(0, 0, 0) : RGB(0xF7, 0xF7, 0xF9);
        uint32_t wtb = d == THEME_DARK ? RGB(0x30, 0x31, 0x38) : d ? RGB(0, 0, 0) : RGB(0xEC, 0xEC, 0xF0);
        struct rect mw = rect_make(pv.x + 22, pv.y + 14, pv.w - 44, 48);
        draw_round_rect(s, mw, 5, wbg, 255, 0xF);
        draw_round_rect(s, rect_make(mw.x, mw.y, mw.w, 14), 5, wtb, 255, 1 | 2);
        draw_circle(s, mw.x + 8, mw.y + 7, 3, RGB(0xFF, 0x5F, 0x57), 255);
        draw_circle(s, mw.x + 17, mw.y + 7, 3, RGB(0xFE, 0xBC, 0x2E), 255);
        draw_circle(s, mw.x + 26, mw.y + 7, 3, RGB(0x28, 0xC8, 0x40), 255);
        if (d == THEME_CONTRAST) {
            draw_round_frame(s, mw, 5, RGB(0xFF, 0xFF, 0xFF), 255);
            text_draw(s, FONT_UI_BOLD, mw.x + 10, mw.y + 20, "Aa", RGB(0xFF, 0xFF, 0x00));
        }
        const char *lbl = d == THEME_CONTRAST ? "High contrast" : d ? "Dark" : "Light";
        text_draw(s, FONT_UI, c.x + (c.w - text_width(FONT_UI, lbl)) / 2, c.y + c.h - 30, lbl,
                  sel ? t->accent : t->text);
    }
    text_draw(s, FONT_UI, 24, 246, "Changes apply immediately to every window.", t->text_dim);
    text_draw(s, FONT_UI, 24, 266, "Also available: 'theme light|dark|contrast' in Terminal. Tab and Enter pick a theme.",
              t->text_dim);
    /* Text samples at three sizes (also used by the golden screenshots). */
    text_draw(s, FONT_UI_BOLD, 24, 300, "Text", t->text);
    text_draw(s, text_font_at(0, 11), 24, 324, "Small 11 px: The quick brown fox jumps over the lazy dog.", t->text);
    text_draw(s, text_font_at(0, 15), 24, 344, "Body 15 px: Ångström, café, naïve, déjà vu.", t->text);
    text_draw(s, text_font_at(1, 24), 24, 370, "Large 24 px: AVATAR Wavy", t->text);
}

static void render_display(struct surface *s)
{
    const struct theme *t = g_theme;
    text_draw(s, FONT_UI_BOLD, 24, 62, "Resolution", t->text);
    char cur[64];
    snprintf(cur, sizeof cur, "Current: %dx%d", desktop_width(), desktop_height());
    text_draw(s, FONT_UI, 24, 84, cur, t->text_dim);
    /* 1.4: power (battery, AC, sleep) */
    struct aurora_power_status ps;
    bool have = aurora_power_status(&ps) == 0;
    text_draw(s, FONT_UI_BOLD, 284, 160, "Power", t->text);
    char line[64];
    if (have && ps.have_battery && ps.battery_present)
        snprintf(line, sizeof line, "Battery %d%%%s", ps.battery_percent,
                 (ps.battery_state & AURORA_BAT_CHARGING) ? ", charging" : "");
    else
        snprintf(line, sizeof line, "No battery");
    text_draw(s, FONT_UI, 284, 182, line, t->text_dim);
    snprintf(line, sizeof line, "%s", have && ps.s3_supported ? "Sleep: suspend to RAM" : "Sleep: not supported");
    text_draw(s, FONT_UI, 284, 200, line, t->text_dim);
    S.sleep_btn->enabled = have && ps.s3_supported;
    tk_render(&S.disp, s);
}

static void do_sleep(struct tk_widget *w, void *ctx)
{
    (void)w;
    (void)ctx;
    TEST_EVENT("SETTINGS_SLEEP");
    ui_power(3);
}

static void render_keyboard(struct surface *s)
{
    const struct theme *t = g_theme;
    text_draw(s, FONT_UI_BOLD, 24, 62, "Layout", t->text);
    text_draw(s, FONT_UI_BOLD, 290, 62, "Key repeat", t->text);
    text_draw(s, FONT_UI, 290, 88, "Delay", t->text_dim);
    text_draw(s, FONT_UI, 290, 140, "Rate", t->text_dim);
    text_draw(s, FONT_UI_BOLD, 24, 262, "Try it", t->text);
    text_draw(s, FONT_UI_BOLD, 290, 198, "On-screen keyboard", t->text); /* OSK */
    tk_render(&S.kbd, s);
}

static void render_language(struct surface *s)
{
    const struct theme *t = g_theme;
    text_draw(s, FONT_UI_BOLD, 24, 62, "Input method", t->text);
    text_draw(s, FONT_UI, 290, 62, "Ctrl+Space turns it on and off.", t->text_dim);
    /* 2.4: the region: language of the apps, numbers and dates */
    text_draw(s, FONT_UI_BOLD, 300, 96, _("Region"), t->text);
    char num[32], when[48], sample[96];
    i18n_number(1234567.89, num, sizeof num);
    i18n_datetime(1796048700, when, sizeof when);
    snprintf(sample, sizeof sample, "%s   %s", num, when);
    text_draw(s, FONT_UI, 300, 154, sample, t->text_dim);
    text_draw(s, FONT_SMALL, 300, 174, _("Apps opened from now on use it."), t->text_dim);
    text_draw(s, FONT_UI_BOLD, 24, 218, "Sample text", t->text);
    int32_t y = 242;
    for (size_t i = 0; i < ARRAY_LEN(samples); i++) {
        text_draw(s, FONT_UI, 24, y + 3, samples[i][0], t->text_dim);
        const struct text_font *f = text_font_at(0, 18);
        int32_t x = 110;
        size_t n = strlen(samples[i][1]);
        if (text_is_rtl(samples[i][1], n)) /* right-to-left paragraphs align right */
            x = s->w - 24 - text_width_n(f, samples[i][1], n);
        text_draw(s, f, x, y, samples[i][1], t->text);
        y += 30;
    }
    text_draw(s, FONT_UI_BOLD, 24, 400, "Try it", t->text);
    tk_render(&S.lang, s);
}

static void render_access(struct surface *s)
{
    const struct theme *t = g_theme;
    text_draw(s, FONT_UI_BOLD, 24, 62, "High contrast", t->text);
    tk_set_text(S.hc_button, t->mode == THEME_CONTRAST ? "Turn High Contrast Off" : "Turn High Contrast On");
    text_draw(s, FONT_UI_BOLD, 24, 160, "Keyboard", t->text);
    static const char *const lines[] = {
        "Every app works without a mouse: Tab moves between controls, Enter or",
        "Space activates, arrows move in lists, Escape closes dialogs and menus.",
        "F10 opens the menu bar; Ctrl+1..5 open the apps; Alt+Tab switches windows.",
        "Ctrl+Alt+Up maximizes. In Files, Tab moves between the list and Locations.",
    };
    for (size_t i = 0; i < ARRAY_LEN(lines); i++)
        text_draw(s, FONT_UI, 24, 184 + (int32_t)i * 20, lines[i], t->text);
    text_draw(s, FONT_UI_BOLD, 24, 280, "Assistive technology", t->text);
    app_draw_wrapped(s, FONT_UI, 24, 304, s->w - 48, 19,
                     "Every window describes itself as a tree of roles and names (window, button, list, text "
                     "field...). Run 'a11y' in the Terminal to print the tree of every open window.",
                     t->text);
    tk_render(&S.access, s);
}

static void render(struct window *w, struct surface *s)
{
    (void)w;
    const struct theme *t = g_theme;
    draw_fill(s, rect_make(0, 0, s->w, s->h), t->win_bg);
    struct rect all = rect_make(tab_rect(s, 0).x, 12, tab_rect(s, NTABS - 1).x + TAB_W - tab_rect(s, 0).x, 26);
    draw_round_rect(s, all, 7, t->sidebar_bg, 255, 0xF);
    for (int i = 0; i < NTABS; i++) {
        struct rect r = tab_rect(s, i);
        bool sel = S.tab == i;
        if (sel) {
            draw_round_rect(s, rect_inset(r, 2), 6, t->button_bg, 255, 0xF);
            draw_round_frame(s, rect_inset(r, 2), 6, t->button_border, 255);
        }
        text_draw(s, FONT_UI, r.x + (r.w - text_width(FONT_UI, tab_names[i])) / 2,
                  r.y + (r.h - text_height(FONT_UI)) / 2, tab_names[i], sel ? t->text : t->text_dim);
    }
    widget_separator(s, 0, 48, s->w);
    switch (S.tab) {
    case TAB_APPEARANCE: render_appearance(s); break;
    case TAB_DISPLAY: render_display(s); break;
    case TAB_KEYBOARD: render_keyboard(s); break;
    case TAB_LANGUAGE: render_language(s); break;
    case TAB_ACCESS: render_access(s); break;
    case TAB_SHORTCUTS: render_shortcuts(s); break;
    case TAB_BLUETOOTH: render_bluetooth(s); break;
    default: render_about(s); break;
    }
}


/* ---- Bluetooth (2.1f) --------------------------------------------------------------
 * On/off, nearby devices (Scan), pairing with the passkey shown large, and
 * forgetting a device. Everything goes through btd's control socket; events
 * arrive on a subscribed, non-blocking connection read from tick(). */
#define BT_ROWS 12
static struct {
    struct tk_panel p;
    struct tk_widget *state, *power, *scan, *list, *pair, *forget, *note, *passkey;
    struct tk_widget *audio, *quieter, *louder; /* 2.2: the sound output and the system volume */
    int master;
    int fd;
    char buf[1024];
    size_t len;
    bool on, present;
    int n;
    char addr[BT_ROWS][18];
    char rows[BT_ROWS][96];
    bool bonded[BT_ROWS];
    char pairing[18];
    uint64_t next_try;
    bool dirty;
} B = { .fd = -1 };

static const char *bt_item(void *ctx, int i, int *icon)
{
    (void)ctx;
    *icon = 0;
    return B.rows[i];
}

/* 2.2: the mixer's output and the system volume ('Q' on "system.audio"). */
static int mixer_query(char *out, size_t cap)
{
    int fd = aurora_local_connect("system.audio", O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        return -1;
    static const uint8_t q[MIX_HDR] = { 'Q', MIX_PROTO_VERSION }; /* 1.0b framing */
    write(fd, q, sizeof q);
    struct pollfd p = { fd, POLLIN, 0 };
    char buf[256];
    ssize_t n = -1;
    if (poll(&p, 1, 300) > 0)
        n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n < MIX_HDR || buf[0] != 'q' || buf[1] != MIX_PROTO_VERSION)
        return -1;
    buf[n] = 0;
    snprintf(out, cap, "%s", buf + MIX_HDR);
    return 0;
}

static void bt_audio_refresh(void)
{
    char q[256], name[48] = "-", out[16] = "none", line[160];
    int master = -1, absvol = 0;
    if (mixer_query(q, sizeof q) != 0) {
        tk_set_text(B.audio, "Sound output: the audio service is not running.");
        return;
    }
    char *o = strstr(q, "output="), *nm = strstr(q, "name="), *m = strstr(q, "master="), *a = strstr(q, "absvol=");
    if (o)
        sscanf(o, "output=%15s", out);
    if (nm)
        sscanf(nm, "name=%47[^=]", name);
    char *cut = strstr(name, " master");
    if (cut)
        *cut = 0;
    if (m)
        master = atoi(m + 7);
    if (a)
        absvol = atoi(a + 7);
    B.master = master;
    if (!strcmp(out, "bluetooth"))
        snprintf(line, sizeof line, "Sound output: %s (Bluetooth)  -  volume %d%%", name, master);
    else
        snprintf(line, sizeof line, "Sound output: %s  -  volume %d%%",
                 !strcmp(out, "speakers") ? "Speakers" : "none (connect headphones)", master);
    tk_set_text(B.audio, line);
    static char shown[160];
    if (strcmp(shown, line)) { /* report changes only (test builds) */
        snprintf(shown, sizeof shown, "%s", line);
        TEST_EVENT("SETTINGS_AUDIO out=%s master=%d absvol=%d", out, master, absvol);
    }
}

static void bt_volume(int delta)
{
    if (B.master < 0)
        return;
    int v = B.master + delta;
    v = v < 0 ? 0 : v > 100 ? 100 : v;
    int fd = aurora_local_connect("system.audio", O_CLOEXEC);
    if (fd < 0)
        return;
    uint8_t m[MIX_HDR + 1] = { 'M', MIX_PROTO_VERSION, (uint8_t)v };
    write(fd, m, sizeof m);
    static const uint8_t q[MIX_HDR] = { 'Q', MIX_PROTO_VERSION };
    write(fd, q, sizeof q); /* a round trip: applied when the answer comes */
    char buf[256];
    struct pollfd p = { fd, POLLIN, 0 };
    if (poll(&p, 1, 300) > 0)
        read(fd, buf, sizeof buf);
    close(fd);
    bt_audio_refresh();
}

static void bt_quieter(struct tk_widget *w, void *ctx)
{
    (void)w;
    (void)ctx;
    bt_volume(-10);
}

static void bt_louder(struct tk_widget *w, void *ctx)
{
    (void)w;
    (void)ctx;
    bt_volume(10);
}

static void bt_refresh(void)
{
    static char st[4096];
    B.dirty = false;
    bt_audio_refresh();
    if (bt_request("status", st, sizeof st, 500) || !st[0]) {
        B.present = false;
        tk_set_text(B.state, "The Bluetooth service is not running.");
        tk_list_set(B.list, 0, bt_item, NULL);
        return;
    }
    B.present = strncmp(st, "adapter state=absent", 20) != 0;
    B.on = strstr(st, "adapter state=on") != NULL;
    char line[128];
    if (!B.present) {
        snprintf(line, sizeof line, "No Bluetooth adapter found.");
    } else {
        char *a = strstr(st, "addr="), *u = strstr(st, "usb=");
        snprintf(line, sizeof line, "%s  -  adapter %.17s (USB %.9s)", B.on ? "On" : strstr(st, "state=failed") ? "Failed" : "Off",
                 a ? a + 5 : "?", u ? u + 4 : "?");
    }
    tk_set_text(B.state, line);
    tk_set_text(B.power, B.on ? "Turn Off" : "Turn On");
    B.power->enabled = B.present;
    B.scan->enabled = B.on;
    int n = 0;
    for (char *l = st; l && *l && n < BT_ROWS; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) {
        if (strncmp(l, "device ", 7))
            continue;
        char addr[18] = "", link[4] = "", kind[12] = "", name[48] = "-";
        int bonded = 0, connected = 0, battery = -1;
        sscanf(l, "device addr=%17s link=%3s kind=%11s bonded=%d connected=%d", addr, link, kind, &bonded, &connected);
        char *b = strstr(l, "battery="), *nm = strstr(l, "name=");
        if (b)
            battery = atoi(b + 8);
        if (nm) {
            snprintf(name, sizeof name, "%s", nm + 5);
            name[strcspn(name, "\r\n")] = 0;
        }
        snprintf(B.addr[n], sizeof B.addr[n], "%s", addr);
        B.bonded[n] = bonded;
        char bat[16] = "";
        if (battery >= 0)
            snprintf(bat, sizeof bat, ", %d%%", battery);
        bool headphones = !strcmp(kind, "audio"); /* 2.2 */
        snprintf(B.rows[n], sizeof B.rows[n], "%s  (%s %s)  %s%s", name, link, headphones ? "headphones" : kind,
                 connected ? (headphones ? "connected, sound output" : "connected") : bonded ? "paired" : "not paired",
                 bat);
        n++;
    }
    B.n = n;
    tk_list_set(B.list, n, bt_item, NULL);
    static char shown[BT_ROWS * 18 + 1];
    char now[BT_ROWS * 18 + 1] = "";
    for (int i = 0; i < n; i++)
        strcat(now, B.addr[i]);
    if (strcmp(now, shown)) { /* the rows changed: report them (test builds) */
        strcpy(shown, now);
        for (int i = 0; i < n; i++)
            TEST_EVENT("SETTINGS_BT_ROW i=%d addr=%s", i, B.addr[i]);
    }
    TEST_EVENT("SETTINGS_BT state=%s devices=%d", B.on ? "on" : B.present ? "off" : "absent", n);
}

static void bt_send(const char *req)
{
    char out[256];
    if (bt_request(req, out, sizeof out, 3000) == 0 && !strncmp(out, "error", 5)) {
        out[strcspn(out, "\n")] = 0;
        tk_set_text(B.note, out + 6);
    }
    B.dirty = true;
}

static void bt_power(struct tk_widget *w, void *ctx)
{
    (void)w;
    (void)ctx;
    bt_send(B.on ? "power off" : "power on");
}

static void bt_scan(struct tk_widget *w, void *ctx)
{
    (void)w;
    (void)ctx;
    tk_set_text(B.note, "Scanning for 20 seconds. Put the device in pairing mode.");
    bt_send("discover on");
}

static int bt_sel(void) { return B.list->selected >= 0 && B.list->selected < B.n ? B.list->selected : -1; }

static void bt_pair(struct tk_widget *w, void *ctx)
{
    (void)w;
    (void)ctx;
    int i = bt_sel();
    if (i < 0)
        return;
    char req[48];
    snprintf(req, sizeof req, "pair %s", B.addr[i]);
    snprintf(B.pairing, sizeof B.pairing, "%s", B.addr[i]);
    tk_set_text(B.note, "Pairing...");
    TEST_EVENT("SETTINGS_BT_PAIR addr=%s", B.addr[i]);
    bt_send(req);
}

static void bt_forget(struct tk_widget *w, void *ctx)
{
    (void)w;
    (void)ctx;
    int i = bt_sel();
    if (i < 0 || !B.bonded[i])
        return;
    char req[48];
    snprintf(req, sizeof req, "forget %s", B.addr[i]);
    tk_set_text(B.note, "Forgotten. Its keys were removed.");
    bt_send(req);
}

static void bt_event(const char *l)
{
    char kw[24], a[18];
    if (sscanf(l, "%23s %17s", kw, a) < 1)
        return;
    char m[160];
    if (!strcmp(kw, "passkey") && strlen(l) > 26) {
        snprintf(m, sizeof m, "Type %s on the keyboard, then press Enter", l + 26);
        tk_set_text(B.passkey, m);
        TEST_EVENT("SETTINGS_BT_PASSKEY addr=%s passkey=%s", a, l + 26);
    } else if (!strcmp(kw, "paired")) {
        tk_set_text(B.passkey, "");
        snprintf(m, sizeof m, "Paired: %s", l + 25);
        tk_set_text(B.note, m);
    } else if (!strcmp(kw, "pair-failed")) {
        tk_set_text(B.passkey, "");
        snprintf(m, sizeof m, "Pairing failed: %s", strlen(l) > 30 ? l + 30 : "");
        tk_set_text(B.note, m);
        TEST_EVENT("SETTINGS_BT_FAILED addr=%s", a);
    } else if (!strcmp(kw, "connected")) {
        snprintf(m, sizeof m, "Connected: %s", a);
        tk_set_text(B.note, m);
    }
    B.dirty = true;
}

static void bt_tick(uint64_t now)
{
    if (B.fd < 0 && now >= B.next_try) {
        B.fd = bt_subscribe();
        B.next_try = now + 2000;
        B.dirty = true;
    }
    if (B.fd >= 0) {
        ssize_t n = read(B.fd, B.buf + B.len, sizeof B.buf - 1 - B.len);
        if (n == 0) {
            close(B.fd);
            B.fd = -1;
            B.dirty = true;
        } else if (n > 0) {
            B.len += (size_t)n;
            B.buf[B.len] = 0;
            char *nl;
            while ((nl = strchr(B.buf, '\n'))) {
                *nl = 0;
                if (!strncmp(B.buf, "event ", 6))
                    bt_event(B.buf + 6);
                size_t used = (size_t)(nl - B.buf) + 1;
                memmove(B.buf, nl + 1, B.len - used + 1);
                B.len -= used;
            }
            if (B.len >= sizeof B.buf - 1)
                B.len = 0;
        }
    }
    if (B.dirty)
        bt_refresh();
}

static void build_bt(struct window *w)
{
    tk_init(&B.p, w);
    B.state = tk_add(&B.p, TK_LABEL, rect_make(24, 84, 500, 22), "");
    B.state->style = 1;
    B.power = tk_add(&B.p, TK_BUTTON, rect_make(24, 112, 110, 28), "Turn On");
    B.power->on_activate = bt_power;
    B.scan = tk_add(&B.p, TK_BUTTON, rect_make(144, 112, 110, 28), "Scan");
    B.scan->on_activate = bt_scan;
    B.list = tk_add(&B.p, TK_LIST, rect_make(24, 150, 500, 170), NULL);
    B.list->on_activate = bt_pair;
    B.pair = tk_add(&B.p, TK_BUTTON, rect_make(24, 330, 110, 28), "Pair");
    B.pair->style = BTN_PRIMARY;
    B.pair->on_activate = bt_pair;
    B.forget = tk_add(&B.p, TK_BUTTON, rect_make(144, 330, 110, 28), "Forget");
    B.forget->on_activate = bt_forget;
    B.passkey = tk_add(&B.p, TK_LABEL, rect_make(24, 368, 500, 30), "");
    B.passkey->style = 3;
    B.note = tk_add(&B.p, TK_LABEL, rect_make(24, 404, 500, 22), "");
    B.note->style = 1;
    /* 2.2: where sound goes and the system volume */
    B.quieter = tk_add(&B.p, TK_BUTTON, rect_make(294, 330, 110, 28), "Quieter");
    B.quieter->on_activate = bt_quieter;
    B.louder = tk_add(&B.p, TK_BUTTON, rect_make(414, 330, 110, 28), "Louder");
    B.louder->on_activate = bt_louder;
    B.audio = tk_add(&B.p, TK_LABEL, rect_make(24, 430, 500, 22), "");
    B.audio->style = 1;
    B.master = -1;
}

static void render_bluetooth(struct surface *s)
{
    text_draw(s, FONT_UI_BOLD, 24, 62, "Bluetooth", g_theme->text);
    tk_render(&B.p, s);
}

/* ---- toolkit pages ------------------------------------------------------------- */

static const char *mode_item(void *ctx, int i, int *icon)
{
    (void)ctx;
    *icon = 0;
    return S.mode_names[i];
}

static const char *map_item(void *ctx, int i, int *icon)
{
    (void)ctx;
    *icon = 0;
    return S.map_names[i];
}

static void apply_mode(struct tk_widget *w, void *ctx)
{
    (void)w;
    (void)ctx;
    int i = S.mode_list->selected;
    if (!S.have_settings || i < 0 || i >= (int)S.set.nmodes)
        return;
    TEST_EVENT("SETTINGS_MODE w=%d h=%d", S.set.modes[i].w, S.set.modes[i].h);
    ui_set_mode(S.set.modes[i].w, S.set.modes[i].h);
}

static void apply_map(struct tk_widget *w, void *ctx)
{
    (void)w;
    (void)ctx;
    int i = S.map_list->selected;
    if (!S.have_settings || i < 0 || i >= (int)S.set.nkeymaps)
        return;
    TEST_EVENT("SETTINGS_KEYMAP name=%s", S.set.keymaps[i]);
    ui_set_keymap(S.set.keymaps[i]);
}

static void apply_repeat(struct tk_widget *w, void *ctx)
{
    (void)ctx;
    uint32_t d = S.set.delay_ms, r = S.set.rate_hz;
    if (w == S.delay_menu && w->selected >= 0)
        d = delay_ms[w->selected];
    if (w == S.rate_menu && w->selected >= 0)
        r = rate_hz[w->selected];
    ui_set_repeat(d, r);
}

/* OSK: Automatic / Always / Off, remembered by the display server. */
static const char *const osk_modes[] = { "Automatic", "Always", "Off" };

static void apply_osk(struct tk_widget *w, void *ctx)
{
    (void)ctx;
    if (w->selected < 0 || w->selected > 2)
        return;
    TEST_EVENT("SETTINGS_OSK mode=%d", w->selected);
    ui_set_osk(w->selected);
}

static void label_menus(void)
{
    char d[32], r[32];
    snprintf(d, sizeof d, "%u ms", S.set.delay_ms);
    snprintf(r, sizeof r, S.set.rate_hz ? "%u per second" : "Off", S.set.rate_hz);
    tk_set_text(S.delay_menu, d);
    tk_set_text(S.rate_menu, r);
    tk_set_text(S.osk_menu, osk_modes[S.osk.mode <= 2 ? S.osk.mode : 0]);
    tk_set_text(S.osk_note, S.osk.mode == 0 ? (S.osk.keyboard_seen ? "Hidden: a keyboard was found."
                                                                   : "Shown: no keyboard found yet.")
                            : S.osk.mode == 1 ? "Always shown." : "Shown only from the menu bar.");
}

static const char *ime_item(void *ctx, int i, int *icon);

static void on_settings(const struct m_settings *s, const struct m_settings_osk *osk)
{
    S.set = *s;
    S.osk = *osk;
    S.have_settings = true;
    int cur = -1;
    for (uint32_t i = 0; i < s->nmodes && i < SETTINGS_MODES; i++) {
        snprintf(S.mode_names[i], sizeof S.mode_names[i], "%d x %d", s->modes[i].w, s->modes[i].h);
        if (s->modes[i].w == s->screen_w && s->modes[i].h == s->screen_h)
            cur = (int)i;
    }
    tk_list_set(S.mode_list, (int)s->nmodes, mode_item, NULL);
    if (S.mode_list->selected < 0)
        tk_list_select(S.mode_list, cur);
    S.mode_apply->enabled = s->can_set_mode != 0;
    tk_set_text(S.mode_note, s->can_set_mode ? "Windows are moved and resized to fit the new size."
                                             : "This display adapter cannot change resolution.");
    int curmap = -1;
    for (uint32_t i = 0; i < s->nkeymaps && i < 8; i++) {
        snprintf(S.map_names[i], sizeof S.map_names[i], "%s%s", s->keymaps[i],
                 !strcmp(s->keymaps[i], s->keymap) ? "  (active)" : "");
        if (!strcmp(s->keymaps[i], s->keymap))
            curmap = (int)i;
    }
    tk_list_set(S.map_list, (int)s->nkeymaps, map_item, NULL);
    if (S.map_list->selected < 0)
        tk_list_select(S.map_list, curmap);
    label_menus();
    int curime = -1;
    for (uint32_t i = 0; i < s->nimes && i < 4; i++) {
        const char *label = !strcmp(s->imes[i], "kana") ? "Japanese (romaji to kana)"
                            : !strcmp(s->imes[i], "direct") ? "Direct (keyboard layout only)" : s->imes[i];
        snprintf(S.ime_names[i], sizeof S.ime_names[i], "%s%s", label, !strcmp(s->imes[i], s->ime) ? "  (active)" : "");
        if (!strcmp(s->imes[i], s->ime))
            curime = (int)i;
    }
    tk_list_set(S.ime_list, (int)s->nimes, ime_item, NULL);
    if (S.ime_list->selected < 0)
        tk_list_select(S.ime_list, curime);
    tk_set_text(S.hc_button, s->dark == THEME_CONTRAST ? "Turn High Contrast Off" : "Turn High Contrast On");
    TEST_EVENT("SETTINGS_STATE w=%d h=%d keymap=%s delay=%u rate=%u modes=%u", s->screen_w, s->screen_h, s->keymap,
               s->delay_ms, s->rate_hz, s->nmodes);
    wm_invalidate(wm_get(S.win_id));
}

static const char *ime_item(void *ctx, int i, int *icon)
{
    (void)ctx;
    *icon = 0;
    return S.ime_names[i];
}

static void apply_ime(struct tk_widget *w, void *ctx)
{
    (void)w;
    (void)ctx;
    int i = S.ime_list->selected;
    if (!S.have_settings || i < 0 || i >= (int)S.set.nimes)
        return;
    TEST_EVENT("SETTINGS_IME name=%s", S.set.imes[i]);
    ui_set_ime(S.set.imes[i]);
    ui_on_settings(on_settings);
}

static void toggle_contrast(struct tk_widget *w, void *ctx)
{
    (void)w;
    (void)ctx;
    int mode = g_theme->mode == THEME_CONTRAST ? THEME_LIGHT : THEME_CONTRAST;
    TEST_EVENT("SETTINGS_THEME mode=%s", theme_mode_name(mode));
    ui_set_theme_mode(mode);
}

/* 2.4: saved in ~/.locale; this window switches at once, other apps when opened */
static void apply_region(struct tk_widget *w, void *ctx)
{
    (void)ctx;
    int nl;
    const struct i18n_locale *ls = i18n_locales(&nl);
    if (w->selected < 0 || w->selected >= nl)
        return;
    int r = i18n_save(ls[w->selected].name);
    i18n_set(ls[w->selected].name);
    tk_set_text(w, ls[w->selected].label);
    TEST_EVENT("SETTINGS_LOCALE name=%s saved=%d", ls[w->selected].name, r == 0);
}

static void lang_typed(struct tk_widget *w, void *ctx)
{
    (void)ctx;
    TEST_EVENT("SETTINGS_LANG_TYPED text=%s", w->text);
}

static void build_pages(struct window *w)
{
    tk_init(&S.disp, w);
    S.mode_list = tk_add(&S.disp, TK_LIST, rect_make(24, 108, 240, 260), NULL);
    S.mode_list->on_activate = apply_mode;
    S.mode_apply = tk_add(&S.disp, TK_BUTTON, rect_make(284, 108, 120, 28), "Apply");
    S.mode_apply->style = BTN_PRIMARY;
    S.mode_apply->on_activate = apply_mode;
    S.mode_note = tk_add(&S.disp, TK_LABEL, rect_make(24, 378, 500, 22), "");
    S.mode_note->style = 1;
    S.sleep_btn = tk_add(&S.disp, TK_BUTTON, rect_make(284, 224, 120, 28), "Sleep");
    S.sleep_btn->on_activate = do_sleep;

    tk_init(&S.kbd, w);
    S.map_list = tk_add(&S.kbd, TK_LIST, rect_make(24, 84, 240, 130), NULL);
    S.map_list->on_activate = apply_map;
    S.map_apply = tk_add(&S.kbd, TK_BUTTON, rect_make(24, 222, 120, 28), "Use Layout");
    S.map_apply->style = BTN_PRIMARY;
    S.map_apply->on_activate = apply_map;
    S.delay_menu = tk_add(&S.kbd, TK_MENU, rect_make(290, 108, 180, 26), "500 ms");
    S.delay_menu->nitems = (int)ARRAY_LEN(delays);
    for (int i = 0; i < S.delay_menu->nitems; i++)
        S.delay_menu->items[i] = delays[i];
    S.delay_menu->on_activate = apply_repeat;
    S.rate_menu = tk_add(&S.kbd, TK_MENU, rect_make(290, 160, 180, 26), "30 per second");
    S.rate_menu->nitems = (int)ARRAY_LEN(rates);
    for (int i = 0; i < S.rate_menu->nitems; i++)
        S.rate_menu->items[i] = rates[i];
    S.rate_menu->on_activate = apply_repeat;
    S.test_field = tk_add(&S.kbd, TK_FIELD, rect_make(24, 286, 446, 28), "");
    str_copy(S.test_field->placeholder, "Type here to try the layout (US-International: ' then e gives \xC3\xA9)",
             sizeof S.test_field->placeholder);
    S.kbd_note = tk_add(&S.kbd, TK_LABEL, rect_make(24, 322, 446, 22),
                        "Caps Lock lights the keyboard LED. Dead keys combine with the next letter.");
    S.kbd_note->style = 1;
    S.osk_menu = tk_add(&S.kbd, TK_MENU, rect_make(290, 216, 180, 26), "Automatic"); /* OSK */
    S.osk_menu->nitems = (int)ARRAY_LEN(osk_modes);
    for (int i = 0; i < S.osk_menu->nitems; i++)
        S.osk_menu->items[i] = osk_modes[i];
    S.osk_menu->on_activate = apply_osk;
    S.osk_note = tk_add(&S.kbd, TK_LABEL, rect_make(290, 244, 260, 18), "");
    S.osk_note->style = 1;

    tk_init(&S.lang, w);
    S.ime_list = tk_add(&S.lang, TK_LIST, rect_make(24, 84, 250, 74), NULL);
    S.ime_list->on_activate = apply_ime;
    S.ime_apply = tk_add(&S.lang, TK_BUTTON, rect_make(24, 166, 150, 28), "Use Input Method");
    S.ime_apply->style = BTN_PRIMARY;
    S.ime_apply->on_activate = apply_ime;
    S.lang_field = tk_add(&S.lang, TK_FIELD, rect_make(24, 424, 560, 28), "");
    str_copy(S.lang_field->placeholder, "Type here (Ctrl+Space: Japanese input)", sizeof S.lang_field->placeholder);
    S.lang_field->on_change = lang_typed;
    {
        int nl;
        const struct i18n_locale *ls = i18n_locales(&nl);
        S.region_menu = tk_add(&S.lang, TK_MENU, rect_make(300, 118, 260, 26), i18n_locale()->label);
        S.region_menu->nitems = MIN(nl, TK_MENU_ITEMS);
        for (int i = 0; i < S.region_menu->nitems; i++)
            S.region_menu->items[i] = ls[i].label;
        S.region_menu->on_activate = apply_region;
    }

    tk_init(&S.access, w);
    S.hc_button = tk_add(&S.access, TK_BUTTON, rect_make(24, 86, 200, 28), "Turn High Contrast On");
    S.hc_button->style = BTN_PRIMARY;
    S.hc_button->on_activate = toggle_contrast;
    S.hc_note = tk_add(&S.access, TK_LABEL, rect_make(24, 122, 560, 22),
                       "White on black, yellow focus rings, opaque menu bar and dock.");
    S.hc_note->style = 1;
    build_bt(w);
}

static struct tk_panel *page(void)
{
    switch (S.tab) {
    case TAB_DISPLAY: return &S.disp;
    case TAB_KEYBOARD: return &S.kbd;
    case TAB_LANGUAGE: return &S.lang;
    case TAB_ACCESS: return &S.access;
    case TAB_BLUETOOTH: return &B.p; /* 2.1 */
    default: return NULL;
    }
}

static void tab_changed(void)
{
    TEST_EVENT("SETTINGS tab=%s", tab_names[S.tab]);
    S.card_focus = -1;
    if (S.tab == TAB_DISPLAY || S.tab == TAB_KEYBOARD || S.tab == TAB_LANGUAGE || S.tab == TAB_ACCESS)
        ui_on_settings(on_settings);
    struct tk_panel *p = page();
    if (p && !tk_focused(p)) { /* keyboard users land on the first control */
        for (int i = 0; i < p->n; i++)
            if (p->w[i].visible && p->w[i].enabled && p->w[i].kind != TK_LABEL) {
                tk_focus(p, &p->w[i]);
                break;
            }
    }
}

static void mouse(struct window *w, const struct win_mouse *m)
{
    struct surface *s = &w->content;
    struct tk_panel *p = page();
    if (p && m->y > 48 && tk_mouse(p, m)) {
        if (S.tab == TAB_KEYBOARD && m->kind == WM_MOUSE_DOWN && S.test_field->hover == false)
            ; /* focus stays where the panel put it */
        return;
    }
    int h = 0;
    for (int i = 0; i < NTABS; i++)
        if (rect_contains(tab_rect(s, i), m->x, m->y))
            h = 1 + i;
    if (S.tab == TAB_APPEARANCE)
        for (int d = 0; d < NCARDS; d++)
            if (rect_contains(theme_card(d), m->x, m->y))
                h = 10 + d;
    if (m->kind == WM_MOUSE_MOVE) {
        if (h != S.hover) {
            S.hover = h;
            wm_invalidate(w);
        }
        return;
    }
    if (m->kind != WM_MOUSE_DOWN)
        return;
    if (h >= 1 && h <= NTABS) {
        S.tab = h - 1;
        tab_changed();
    } else if (h >= 10) {
        if (g_theme->mode != h - 10)
            ui_set_theme_mode(h - 10);
    }
    wm_invalidate(w);
}

static void key(struct window *w, const struct key_event *e)
{
    struct tk_panel *p = page();
    /* Ctrl+PgUp / Ctrl+PgDn switch pages even while a control has the
     * keyboard (Left/Right do when no control uses them). */
    bool ctrl = (e->mods & MOD_CTRL) != 0;
    if (!(ctrl && (e->key == KEY_PGUP || e->key == KEY_PGDN)) && p && tk_key(p, e))
        return;
    if (ctrl && e->key == KEY_TAB)
        return;
    /* 1.6: Appearance from the keyboard: Tab moves between the theme
     * cards, Enter or Space applies the focused one. */
    if (S.tab == TAB_APPEARANCE && e->key == KEY_TAB) {
        S.card_focus = (S.card_focus + ((e->mods & MOD_SHIFT) ? NCARDS - 1 : 1) + NCARDS) % NCARDS;
        TEST_EVENT("SETTINGS_CARD focus=%s", theme_mode_name(S.card_focus));
        wm_invalidate(w);
        return;
    }
    if (S.tab == TAB_APPEARANCE && S.card_focus >= 0 && e->key == KEY_ENTER) {
        if (g_theme->mode != S.card_focus)
            ui_set_theme_mode(S.card_focus);
        return;
    }
    if ((e->key == KEY_LEFT || (ctrl && e->key == KEY_PGUP)) && S.tab > 0)
        S.tab--;
    else if ((e->key == KEY_RIGHT || (ctrl && e->key == KEY_PGDN)) && S.tab < NTABS - 1)
        S.tab++;
    else
        return;
    tab_changed();
    wm_invalidate(w);
}

static void text(struct window *w, const char *utf8)
{
    struct tk_panel *p = page();
    if (p && tk_text(p, utf8)) {
        if (S.tab == TAB_KEYBOARD)
            TEST_EVENT("SETTINGS_TYPED text=%s", S.test_field->text);
        wm_invalidate(w);
    } else if (S.tab == TAB_APPEARANCE && S.card_focus >= 0 && !strcmp(utf8, " ")) {
        if (g_theme->mode != S.card_focus)
            ui_set_theme_mode(S.card_focus);
    }
}

static void tick(struct window *w, uint64_t now)
{
    static uint64_t last;
    struct tk_panel *p = page();
    if (p)
        tk_tick(p, now);
    if (S.tab == TAB_BLUETOOTH) {
        bool was = B.dirty;
        bt_tick(now);
        if (was || B.dirty)
            wm_invalidate(w);
        static uint64_t lastbt;
        if (now / 1000 != lastbt) { /* keep the list fresh (scan results, battery) */
            lastbt = now / 1000;
            B.dirty = true;
            wm_invalidate(w);
        }
    }
    if (S.tab == TAB_ABOUT && now / 1000 != last) {
        last = now / 1000;
        wm_invalidate(w);
    }
}

static void destroyed(struct window *w)
{
    (void)w;
    S.win_id = 0;
}

static void resized(struct window *w) { wm_invalidate(w); }

static int a11y(struct window *w, struct a11y_node *out, int max)
{
    struct surface *s = &w->content;
    int n = 0;
    for (int i = 0; i < NTABS && n < max; i++)
        a11y_node_set(&out[n++], A11Y_TAB, 1, tab_rect(s, i), tab_names[i], NULL, i == S.tab ? A11Y_SELECTED : 0);
    if (n < max)
        a11y_node_set(&out[n++], A11Y_PANE, 1, rect_make(0, 49, s->w, s->h - 49), tab_names[S.tab], NULL, 0);
    if (S.tab == TAB_APPEARANCE) {
        static const char *const cards[NCARDS] = { "Light", "Dark", "High contrast" };
        for (int d = 0; d < NCARDS && n < max; d++)
            a11y_node_set(&out[n++], A11Y_BUTTON, 2, theme_card(d), cards[d], NULL,
                          (g_theme->mode == d ? A11Y_SELECTED : 0) | (S.card_focus == d ? A11Y_FOCUSED : 0));
    } else if (S.tab == TAB_LANGUAGE) {
        for (size_t i = 0; i < ARRAY_LEN(samples) && n < max; i++)
            a11y_node_set(&out[n++], A11Y_LABEL, 2, rect_make(24, 242 + (int32_t)i * 30, s->w - 48, 28), samples[i][0],
                          samples[i][1], 0);
    }
    struct tk_panel *p = page();
    if (p)
        n += tk_a11y(p, out + n, max - n, 2);
    return n;
}

static const struct window_ops ops = {
    .render = render, .key = key, .text = text, .mouse = mouse, .tick = tick, .destroyed = destroyed,
    .resized = resized, .a11y = a11y,
};

static struct window *settings_open(const char *arg)
{
    int tab = TAB_APPEARANCE;
    if (arg && (!strcmp(arg, "about") || !strcmp(arg, "update"))) /* 2.3: "update" after a rollback */
        tab = TAB_ABOUT;
    else if (arg && !strcmp(arg, "display"))
        tab = TAB_DISPLAY;
    else if (arg && !strcmp(arg, "keyboard"))
        tab = TAB_KEYBOARD;
    else if (arg && !strcmp(arg, "language"))
        tab = TAB_LANGUAGE;
    else if (arg && !strcmp(arg, "accessibility"))
        tab = TAB_ACCESS;
    else if (arg && !strcmp(arg, "bluetooth"))
        tab = TAB_BLUETOOTH;
    struct window *w = wm_get(S.win_id);
    if (!w) {
        w = wm_create_ex(APP_SETTINGS, "Settings", 700, 520, WINF_RESIZABLE, 680, 480, 0, 0, &ops, NULL);
        S.card_focus = -1;
        if (!w)
            return NULL;
        S.win_id = w->id;
        build_pages(w);
        ui_on_settings(on_settings);
    }
    S.tab = tab;
    wm_set_title(w, S.tab == TAB_ABOUT ? "About Aurora" : "Settings");
    wm_invalidate(w);
    wm_focus(w);
    tab_changed();
    return w;
}

int main(int argc, char **argv)
{
    i18n_init("settings");
    return app_main(APP_SETTINGS, "Settings", settings_open, argc, argv);
}
