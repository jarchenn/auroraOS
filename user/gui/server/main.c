/* Aurora display server (0.7): owns /dev/display and /dev/input, accepts
 * apps on the local socket "system.display", composes their shared-memory
 * buffers with server-side decorations, the menu bar, the dock, menus and
 * the cursor, routes input, keeps the clipboard, and launches apps. init
 * restarts it if it exits. */
#include "server.h"
#include "compose.h"
#include "perf.h"
#include "ime.h"
#include "osk.h"
#include "notify.h"
#include "gui/i18n.h"
#include "lib.h"
#include <aurora.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>

extern char **environ;

static int disp_fd = -1, input_fd = -1, listen_fd = -1;
static struct client clients[MAX_CLIENTS];
static struct surface wallpaper;
static int32_t scr_w, scr_h;
static int32_t cur_x, cur_y;
static uint8_t buttons;
static uint32_t generation;

/* Interaction state; windows are referenced by id and re-validated. */
static uint32_t drag_id, capture_id, hover_win_id;
static uint32_t resize_id;
static struct rect resize_ghost;
static int32_t drag_off_x, drag_off_y;
static uint32_t ctrl_press_id;
static int ctrl_press_which;
static int dock_hover = -1, dock_press = -1;
static uint64_t last_click_ms;
static int32_t last_click_x, last_click_y;
static uint32_t last_click_win;
static uint64_t last_second;

/* Key repeat (software; hardware typematic repeats are dropped). */
static uint32_t repeat_delay = 500, repeat_rate = 30;
static uint16_t repeat_sc;
static uint64_t repeat_next;
static uint16_t keys_down[8];

/* Clipboard: the server keeps its own copy (survives the source exiting). */
static char clip_mime[32];
static char *clip_data;
static uint32_t clip_len;

/* Menus */
enum { MENU_NONE = 0, MENU_AURORA, MENU_APP, MENU_APPS /* 2.4 */ };
static int menu_open;
static int menu_hover = -1;
static struct rect menu_rect;
static struct rect mb_aurora_rect, mb_app_rect, mb_clock_rect, mb_power_rect, mb_bt_rect;
static struct rect mb_osk_rect; /* OSK: the on-screen keyboard button */
static struct rect mb_apps_rect, mb_bell_rect, mb_desk_rect; /* 2.4: Apps menu, notifications, desktops */
static int drag_snap;            /* 2.4: SNAP_* (3 = maximize) a title drag would end in */
static struct rect snap_ghost;
/* 1.4: power status shown in the menu bar (only on machines with a battery
 * or an AC adapter), refreshed on /dev/power events. */
static int power_fd = -1;
static struct aurora_power_status pstat;
static bool pstat_valid;

struct menu_item {
    const char *label;
    const char *shortcut;
    int action;
};
enum { ACT_NONE = 0, ACT_ABOUT, ACT_SETTINGS, ACT_THEME, ACT_REBOOT, ACT_MINIMIZE, ACT_CLOSE, ACT_CYCLE, ACT_WELCOME,
       ACT_POWEROFF, ACT_SLEEP, ACT_LOGOUT, ACT_OSK,
       /* 2.4 */
       ACT_SNAP_LEFT, ACT_SNAP_RIGHT, ACT_TILE, ACT_NEXT_DESK, ACT_MOVE_NEXT_DESK, ACT_NOTIFY, ACT_APP0 = 100 };

static struct menu_item aurora_items[] = {
    { "About Aurora", "", ACT_ABOUT },
    { "Settings...", "", ACT_SETTINGS },
    { "Welcome Guide", "", ACT_WELCOME },
    { "Dark Appearance", "", ACT_THEME },
    { NULL, NULL, ACT_NONE },
    { "Sleep", "", ACT_SLEEP },
    { "Log Out", "", ACT_LOGOUT },
    { "Restart", "", ACT_REBOOT },
    { "Shut Down", "", ACT_POWEROFF },
    { NULL, NULL, ACT_NONE },
    { "Show On-Screen Keyboard", "", ACT_OSK }, /* OSK: last, so earlier items keep their places */
};
#define AURORA_ITEM_OSK (ARRAY_LEN(aurora_items) - 1)
static struct menu_item app_items[] = {
    { "Minimize", "Ctrl+M", ACT_MINIMIZE },
    { "Close Window", "Ctrl+W", ACT_CLOSE },
    { NULL, NULL, ACT_NONE },
    { "Next Window", "Alt+Tab", ACT_CYCLE },
    /* 2.4 */
    { NULL, NULL, ACT_NONE },
    { "Snap Left", "Ctrl+Alt+Left", ACT_SNAP_LEFT },
    { "Snap Right", "Ctrl+Alt+Right", ACT_SNAP_RIGHT },
    { "Tile Windows", "Ctrl+Alt+T", ACT_TILE },
    { "Next Desktop", "Ctrl+Alt+1..4", ACT_NEXT_DESK },
    { "Move to Next Desktop", "", ACT_MOVE_NEXT_DESK },
    { "Notifications", "Ctrl+Alt+N", ACT_NOTIFY },
};

/* 2.4: the Apps menu. Apps past Images are APP_OTHER clients; the server
 * keeps them single-instance by the name they say hello with. */
static const struct { const char *label, *program, *client; } app_list[] = {
    { "Terminal", "terminal", NULL }, { "Files", "files", NULL }, { "Notes", "notes", NULL },
    { "Settings", "settings", NULL }, { "Images", "viewer", NULL },
    { "Calculator", "calculator", "Calculator" }, { "Code Editor", "code", "Code" }, { "Mail", "mail", "Mail" },
    { "Music", "music", "Music" }, { "Search", "search", "Search" }, { "System Monitor", "monitor", "Monitor" },
};
static struct menu_item apps_items[ARRAY_LEN(app_list)];

#define MENU_ITEM_H 24
#define MENU_W 220
#define SETTINGS_FILE "/home/.display.conf"

/* 1.6: drag and drop. A drag starts when the app holding the pointer
 * sends C_DRAG_START; the server then owns the pointer until the button
 * is released and delivers S_DROP to the window under it. */
static struct {
    bool active;
    struct client *src;
    char mime[32];
    char label[64];
    char *data;
    uint32_t len;
    struct rect drawn;   /* label badge on screen */
} dnd;

/* 1.6: accessibility queries being collected for one requester. */
static struct {
    struct client *req;
    uint32_t serial;
    int outstanding;
    uint64_t deadline;
} a11yq;

static void paint_dnd(struct surface *s);
static struct rect dnd_rect(void);

int32_t desktop_width(void) { return scr_w; }
int32_t desktop_height(void) { return scr_h; }

/* ---- 1.6: outputs ---------------------------------------------------------------- */

static struct rect outputs[AURORA_DISP_MAX_OUTPUTS];
static int noutputs;
static uint32_t out_driver;

static void read_outputs(void)
{
    struct aurora_display_outputs o;
    noutputs = 0;
    if (ioctl(disp_fd, AURORA_DISP_OUTPUTS, &o) == 0 && o.n > 0) {
        out_driver = o.driver;
        for (uint32_t i = 0; i < o.n && i < AURORA_DISP_MAX_OUTPUTS; i++)
            outputs[noutputs++] = rect_make(o.out[i].x, o.out[i].y, o.out[i].w, o.out[i].h);
    }
    if (!noutputs)
        outputs[noutputs++] = rect_make(0, 0, scr_w, scr_h);
    if (noutputs == 1)
        outputs[0] = rect_make(0, 0, scr_w, scr_h); /* a single output is the whole screen */
}

struct rect desktop_primary(void) { return outputs[0]; }
int desktop_outputs(void) { return noutputs; }
struct rect desktop_output(int i) { return i >= 0 && i < noutputs ? outputs[i] : outputs[0]; }

int desktop_output_at(int32_t x, int32_t y)
{
    for (int i = 0; i < noutputs; i++)
        if (rect_contains(outputs[i], x, y))
            return i;
    return -1;
}

struct rect desktop_output_area(int32_t x, int32_t y)
{
    int i = desktop_output_at(x, y);
    if (i <= 0)
        return wm_work_area();
    return outputs[i];
}
void desktop_damage(struct rect r) { compositor_damage(r); }

struct rect dock_rect(void)
{
    int32_t n = 4;
    int32_t w = n * DOCK_ICON + (n - 1) * DOCK_GAP + 2 * DOCK_PAD;
    int32_t h = DOCK_ICON + 2 * DOCK_PAD;
    struct rect p = desktop_primary(); /* 1.6 */
    return rect_make(p.x + (p.w - w) / 2, p.y + p.h - h - DOCK_MARGIN, w, h);
}

static struct rect dock_item_rect(int i)
{
    struct rect d = dock_rect();
    return rect_make(d.x + DOCK_PAD + i * (DOCK_ICON + DOCK_GAP), d.y + DOCK_PAD, DOCK_ICON, DOCK_ICON);
}

static struct rect tooltip_rect(int i)
{
    struct rect it = dock_item_rect(i);
    int32_t w = text_width(FONT_UI, app_names[i]) + 20;
    return rect_make(it.x + (it.w - w) / 2, it.y - 40, w, 26);
}

/* ---- clients ---------------------------------------------------------------- */

void send_to(struct client *c, uint16_t type, uint32_t win, const void *p, size_t n)
{
    if (!c || !c->alive)
        return;
    if (proto_send(c->fd, type, win, p, n, NULL, 0) < 0 && errno != EAGAIN)
        c->alive = false; /* reaped in the main loop */
}

static void ime_caret_for(struct window *w)
{
    if (!w)
        return;
    struct rect c = wm_content_rect(w);
    if (w->has_caret)
        ime_set_caret(rect_make(c.x + w->caret.x, c.y + w->caret.y, w->caret.w, w->caret.h));
    else
        ime_set_caret(rect_make(c.x + 16, c.y + 16, 2, 18));
}

/* 2.4: events for screen readers (C_A11Y_WATCH clients). */
void a11y_announce(int kind, const struct window *w, const char *text)
{
    struct m_a11y_event e;
    memset(&e, 0, sizeof e);
    e.kind = (uint32_t)kind;
    e.window = w ? w->id : 0;
    if (w)
        str_copy(e.app, wm_app_name(w), sizeof e.app);
    str_copy(e.text, text ? text : "", sizeof e.text);
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (clients[i].alive && clients[i].a11y_watch)
            send_to(&clients[i], S_A11Y_EVENT, 0, &e, sizeof e);
}

void send_focus_change(struct window *old, struct window *now)
{
    if (old == now)
        return;
    a11y_announce(A11Y_EV_FOCUS, now, now ? now->title : "");
    ime_focus_changed(); /* 1.6: a composition goes to the window it was typed in */
    ime_caret_for(now);
    struct m_focus f0 = { 0 }, f1 = { 1 };
    if (old)
        send_to(old->c, S_FOCUS, old->cid, &f0, sizeof f0);
    if (now)
        send_to(now->c, S_FOCUS, now->cid, &f1, sizeof f1);
}

static void broadcast(uint16_t type, const void *p, size_t n)
{
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (clients[i].alive)
            send_to(&clients[i], type, 0, p, n);
}

static void report_mem(const char *why)
{
    struct aurora_klog k;
    if (aurora_klog(&k) == 0)
        TEST_EVENT("MEM why=%s heap_used=%llu allocs=%llu mapped=%llu", why, (unsigned long long)k.heap_used,
                   (unsigned long long)k.heap_allocs, (unsigned long long)k.heap_mapped);
}

static void show_login(void);
static bool session_active(void);

static void drop_client(struct client *c)
{
    if (a11yq.req == c)
        memset(&a11yq, 0, sizeof a11yq);
    if (dnd.active && dnd.src == c)
        dnd.src = NULL; /* the drop still happens; nobody to tell */
    wm_destroy_client(c);
    close(c->fd);
    TEST_EVENT("CLIENT_GONE app=%s pid=%d", c->name[0] ? c->name : "?", c->pid);
    /* 1.3: without a session the login screen must stay up. */
    if (!session_active() && !strcmp(c->name, "Login"))
        show_login();
    memset(c, 0, sizeof *c);
    c->fd = -1;
    report_mem("close");
}

/* ---- settings ------------------------------------------------------------------ */

static void save_settings(void)
{
    FILE *f = fopen(SETTINGS_FILE, "w");
    if (!f)
        return;
    fprintf(f, "dark=%d\nkeymap=%s\nrepeat_delay=%u\nrepeat_rate=%u\nime=%s\n", g_theme->mode, keymap_name(),
            repeat_delay, repeat_rate, ime_selected()); /* 1.6: dark = theme mode, ime */
    fprintf(f, "osk=%s\n", osk_mode_name(osk_mode()));
    fclose(f);
}

static void load_settings(void)
{
    bool loaded = false;
    FILE *f = fopen(SETTINGS_FILE, "r");
    if (f) {
        char line[96];
        while (fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            char *eq = strchr(line, '=');
            if (!eq)
                continue;
            *eq = 0;
            const char *v = eq + 1;
            if (!strcmp(line, "dark"))
                theme_set_mode(atoi(v));
            else if (!strcmp(line, "ime"))
                ime_select(v);
            else if (!strcmp(line, "osk") && osk_mode_from_name(v) >= 0)
                osk_set_mode(osk_mode_from_name(v));
            else if (!strcmp(line, "keymap"))
                loaded = keymap_load(v);
            else if (!strcmp(line, "repeat_delay"))
                repeat_delay = (uint32_t)CLAMP(atoi(v), 150, 2000);
            else if (!strcmp(line, "repeat_rate"))
                repeat_rate = (uint32_t)CLAMP(atoi(v), 0, 60);
        }
        fclose(f);
    }
    if (!loaded && !keymap_load("us"))
        fprintf(stderr, "display: no keymap in /system/keymaps; keyboard text is unavailable\n");
}

struct settings_payload { /* S_SETTINGS: the 1.0 structure, then 1.1's appendix */
    struct m_settings s;
    struct m_settings_osk osk;
};

static void fill_settings(struct settings_payload *pl)
{
    memset(pl, 0, sizeof *pl);
    struct m_settings *s = &pl->s;
    str_copy(s->keymap, keymap_name(), sizeof s->keymap);
    s->nkeymaps = (uint32_t)keymap_list(s->keymaps, 8);
    s->delay_ms = repeat_delay;
    s->rate_hz = repeat_rate;
    s->screen_w = scr_w;
    s->screen_h = scr_h;
    struct aurora_display_info info;
    if (ioctl(disp_fd, AURORA_DISP_INFO, &info) == 0) {
        s->can_set_mode = info.can_set_mode;
        s->nmodes = MIN(info.nmodes, (uint32_t)SETTINGS_MODES);
        for (uint32_t i = 0; i < s->nmodes; i++) {
            s->modes[i].w = (int32_t)info.modes[i].width;
            s->modes[i].h = (int32_t)info.modes[i].height;
        }
    }
    s->dark = g_theme->mode;
    str_copy(s->ime, ime_selected(), sizeof s->ime);
    s->nimes = (uint32_t)ime_list(s->imes, 4);
    s->noutputs = (uint32_t)noutputs;
    pl->osk.mode = (uint8_t)osk_mode();
    pl->osk.visible = osk_visible() ? 1 : 0;
    pl->osk.keyboard_seen = osk_keyboard_was_seen() ? 1 : 0;
}

static void broadcast_settings(void)
{
    struct settings_payload s;
    fill_settings(&s);
    broadcast(S_SETTINGS, &s, sizeof s);
}

/* ---- painting -------------------------------------------------------------------- */

static const char *focused_app_name(void)
{
    struct window *f = wm_focused();
    return f ? wm_app_name(f) : "Desktop";
}

static void layout_menubar(void)
{
    mb_aurora_rect = rect_make(6, 2, 26 + text_width(FONT_UI_BOLD, "Aurora") + 10, MENUBAR_H - 4);
    mb_app_rect = rect_make(mb_aurora_rect.x + mb_aurora_rect.w + 4, 2,
                            text_width(FONT_UI_BOLD, focused_app_name()) + 18, MENUBAR_H - 4);
    mb_apps_rect = rect_make(mb_app_rect.x + mb_app_rect.w + 4, 2, text_width(FONT_UI, _("Apps")) + 18, MENUBAR_H - 4);
    int32_t cw = text_width(FONT_UI, "Uptime 00:00:00") + 16;
    mb_clock_rect = rect_make(desktop_primary().w - cw - 4, 0, cw + 4, MENUBAR_H);
    int32_t pw = (pstat_valid && (pstat.have_battery || pstat.have_ac)) ? text_width(FONT_UI, "AC 100%") + 34 : 0;
    mb_power_rect = rect_make(mb_clock_rect.x - pw, 0, pw, MENUBAR_H);
    /* 2.1: the Bluetooth item, left of the power indicator */
    const char *bt = btstatus_text();
    int32_t btw = bt[0] ? text_width(FONT_UI, bt) + 16 : 0;
    mb_bt_rect = rect_make(mb_power_rect.x - btw, 0, btw, MENUBAR_H);
    /* OSK: its button sits left of the input-method badge */
    int32_t bw = MAX(text_width(FONT_UI_BOLD, ime_badge()) + 10, 22);
    mb_osk_rect = rect_make(mb_bt_rect.x - bw - 6 - 36, 3, 30, MENUBAR_H - 6); /* left of 2.1's Bluetooth item too */
    mb_bell_rect = rect_make(mb_osk_rect.x - 30, 3, 26, MENUBAR_H - 6); /* 2.4 */
    mb_desk_rect = rect_make(mb_bell_rect.x - 4 - DESKS * 14, 3, DESKS * 14, MENUBAR_H - 6);
}

/* 2.4: one square per virtual desktop, the current one filled. */
static void paint_desks(struct surface *s)
{
    const struct theme *t = g_theme;
    for (int i = 0; i < DESKS; i++) {
        struct rect r = rect_make(mb_desk_rect.x + i * 14 + 2, MENUBAR_H / 2 - 5, 10, 10);
        if (i == wm_desk())
            draw_round_rect(s, r, 2, t->menubar_text, 255, 0xF);
        else
            draw_round_frame(s, r, 2, t->menubar_text, 200);
    }
}

/* OSK: a small keyboard drawn in the menu bar; highlighted while shown. */
static void paint_osk_button(struct surface *s)
{
    const struct theme *t = g_theme;
    struct rect r = mb_osk_rect;
    bool on = osk_visible();
    if (on)
        draw_round_rect(s, r, 4, t->accent, 255, 0xF);
    uint32_t c = on ? t->accent_text : t->menubar_text;
    struct rect k = rect_make(r.x + 4, r.y + 4, r.w - 8, r.h - 8);
    draw_round_frame(s, k, 2, c, 255);
    for (int row = 0; row < 2; row++)
        for (int i = 0; i < 5; i++)
            draw_fill(s, rect_make(k.x + 3 + i * 4, k.y + 3 + row * 3, 2, 2), c);
    draw_fill(s, rect_make(k.x + 6, k.y + k.h - 4, k.w - 12, 2), c);
}

static void paint_menubar(struct surface *s)
{
    const struct theme *t = g_theme;
    int32_t pw = desktop_primary().w; /* 1.6: the menu bar is on the primary output */
    draw_blend(s, rect_make(0, 0, pw, MENUBAR_H), t->menubar_bg, t->menubar_alpha);
    draw_hline(s, 0, MENUBAR_H - 1, pw, t->dark ? RGB(0, 0, 0) : RGB(0xC8, 0xC8, 0xD2));
    if (menu_open == MENU_AURORA)
        draw_round_rect(s, mb_aurora_rect, 5, t->accent, 60, 0xF);
    if (menu_open == MENU_APP)
        draw_round_rect(s, mb_app_rect, 5, t->accent, 60, 0xF);
    if (menu_open == MENU_APPS)
        draw_round_rect(s, mb_apps_rect, 5, t->accent, 60, 0xF);
    int32_t ty = (MENUBAR_H - text_height(FONT_UI_BOLD)) / 2;
    logo_draw(s, mb_aurora_rect.x + 12, MENUBAR_H / 2);
    text_draw(s, FONT_UI_BOLD, mb_aurora_rect.x + 26, ty, "Aurora", t->menubar_text);
    text_draw(s, FONT_UI_BOLD, mb_app_rect.x + 8, ty, focused_app_name(), t->menubar_text);
    text_draw(s, FONT_UI, mb_apps_rect.x + 9, ty, _("Apps"), t->menubar_text);
    if (session_active()) {
        paint_desks(s);
        notify_paint_bell(s, mb_bell_rect);
    }
    char up[32];
    uint64_t sec = gui_now_ms() / 1000;
    snprintf(up, sizeof up, "Uptime %u:%02u:%02u", (unsigned)(sec / 3600), (unsigned)(sec / 60 % 60),
             (unsigned)(sec % 60));
    text_draw(s, FONT_UI, mb_clock_rect.x + 8, ty, up, t->menubar_text);
    /* 1.6: input method indicator, left of the clock (and of 1.4's power indicator). */
    const char *badge = ime_badge();
    int32_t bw = MAX(text_width(FONT_UI_BOLD, badge) + 10, 22);
    struct rect br = rect_make(mb_bt_rect.x - bw - 6, 4, bw, MENUBAR_H - 8); /* left of 2.1's Bluetooth item */
    draw_round_rect(s, br, 4, ime_on() ? t->accent : t->menubar_text, ime_on() ? 255 : 40, 0xF);
    text_draw(s, FONT_UI_BOLD, br.x + (bw - text_width(FONT_UI_BOLD, badge)) / 2, ty, badge,
              ime_on() ? t->accent_text : t->menubar_text);
    paint_osk_button(s);
    if (mb_power_rect.w > 0) {
        /* battery outline, fill by charge, then the percentage */
        int32_t bx = mb_power_rect.x + 6, by = MENUBAR_H / 2 - 5;
        bool bat = pstat.have_battery && pstat.battery_present;
        draw_frame(s, rect_make(bx, by, 20, 10), t->menubar_text);
        draw_fill(s, rect_make(bx + 20, by + 3, 2, 4), t->menubar_text);
        int pct = bat && pstat.battery_percent >= 0 ? pstat.battery_percent : 0;
        if (bat)
            draw_fill(s, rect_make(bx + 2, by + 2, 16 * pct / 100, 6),
                      pct <= 10 ? RGB(0xE0, 0x40, 0x40) : t->menubar_text);
        char lbl[24];
        if (bat)
            snprintf(lbl, sizeof lbl, "%s%d%%", (pstat.have_ac && pstat.ac_online) ? "AC " : "", pct);
        else
            snprintf(lbl, sizeof lbl, "%s", pstat.ac_online ? "AC" : "-");
        text_draw(s, FONT_UI, bx + 26, ty, lbl, t->menubar_text);
    }
    /* 2.1: Bluetooth status, left of the power indicator */
    if (btstatus_text()[0])
        text_draw(s, FONT_UI, mb_bt_rect.x + 8, ty, btstatus_text(), t->menubar_text);
}

static void power_refresh(void)
{
    struct aurora_power_status st;
    if (aurora_power_status(&st) != 0)
        return;
    bool changed = !pstat_valid || memcmp(&st, &pstat, sizeof st) != 0;
    pstat = st;
    pstat_valid = true;
    if (changed) {
        compositor_damage(rect_make(0, 0, scr_w, MENUBAR_H));
        if (st.have_battery || st.have_ac)
            TEST_EVENT("MENUBAR_POWER battery=%d pct=%d state=%u ac=%u", st.battery_present ? 1 : 0,
                       st.battery_percent, st.battery_state, st.ac_online);
    }
}

/* Events from /dev/power: refresh the indicator; after a resume, repaint
 * everything (the kernel already put the last frame back). */
static void power_events(void)
{
    char buf[1024];
    long n;
    bool resumed = false;
    while ((n = read(power_fd, buf, sizeof buf - 1)) > 0) {
        buf[n] = 0;
        if (strstr(buf, "resume cycle="))
            resumed = true;
        if (strstr(buf, "suspend") || resumed) {
            /* Keyboards are reset across S3, so a key held at suspend never
             * reports its release: forget held keys and stop the repeat. */
            repeat_sc = 0;
            memset(keys_down, 0, sizeof keys_down);
        }
    }
    power_refresh();
    if (resumed) {
        compositor_damage_all();
        TEST_EVENT("DISPLAY_RESUMED");
    }
}

static void paint_dock(struct surface *s)
{
    const struct theme *t = g_theme;
    struct rect d = dock_rect();
    draw_shadow(s, d, 18, 14, 70);
    draw_round_rect(s, d, 18, t->dock_bg, t->dock_alpha, 0xF);
    draw_round_frame(s, d, 18, t->dock_border, t->dark ? 160 : 120);
    for (int i = 0; i < 4; i++) {
        struct rect r = dock_item_rect(i);
        icon_draw(s, i, r.x, r.y, dock_press == i);
        struct window *w = wm_find_app(i);
        if (w) {
            uint32_t c = t->dark ? RGB(0xEE, 0xEE, 0xF4) : RGB(0x30, 0x30, 0x38);
            draw_circle(s, r.x + r.w / 2, d.y + d.h - 5, 2, c, w->state == WIN_MINIMIZED ? 110 : 255);
        }
    }
    if (dock_hover >= 0 && !buttons) {
        struct rect tr = tooltip_rect(dock_hover);
        draw_round_rect(s, tr, 7, t->dark ? RGB(0x30, 0x31, 0x3A) : RGB(0xFF, 0xFF, 0xFF), 235, 0xF);
        draw_round_frame(s, tr, 7, RGB(0, 0, 0), 50);
        text_draw(s, FONT_UI, tr.x + 10, tr.y + (tr.h - text_height(FONT_UI)) / 2, app_names[dock_hover], t->text);
    }
}

static struct menu_item *menu_items(int *count)
{
    if (menu_open == MENU_AURORA) {
        *count = (int)ARRAY_LEN(aurora_items);
        return aurora_items;
    }
    if (menu_open == MENU_APPS) {
        for (size_t i = 0; i < ARRAY_LEN(app_list); i++) {
            static const char *const keys[] = { "Ctrl+1", "Ctrl+2", "Ctrl+3", "Ctrl+4", "Ctrl+5" };
            apps_items[i].label = app_list[i].label;
            apps_items[i].shortcut = i < 5 ? keys[i] : (i == 9 ? "Ctrl+Alt+Space" : "");
            apps_items[i].action = ACT_APP0 + (int)i;
        }
        *count = (int)ARRAY_LEN(apps_items);
        return apps_items;
    }
    *count = (int)ARRAY_LEN(app_items);
    return app_items;
}

static struct rect menu_item_rect(int i)
{
    int32_t y = menu_rect.y + 6;
    int count;
    struct menu_item *it = menu_items(&count);
    for (int k = 0; k < i; k++)
        y += it[k].label ? MENU_ITEM_H : 9;
    return rect_make(menu_rect.x + 6, y, menu_rect.w - 12, it[i].label ? MENU_ITEM_H : 9);
}

static void layout_menu(void)
{
    int count;
    struct menu_item *it = menu_items(&count);
    int32_t h = 12;
    for (int i = 0; i < count; i++)
        h += it[i].label ? MENU_ITEM_H : 9;
    int32_t x = menu_open == MENU_AURORA ? mb_aurora_rect.x : menu_open == MENU_APPS ? mb_apps_rect.x : mb_app_rect.x;
    menu_rect = rect_make(x, MENUBAR_H + 2, MENU_W, h);
}

static void paint_menu(struct surface *s)
{
    if (!menu_open)
        return;
    const struct theme *t = g_theme;
    draw_shadow(s, menu_rect, 8, 12, 80);
    draw_round_rect(s, menu_rect, 8, t->dark ? RGB(0x2B, 0x2C, 0x34) : RGB(0xFA, 0xFA, 0xFC), 245, 0xF);
    draw_round_frame(s, menu_rect, 8, RGB(0, 0, 0), t->dark ? 160 : 50);
    int count;
    struct menu_item *it = menu_items(&count);
    bool have_window = wm_focused() != NULL;
    for (int i = 0; i < count; i++) {
        struct rect r = menu_item_rect(i);
        if (!it[i].label) {
            widget_separator(s, r.x + 4, r.y + 4, r.w - 8);
            continue;
        }
        bool enabled = menu_open != MENU_APP || have_window;
        uint32_t fg = enabled ? t->text : t->text_dim;
        if (i == menu_hover && enabled) {
            draw_round_rect(s, r, 5, t->accent, 255, 0xF);
            fg = t->accent_text;
        }
        int32_t ty = r.y + (r.h - text_height(FONT_UI)) / 2;
        text_draw(s, FONT_UI, r.x + 10, ty, _(it[i].label), fg); /* 2.4: translated when drawn */
        if (it[i].shortcut && it[i].shortcut[0])
            text_draw(s, FONT_UI, r.x + r.w - 10 - text_width(FONT_UI, it[i].shortcut), ty, it[i].shortcut,
                      i == menu_hover && enabled ? fg : t->text_dim);
    }
}

/* Original arrow cursor: X = outline, o = fill. */
static const char *const cursor_shape[] = {
    "X", "XX", "XoX", "XooX", "XoooX", "XooooX", "XoooooX", "XooooooX", "XoooooooX",
    "XooooooooX", "XoooooooooX", "XooooooXXXX", "XoooXooX", "XooXXooX", "XoX XooX",
    "XX   XooX", "X    XooX", "      XooX", "       XX",
};
#define CURSOR_H 19

static void paint_cursor(struct surface *s, int32_t cx, int32_t cy)
{
    for (int y = 0; y < CURSOR_H; y++) {
        const char *row = cursor_shape[y];
        for (int x = 0; row[x]; x++) {
            if (row[x] == ' ')
                continue;
            int32_t px = cx + x, py = cy + y;
            if (!rect_contains(s->clip, px, py))
                continue;
            s->px[(size_t)py * (size_t)s->stride + (size_t)px] =
                row[x] == 'X' ? RGB(0x10, 0x10, 0x14) : RGB(0xFF, 0xFF, 0xFF);
        }
        draw_pixel_blend(s, cx + (int32_t)strlen(row), cy + y + 1, RGB(0, 0, 0), 60);
    }
}

static void compose(struct surface *s, struct rect clip)
{
    struct rect r = rect_intersect(clip, rect_make(0, 0, wallpaper.w, wallpaper.h));
    for (int32_t y = r.y; y < r.y + r.h; y++)
        memcpy(s->px + (size_t)y * (size_t)s->stride + (size_t)r.x,
               wallpaper.px + (size_t)y * (size_t)wallpaper.stride + (size_t)r.x, (size_t)r.w * 4);
    struct window *focused = wm_focused();
    for (int i = 0; i < wm_count(); i++) {
        struct window *w = wm_at_z(i);
        if (!wm_visible(w)) /* 2.4: windows on other desktops are hidden */
            continue;
        if (!rect_overlaps(wm_damage_rect(w), clip))
            continue;
        wm_paint(s, w, w == focused);
    }
    paint_menubar(s);
    if (session_active())
        paint_dock(s); /* 1.3: no dock on the login screen */
    osk_paint(s);      /* OSK: above the windows, below menus */
    notify_paint(s); /* 2.4 */
    if (drag_snap) {
        draw_blend(s, snap_ghost, g_theme->accent, 40);
        draw_frame(s, snap_ghost, g_theme->accent);
    }
    if (resize_id) {
        draw_blend(s, resize_ghost, g_theme->accent, 28);
        draw_frame(s, resize_ghost, g_theme->accent);
        draw_frame(s, rect_inset(resize_ghost, 1), g_theme->accent);
    }
    paint_menu(s);
    ime_paint(s);  /* 1.6 */
    paint_dnd(s);
}

/* ---- actions -------------------------------------------------------------------- */

static bool program_name_ok(const char *p)
{
    if (!p[0])
        return false;
    for (const char *c = p; *c; c++)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '-' || *c == '_'))
            return false;
    return true;
}

static uint64_t launching[APP_COUNT]; /* spawn time, until the app connects */

/* 1.3: the session. The server stays root (it owns the display and input
 * devices); apps run as the logged-in user (through /system/bin/runas).
 * Until someone logs in only the login screen (as uid 65534) runs. */
static struct {
    bool active;
    uint32_t uid, gid;
    char name[32], home[64];
} session;
static void launch_app(int app, const char *arg);

static int spawn_as(uint32_t uid, uint32_t gid, const char *home, const char *program, const char *arg, pid_t *pid)
{
    /* 2.4: apps get the default signal actions back: init ignores SIGINT,
     * SIGTERM and SIGHUP and this server SIGCHLD and SIGPIPE, and ignored
     * signals survive exec (SIGTERM could not end an app, and with SIGCHLD
     * ignored an app's children were reaped before it could wait for them). */
    posix_spawnattr_t at;
    sigset_t def;
    posix_spawnattr_init(&at);
    sigemptyset(&def);
    sigaddset(&def, SIGINT);
    sigaddset(&def, SIGTERM);
    sigaddset(&def, SIGHUP);
    sigaddset(&def, SIGCHLD);
    sigaddset(&def, SIGPIPE);
    posix_spawnattr_setsigdefault(&at, &def);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGDEF);
    int r;
    if (uid == 0) {
        char path[64];
        snprintf(path, sizeof path, "/system/bin/%s", program);
        char *argv[3] = { (char *)program, arg && arg[0] ? (char *)arg : NULL, NULL };
        r = posix_spawn(pid, path, NULL, &at, argv, environ);
    } else {
        char u[16], g[16];
        snprintf(u, sizeof u, "%u", uid);
        snprintf(g, sizeof g, "%u", gid);
        char *argv[7] = { "runas", u, g, (char *)home, (char *)program, arg && arg[0] ? (char *)arg : NULL, NULL };
        r = posix_spawn(pid, "/system/bin/runas", NULL, &at, argv, environ);
    }
    posix_spawnattr_destroy(&at);
    return r;
}

static bool session_active(void) { return session.active; }

static void show_login(void)
{
    pid_t pid;
    int r = spawn_as(65534, 65534, "/", "login", NULL, &pid);
    TEST_EVENT("LAUNCH program=login arg= result=%d pid=%d", r, r == 0 ? (int)pid : -1);
}

static int launch(const char *program, const char *arg)
{
    if (!program_name_ok(program))
        return -1;
    if (!session.active) {
        TEST_EVENT("LAUNCH program=%s arg=%s result=refused pid=-1 reason=no-session", program, arg ? arg : "");
        return -1;
    }
    /* Apps are single-instance: a running one gets the request instead.
     * 2.4: the Apps menu's APP_OTHER apps are matched by client name. */
    int app = app_from_name(program);
    const char *cname = NULL;
    for (size_t i = 0; i < ARRAY_LEN(app_list); i++)
        if (app_list[i].client && !strcmp(app_list[i].program, program))
            cname = app_list[i].client;
    if (app != APP_OTHER || cname) {
        for (int i = 0; i < MAX_CLIENTS; i++)
            if (clients[i].alive && (cname ? clients[i].app == APP_OTHER && !strcmp(clients[i].name, cname)
                                           : clients[i].app == app)) {
                struct m_launch m;
                memset(&m, 0, sizeof m);
                str_copy(m.program, program, sizeof m.program);
                if (arg)
                    str_copy(m.arg, arg, sizeof m.arg);
                send_to(&clients[i], S_OPEN, 0, &m, sizeof m);
                TEST_EVENT("LAUNCH program=%s arg=%s result=running pid=%d", program, arg ? arg : "", clients[i].pid);
                return clients[i].pid;
            }
        if (!cname && launching[app] && gui_now_ms() - launching[app] < 3000)
            return 0; /* already starting */
        if (!cname)
            launching[app] = gui_now_ms();
    }
    pid_t pid;
    int r = spawn_as(session.uid, session.gid, session.home, program, arg, &pid);
    TEST_EVENT("LAUNCH program=%s arg=%s result=%d pid=%d", program, arg ? arg : "", r, r == 0 ? (int)pid : -1);
    return r == 0 ? (int)pid : -1;
}

/* 2.3: the desktop is up, which ends an update's trial boot (the kernel
 * counts the boots that never get here, core/bootcount.c). Remembers a
 * rollback the user has not been told about yet. */
static bool update_notice;

static void boot_reached_desktop(void)
{
    int fd = open("/dev/bootstate", O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return;
    if (write(fd, "ok", 2) < 0 && errno != ENOSYS)
        fprintf(stderr, "display: /dev/bootstate: %s\n", strerror(errno));
    close(fd);
    char t[1024];
    fd = open("/dev/bootstate", O_RDONLY | O_CLOEXEC);
    long n = fd >= 0 ? read(fd, t, sizeof t - 1) : -1;
    if (fd >= 0)
        close(fd);
    t[n > 0 ? n : 0] = 0;
    update_notice = strstr(t, "\nnotice=1\n") != NULL;
}

static void start_session(const struct aurora_account *a, const char *method)
{
    session.active = true;
    session.uid = a->uid;
    session.gid = a->gid;
    str_copy(session.name, a->name, sizeof session.name);
    str_copy(session.home, a->home[0] ? a->home : "/home", sizeof session.home);
    setenv("HOME", session.home, 1);
    setenv("USER", session.name, 1);
    i18n_init("display"); /* 2.4: the user's language (~/.locale) for the menus */
    layout_menubar();
    printf("display: session of %s (uid %u) started (%s)\n", session.name, session.uid, method);
    fflush(stdout);
    TEST_EVENT("SESSION user=%s uid=%u home=%s method=%s", session.name, session.uid, session.home, method);
    compositor_damage_all(); /* the dock appears */
    osk_session(true, !strcmp(method, "autologin")); /* OSK: above the dock now */
    launch("indexd", NULL); /* 2.4: the search index of this session (user/bin/indexd.c) */
    launch("crashreport", NULL); /* 2.4: crash reports (apps/crashreport) */
    launch_app(APP_WELCOME, NULL);
    if (update_notice) { /* 2.3: tell the user about the automatic rollback, once */
        launch_app(APP_SETTINGS, "update");
        int fd = open("/dev/bootstate", O_WRONLY | O_CLOEXEC);
        if (fd >= 0) {
            if (write(fd, "ack", 3) < 0)
                fprintf(stderr, "display: /dev/bootstate ack: %s\n", strerror(errno));
            close(fd);
        }
        update_notice = false;
        TEST_EVENT("UPDATE_NOTICE shown=1");
    }
}

/* 2.4: Settings > Language writes ~/.locale; the menus follow within a second. */
static void locale_poll(void)
{
    static int64_t seen_mtime = -1;
    static off_t seen_size = -1;
    char path[96];
    snprintf(path, sizeof path, "%s/.locale", session.home);
    struct stat st;
    int64_t mt = stat(path, &st) == 0 ? (int64_t)st.st_mtime : 0;
    off_t sz = mt ? st.st_size : 0;
    if (mt == seen_mtime && sz == seen_size)
        return;
    seen_mtime = mt;
    seen_size = sz;
    const char *before = i18n_name();
    i18n_init("display");
    if (strcmp(before, i18n_name())) {
        layout_menubar();
        compositor_damage_all();
        TEST_EVENT("LOCALE name=%s", i18n_name());
    }
}

static void end_session(void)
{
    if (!session.active)
        return;
    char note[96];
    snprintf(note, sizeof note, "logout user=%s uid=%u", session.name, session.uid);
    aurora_audit(note);
    /* Every process of the session's user goes (a user session); a root
     * session closes its apps. Pids reported by clients are only trusted
     * when the kernel's process list shows them owned by the session. */
    static struct aurora_procs procs;
    if (aurora_proclist(&procs) == 0) {
        for (uint32_t i = 0; i < procs.n; i++) {
            int pid = procs.p[i].pid;
            if (procs.p[i].state != 1 || procs.p[i].uid != session.uid || pid <= 1 || pid == (int)getpid())
                continue;
            bool client = false;
            for (int k = 0; k < MAX_CLIENTS && !client; k++)
                client = clients[k].alive && clients[k].pid == pid;
            if (session.uid != 0 || client)
                kill(pid, SIGKILL);
        }
    }
    TEST_EVENT("SESSION_END user=%s uid=%u", session.name, session.uid);
    memset(&session, 0, sizeof session);
    compositor_damage_all();
    osk_session(false, false);
    setenv("HOME", "/home", 1);
    setenv("USER", "root", 1);
    i18n_set("en");
    show_login();
}

/* C_LOGIN from the login screen: create the first account if asked (only
 * while no account can log in), then check the password with the kernel. */
static void handle_login(struct client *c, struct m_login *m)
{
    struct m_login_result res;
    memset(&res, 0, sizeof res);
    m->user[sizeof m->user - 1] = 0;
    m->password[sizeof m->password - 1] = 0;
    if (session.active) {
        res.err = EBUSY;
        str_copy(res.message, "A session is already running.", sizeof res.message);
    } else if (m->create) {
        int pol = aurora_account_policy();
        struct aurora_account_req req;
        memset(&req, 0, sizeof req);
        str_copy(req.name, m->user, sizeof req.name);
        str_copy(req.password, m->password, sizeof req.password);
        req.flags = AURORA_ACCT_ADMIN;
        if (pol < 0 || (pol & AURORA_POLICY_HAVE_USERS)) {
            res.err = EPERM;
            str_copy(res.message, "An account exists already. Log in with it.", sizeof res.message);
        } else if (aurora_account_add(&req) < 0) {
            res.err = errno;
            str_copy(res.message, errno == EINVAL ? "Use lower-case letters and digits for the name." : strerror(errno),
                     sizeof res.message);
        }
        memset(&req, 0, sizeof req);
    }
    struct aurora_account a;
    if (!res.err) {
        if (aurora_auth(AURORA_AUTH_LOGIN, m->user, m->password, &a) == 0) {
            res.ok = 1;
        } else {
            res.err = errno;
            str_copy(res.message,
                     errno == EAGAIN ? "Too many attempts. Wait a few seconds and try again."
                                     : "The user name or password is wrong.",
                     sizeof res.message);
        }
    }
    memset(m->password, 0, sizeof m->password);
    TEST_EVENT("LOGIN user=%s ok=%d err=%d", m->user, res.ok, res.err);
    send_to(c, S_LOGIN_RESULT, 0, &res, sizeof res);
    if (res.ok)
        start_session(&a, m->create ? "first-account" : "password");
}

static void launch_app(int app, const char *arg)
{
    if (app >= 0 && app < APP_OTHER)
        launch(app_programs[app], arg);
}

static void set_theme(int mode) /* 1.6: enum theme_mode */
{
    theme_set_mode(mode);
    aurora_items[3].label = g_theme->dark ? "Light Appearance" : "Dark Appearance";
    wallpaper_generate(&wallpaper);
    compositor_damage_all();
    struct m_theme m = { g_theme->mode };
    broadcast(S_THEME, &m, sizeof m);
    save_settings();
    TEST_EVENT("THEME %s", theme_mode_name(g_theme->mode));
}

static void run_action(int act)
{
    struct window *f = wm_focused();
    switch (act) {
    case ACT_ABOUT: launch("settings", "about"); break;
    case ACT_SETTINGS: launch_app(APP_SETTINGS, NULL); break;
    case ACT_WELCOME: launch_app(APP_WELCOME, NULL); break;
    case ACT_THEME: set_theme(g_theme->dark ? THEME_LIGHT : THEME_DARK); break;
    case ACT_REBOOT: aurora_power(1); break;
    case ACT_POWEROFF: aurora_power(2); break;
    case ACT_SLEEP: TEST_EVENT("MENU_SLEEP"); aurora_power(3); break;
    case ACT_LOGOUT: end_session(); break;
    case ACT_OSK: osk_toggle(); break;
    case ACT_MINIMIZE: if (f) wm_minimize(f); break;
    case ACT_CLOSE: if (f) wm_request_close(f); break;
    case ACT_CYCLE: wm_cycle(); break;
    case ACT_SNAP_LEFT: if (f) wm_snap(f, SNAP_LEFT); break;
    case ACT_SNAP_RIGHT: if (f) wm_snap(f, SNAP_RIGHT); break;
    case ACT_TILE: wm_tile(); break;
    case ACT_NEXT_DESK: wm_switch_desk((wm_desk() + 1) % DESKS); break;
    case ACT_MOVE_NEXT_DESK: if (f) wm_move_to_desk(f, (wm_desk() + 1) % DESKS); break;
    case ACT_NOTIFY: notify_toggle(); break;
    default:
        if (act >= ACT_APP0 && act < ACT_APP0 + (int)ARRAY_LEN(app_list))
            launch(app_list[act - ACT_APP0].program, NULL);
        break;
    }
}

static void close_menu(void)
{
    if (!menu_open)
        return;
    compositor_damage(rect_inset(menu_rect, -14));
    compositor_damage(rect_make(0, 0, scr_w, MENUBAR_H));
    menu_open = MENU_NONE;
    menu_hover = -1;
}

static void open_menu(int which)
{
    close_menu();
    menu_open = which;
    menu_hover = -1;
    layout_menu();
    compositor_damage(rect_inset(menu_rect, -14));
    compositor_damage(rect_make(0, 0, scr_w, MENUBAR_H));
    TEST_EVENT("MENU open=%s x=%d y=%d w=%d h=%d", which == MENU_AURORA ? "aurora" : which == MENU_APPS ? "apps" : "app",
               menu_rect.x,
               menu_rect.y, menu_rect.w, menu_rect.h);
}

/* ---- resolution -------------------------------------------------------------------- */

static void publish_screen(void)
{
    for (int i = 0; i < noutputs; i++)
        TEST_EVENT("OUTPUT index=%d x=%d y=%d w=%d h=%d driver=%s", i, outputs[i].x, outputs[i].y, outputs[i].w,
                   outputs[i].h, out_driver == 1 ? "virtio-gpu" : "fb");
    TEST_EVENT("SCREEN w=%d h=%d", scr_w, scr_h);
    for (int i = 0; i < 4; i++) {
        struct rect r = dock_item_rect(i);
        TEST_EVENT("DOCK_ITEM app=%s x=%d y=%d w=%d h=%d", app_names[i], r.x, r.y, r.w, r.h);
    }
    TEST_EVENT("MENUBAR aurora_x=%d app_x=%d", mb_aurora_rect.x + mb_aurora_rect.w / 2, mb_app_rect.x + 10);
    TEST_EVENT("MENUBAR_OSK x=%d y=%d", mb_osk_rect.x + mb_osk_rect.w / 2, mb_osk_rect.y + mb_osk_rect.h / 2);
    TEST_EVENT("MENUBAR_24 bell_x=%d desk_x=%d desk_step=14 apps_x=%d y=%d", mb_bell_rect.x + mb_bell_rect.w / 2,
               mb_desk_rect.x + 7, mb_apps_rect.x + mb_apps_rect.w / 2, MENUBAR_H / 2);
}

static bool set_mode(int32_t w, int32_t h)
{
    struct aurora_display_mode m = { (uint32_t)w, (uint32_t)h };
    if (ioctl(disp_fd, AURORA_DISP_SET_MODE, &m) != 0) {
        TEST_EVENT("MODE_FAIL w=%d h=%d errno=%d", w, h, errno);
        return false;
    }
    struct aurora_display_info info;
    ioctl(disp_fd, AURORA_DISP_INFO, &info);
    scr_w = (int32_t)info.width;
    scr_h = (int32_t)info.height;
    generation = info.generation;
    read_outputs();
    free(wallpaper.px);
    if (!surface_alloc(&wallpaper, scr_w, scr_h) || !compositor_resize(scr_w, scr_h)) {
        fprintf(stderr, "display: out of memory for %dx%d\n", scr_w, scr_h);
        exit(1);
    }
    wallpaper_generate(&wallpaper);
    cur_x = MIN(cur_x, scr_w - 1);
    cur_y = MIN(cur_y, scr_h - 1);
    close_menu();
    layout_menubar();
    osk_layout(); /* OSK: before the work area is used */
    wm_screen_changed();
    struct rect wa = wm_work_area();
    struct m_screen sm = { scr_w, scr_h, { wa.x, wa.y, wa.w, wa.h }, generation };
    broadcast(S_SCREEN, &sm, sizeof sm);
    broadcast_settings();
    publish_screen();
    compositor_damage_all();
    return true;
}

/* ---- input routing ------------------------------------------------------------------- */

static int control_at(struct window *w, int32_t x, int32_t y)
{
    int32_t cy = w->frame.y + CTRL_Y;
    const int32_t xs[3] = { CTRL_CLOSE_X, CTRL_MIN_X, CTRL_MAX_X };
    for (int i = 0; i < 3; i++) {
        int32_t dx = x - (w->frame.x + xs[i]), dy = y - cy;
        if (dx * dx + dy * dy <= (CTRL_R + 3) * (CTRL_R + 3))
            return i + 1;
    }
    return 0;
}

static void send_mouse(struct window *w, uint8_t kind, uint8_t clicks, int8_t wheel)
{
    if (!w)
        return;
    struct rect c = wm_content_rect(w);
    struct m_mouse m = { cur_x - c.x, cur_y - c.y, kind, buttons, clicks, wheel };
    send_to(w->c, S_MOUSE, w->cid, &m, sizeof m);
}

static void handle_press(void)
{
    TEST_EVENT("CLICK x=%d y=%d", cur_x, cur_y);
    if (notify_press(cur_x, cur_y)) /* 2.4: the open notification centre */
        return;
    if (menu_open) {
        if (rect_contains(menu_rect, cur_x, cur_y))
            return;
        bool on_title = rect_contains(mb_aurora_rect, cur_x, cur_y) || rect_contains(mb_app_rect, cur_x, cur_y) ||
                        rect_contains(mb_apps_rect, cur_x, cur_y);
        close_menu();
        if (!on_title)
            return;
    }
    if (cur_y < MENUBAR_H) {
        if (rect_contains(mb_aurora_rect, cur_x, cur_y))
            open_menu(MENU_AURORA);
        else if (rect_contains(mb_app_rect, cur_x, cur_y))
            open_menu(MENU_APP);
        else if (rect_contains(mb_apps_rect, cur_x, cur_y))
            open_menu(MENU_APPS);
        else if (rect_contains(mb_osk_rect, cur_x, cur_y))
            osk_toggle();
        else if (session_active() && rect_contains(mb_bell_rect, cur_x, cur_y))
            notify_toggle();
        else if (session_active() && rect_contains(mb_desk_rect, cur_x, cur_y))
            wm_switch_desk((cur_x - mb_desk_rect.x) / 14);
        return;
    }
    if (osk_press(cur_x, cur_y)) /* OSK: never focuses or raises anything */
        return;
    for (int i = 0; i < 4; i++) {
        if (rect_contains(dock_item_rect(i), cur_x, cur_y)) {
            dock_press = i;
            compositor_damage(dock_rect());
            return;
        }
    }
    struct window *w = wm_top_at(cur_x, cur_y);
    if (!w)
        return;
    wm_focus(w);
    if (w->state == WIN_NORMAL && (w->flags & WINF_RESIZABLE) && cur_x >= w->frame.x + w->frame.w - WM_GRIP &&
        cur_y >= w->frame.y + w->frame.h - WM_GRIP) {
        resize_id = w->id;
        resize_ghost = w->frame;
        return;
    }
    if (cur_y < w->frame.y + TITLE_H) {
        int c = control_at(w, cur_x, cur_y);
        if (c) {
            ctrl_press_id = w->id;
            ctrl_press_which = c;
            return;
        }
        drag_id = w->id;
        drag_off_x = cur_x - w->frame.x;
        drag_off_y = cur_y - w->frame.y;
        return;
    }
    uint64_t now = gui_now_ms();
    uint8_t clicks = 1;
    int32_t dx = cur_x - last_click_x, dy = cur_y - last_click_y;
    if (last_click_win == w->id && now - last_click_ms < 450 && dx * dx + dy * dy <= 25)
        clicks = 2;
    last_click_ms = clicks == 2 ? 0 : now;
    last_click_x = cur_x;
    last_click_y = cur_y;
    last_click_win = w->id;
    capture_id = w->id;
    send_mouse(w, MK_DOWN, clicks, 0);
}

/* ---- 1.6: drag and drop ---------------------------------------------------------------- */

static struct rect dnd_rect(void)
{
    if (!dnd.active)
        return rect_make(0, 0, 0, 0);
    int32_t w = text_width(FONT_UI, dnd.label) + 34;
    return rect_make(cur_x + 14, cur_y + 18, w, 24);
}

static void paint_dnd(struct surface *s)
{
    struct rect r = dnd_rect();
    dnd.drawn = r;
    if (!r.w)
        return;
    const struct theme *t = g_theme;
    draw_shadow(s, r, 6, 8, 60);
    draw_round_rect(s, r, 6, t->accent, 230, 0xF);
    draw_round_rect(s, rect_make(r.x + 8, r.y + 5, 12, 14), 2, RGB(0xFF, 0xFF, 0xFF), 255, 0xF);
    draw_round_frame(s, rect_make(r.x + 8, r.y + 5, 12, 14), 2, RGB(0x60, 0x60, 0x70), 255);
    text_draw(s, FONT_UI, r.x + 26, r.y + (r.h - text_height(FONT_UI)) / 2, dnd.label, t->accent_text);
}

static void dnd_moved(void)
{
    compositor_damage(rect_inset(dnd.drawn, -10));
    compositor_damage(rect_inset(dnd_rect(), -10));
}

static void dnd_start(struct client *c, const struct m_drag *m, const uint8_t *data)
{
    struct window *src = wm_get(capture_id);
    if (!src || src->c != c || !(buttons & 1) || dnd.active)
        return; /* only the app holding the pointer can start a drag */
    char *copy = malloc(m->len + 1);
    if (!copy)
        return;
    memcpy(copy, data, m->len);
    copy[m->len] = 0;
    dnd.active = true;
    dnd.src = c;
    memcpy(dnd.mime, m->mime, sizeof dnd.mime);
    dnd.mime[sizeof dnd.mime - 1] = 0;
    memcpy(dnd.label, m->label, sizeof dnd.label);
    dnd.label[sizeof dnd.label - 1] = 0;
    dnd.data = copy;
    dnd.len = m->len;
    /* The source loses the pointer: it sees the button go up. */
    send_mouse(src, MK_UP, 1, 0);
    capture_id = 0;
    TEST_EVENT("DRAG_START from=%s mime=%s len=%u label=%s", c->name, dnd.mime, dnd.len, dnd.label);
    dnd_moved();
}

static void dnd_finish(bool cancel)
{
    if (!dnd.active)
        return;
    struct window *w = cancel ? NULL : wm_top_at(cur_x, cur_y);
    bool dropped = false;
    if (w && cur_y >= w->frame.y + TITLE_H && !rect_contains(dock_rect(), cur_x, cur_y) && !osk_contains(cur_x, cur_y)) {
        static uint8_t buf[sizeof(struct m_drop) + DRAG_MAX];
        struct m_drop d;
        memset(&d, 0, sizeof d);
        struct rect c = wm_content_rect(w);
        d.x = cur_x - c.x;
        d.y = cur_y - c.y;
        memcpy(d.mime, dnd.mime, sizeof d.mime);
        d.len = MIN(dnd.len, (uint32_t)DRAG_MAX);
        memcpy(buf, &d, sizeof d);
        memcpy(buf + sizeof d, dnd.data, d.len);
        send_to(w->c, S_DROP, w->cid, buf, sizeof d + d.len);
        wm_focus(w);
        dropped = true;
        TEST_EVENT("DROP to=%s win=%u x=%d y=%d mime=%s len=%u", app_names[w->app], w->id, d.x, d.y, d.mime, d.len);
    } else {
        TEST_EVENT("DROP to=none");
    }
    struct m_drag_end e = { dropped ? 1 : 0, { 0 } };
    send_to(dnd.src, S_DRAG_END, 0, &e, sizeof e);
    compositor_damage(rect_inset(dnd.drawn, -10));
    free(dnd.data);
    memset(&dnd, 0, sizeof dnd);
}

static void handle_release(void)
{
    if (dnd.active) {
        dnd_finish(false);
        return;
    }
    if (osk_captured()) {
        osk_release(cur_x, cur_y);
        return;
    }
    if (menu_open && rect_contains(menu_rect, cur_x, cur_y)) {
        int count;
        struct menu_item *it = menu_items(&count);
        for (int i = 0; i < count; i++) {
            if (it[i].label && rect_contains(menu_item_rect(i), cur_x, cur_y)) {
                int act = it[i].action;
                bool enabled = menu_open != MENU_APP || wm_focused();
                close_menu();
                if (enabled)
                    run_action(act);
                return;
            }
        }
        return;
    }
    if (dock_press >= 0) {
        int i = dock_press;
        dock_press = -1;
        compositor_damage(dock_rect());
        if (rect_contains(dock_item_rect(i), cur_x, cur_y)) {
            struct window *w = wm_find_app(i);
            TEST_EVENT("DOCK_CLICK app=%s", app_names[i]);
            if (w)
                wm_focus(w);
            else
                launch_app(i, NULL);
        }
        return;
    }
    if (ctrl_press_id) {
        struct window *w = wm_get(ctrl_press_id);
        int which = ctrl_press_which;
        ctrl_press_id = 0;
        if (w && control_at(w, cur_x, cur_y) == which) {
            if (which == 1)
                wm_request_close(w);
            else if (which == 2)
                wm_minimize(w);
            else
                wm_toggle_maximize(w);
        }
        return;
    }
    if (resize_id) {
        struct window *w = wm_get(resize_id);
        resize_id = 0;
        compositor_damage(rect_inset(resize_ghost, -2));
        if (w)
            wm_resize(w, resize_ghost.w, resize_ghost.h);
        return;
    }
    if (drag_id) {
        struct window *w = wm_get(drag_id);
        drag_id = 0;
        int how = drag_snap;
        if (drag_snap) {
            compositor_damage(rect_inset(snap_ghost, -2));
            drag_snap = 0;
        }
        if (w && how == 3)
            wm_toggle_maximize(w);
        else if (w && how)
            wm_snap(w, how);
        else if (w)
            wm_report(w);
        return;
    }
    if (capture_id) {
        struct window *w = wm_get(capture_id);
        capture_id = 0;
        send_mouse(w, MK_UP, 1, 0);
    }
}

static void handle_motion(void)
{
    if (dnd.active) {
        dnd_moved();
        return;
    }
    if (osk_captured())
        return; /* OSK: a key is held down */
    if (resize_id) {
        struct window *w = wm_get(resize_id);
        if (!w) {
            resize_id = 0;
            return;
        }
        struct rect wa = wm_work_area();
        struct rect g = resize_ghost;
        compositor_damage(rect_inset(g, -2));
        int32_t minw = MAX(w->min_w, WM_MIN_W), minh = MAX(w->min_h + TITLE_H, WM_MIN_H);
        int32_t maxw = w->max_w > 0 ? w->max_w : wa.w, maxh = w->max_h > 0 ? w->max_h + TITLE_H : wa.h;
        g.w = CLAMP(cur_x - w->frame.x + 1, minw, MIN(maxw, wa.w));
        g.h = CLAMP(cur_y - w->frame.y + 1, minh, MAX(minh, MIN(maxh, wa.y + wa.h - w->frame.y)));
        resize_ghost = g;
        compositor_damage(rect_inset(g, -2));
        return;
    }
    if (drag_id) {
        struct window *w = wm_get(drag_id);
        if (w)
            wm_move(w, cur_x - drag_off_x, cur_y - drag_off_y);
        else
            drag_id = 0;
        /* 2.4: the pointer at the left or right edge snaps to that half, at
         * the top maximizes; a ghost shows where the window will go. */
        int how = !w ? 0 : cur_x <= 0 ? SNAP_LEFT : cur_x >= scr_w - 1 ? SNAP_RIGHT : cur_y <= 2 ? 3 : 0;
        if (how && !(w->flags & WINF_RESIZABLE))
            how = 0;
        if (how != drag_snap) {
            if (drag_snap)
                compositor_damage(rect_inset(snap_ghost, -2));
            drag_snap = how;
            if (how) {
                struct rect wa = wm_work_area();
                snap_ghost = how == 3 ? rect_make(wa.x + 6, wa.y + 4, wa.w - 12, wa.h - 4) : wm_snap_target(how);
                compositor_damage(rect_inset(snap_ghost, -2));
                TEST_EVENT("SNAP_PREVIEW how=%d", how);
            }
        }
        return;
    }
    if (capture_id) {
        struct window *w = wm_get(capture_id);
        if (w)
            send_mouse(w, MK_MOVE, 0, 0);
        else
            capture_id = 0;
        return;
    }
    if (menu_open) {
        int hv = -1, count;
        struct menu_item *it = menu_items(&count);
        for (int i = 0; i < count; i++)
            if (it[i].label && rect_contains(menu_item_rect(i), cur_x, cur_y))
                hv = i;
        if (hv != menu_hover) {
            menu_hover = hv;
            compositor_damage(menu_rect);
        }
    }
    int dh = -1;
    for (int i = 0; i < 4; i++)
        if (rect_contains(dock_item_rect(i), cur_x, cur_y))
            dh = i;
    if (dh != dock_hover) {
        if (dock_hover >= 0)
            compositor_damage(rect_inset(tooltip_rect(dock_hover), -2));
        if (dh >= 0)
            compositor_damage(rect_inset(tooltip_rect(dh), -2));
        dock_hover = dh;
    }
    struct window *w = (menu_open || cur_y < MENUBAR_H) ? NULL : wm_top_at(cur_x, cur_y);
    if (w && (rect_contains(dock_rect(), cur_x, cur_y) || osk_contains(cur_x, cur_y)))
        w = NULL;
    struct window *ctl = (w && cur_y < w->frame.y + TITLE_H && cur_x < w->frame.x + 76) ? w : NULL;
    wm_set_hover_controls(ctl);
    uint32_t hid = w && cur_y >= w->frame.y + TITLE_H ? w->id : 0;
    if (hid != hover_win_id) {
        struct window *old = wm_get(hover_win_id);
        if (old)
            send_mouse(old, MK_LEAVE, 0, 0);
        hover_win_id = hid;
    }
    if (hid)
        send_mouse(w, MK_MOVE, 0, 0);
}

static void handle_mouse(const struct aurora_input_event *e)
{
    int32_t nx = CLAMP(cur_x + e->dx, 0, scr_w - 1);
    int32_t ny = CLAMP(cur_y + e->dy, 0, scr_h - 1);
    if (nx != cur_x || ny != cur_y) {
        cur_x = nx;
        cur_y = ny;
        compositor_move_cursor(cur_x, cur_y);
        handle_motion();
    }
    uint8_t old = buttons;
    buttons = e->buttons;
    if ((buttons & 1) && !(old & 1))
        handle_press();
    else if (!(buttons & 1) && (old & 1))
        handle_release();
    if (e->wheel) {
        struct window *w =
            (menu_open || cur_y < MENUBAR_H || osk_contains(cur_x, cur_y)) ? NULL : wm_top_at(cur_x, cur_y);
        TEST_EVENT("WHEEL delta=%d win=%u", e->wheel, w ? w->id : 0);
        if (w && cur_y >= w->frame.y + TITLE_H)
            send_mouse(w, MK_WHEEL, 0, e->wheel);
    }
}

static void menu_key_hover(int dir)
{
    int count;
    struct menu_item *it = menu_items(&count);
    int h = menu_hover;
    for (int k = 0; k < count; k++) {
        h = (h + dir + count) % count;
        if (h < 0)
            h = 0;
        if (it[h].label)
            break;
    }
    menu_hover = h;
    compositor_damage(menu_rect);
    TEST_EVENT("MENU_HOVER item=%s", it[h].label ? it[h].label : "");
    if (it[h].label)
        a11y_announce(A11Y_EV_MENU, NULL, _(it[h].label));
}

/* 1.6: the menu bar from the keyboard: F10 opens the Aurora menu,
 * Left/Right switch menus, Up/Down move, Enter runs, Escape closes. */
static bool menu_keys(const struct key_event *e)
{
    if (e->key == KEY_F10 && !menu_open) {
        open_menu(MENU_AURORA);
        menu_hover = -1;
        menu_key_hover(1);
        return true;
    }
    if (!menu_open)
        return false;
    switch (e->key) {
    case KEY_ESC: case KEY_F10: close_menu(); return true;
    case KEY_DOWN: menu_key_hover(1); return true;
    case KEY_UP: menu_key_hover(-1); return true;
    case KEY_LEFT: case KEY_RIGHT: /* 2.4: three menus, in menu-bar order */
        open_menu((menu_open - 1 + (e->key == KEY_RIGHT ? 1 : 2)) % 3 + 1);
        menu_hover = -1;
        menu_key_hover(1);
        return true;
    case KEY_ENTER: {
        int count;
        struct menu_item *it = menu_items(&count);
        bool enabled = menu_open != MENU_APP || wm_focused();
        int act = menu_hover >= 0 && menu_hover < count && it[menu_hover].label ? it[menu_hover].action : ACT_NONE;
        close_menu();
        if (enabled)
            run_action(act);
        return true;
    }
    default:
        return true; /* the open menu has the keyboard */
    }
}

static bool ctrl_alt_keys(const struct key_event *e)
{
    /* 1.6: Ctrl+Alt+Up maximizes / restores the focused window. */
    if ((e->mods & (MOD_CTRL | MOD_ALT)) != (MOD_CTRL | MOD_ALT))
        return false;
    if (keymap_altgr_down())
        return false; /* AltGr characters, not shortcuts */
    struct window *f = wm_focused();
    if (e->key == KEY_UP && f) {
        wm_toggle_maximize(f);
        return true;
    }
    /* 2.4: virtual desktops, snapping, tiling, notifications, search */
    if (e->key == KEY_CHAR && e->ascii >= '1' && e->ascii < '1' + DESKS) {
        if (e->mods & MOD_SHIFT)
            wm_move_to_desk(f, e->ascii - '1');
        else
            wm_switch_desk(e->ascii - '1');
        return true;
    }
    if (e->key == KEY_CHAR && (e->ascii | 0x20) == 't') {
        wm_tile();
        return true;
    }
    if (e->key == KEY_CHAR && (e->ascii | 0x20) == 'n') {
        notify_toggle();
        return true;
    }
    if (e->key == KEY_CHAR && e->ascii == ' ') {
        launch("search", NULL);
        return true;
    }
    if (e->key == KEY_CHAR && (e->ascii | 0x20) == 's') { /* 2.4: the screen reader on or off */
        bool running = false;
        for (int i = 0; i < MAX_CLIENTS; i++)
            running |= clients[i].alive && clients[i].a11y_watch;
        if (running)
            a11y_announce(A11Y_EV_QUIT, NULL, NULL);
        else
            launch("reader", NULL);
        TEST_EVENT("SCREEN_READER toggle running=%d", running);
        return true;
    }
    if (e->key == KEY_DOWN && f) {
        if (f->snap)
            wm_unsnap(f);
        else if (f->state == WIN_MAXIMIZED)
            wm_toggle_maximize(f);
        return true;
    }
    if ((e->key == KEY_LEFT || e->key == KEY_RIGHT) && f && noutputs <= 1) {
        wm_snap(f, e->key == KEY_LEFT ? SNAP_LEFT : SNAP_RIGHT);
        return true;
    }
    /* Ctrl+Alt+Left/Right: the focused window to the previous/next output. */
    if ((e->key == KEY_LEFT || e->key == KEY_RIGHT) && f && noutputs > 1) {
        int cur = desktop_output_at(f->frame.x + f->frame.w / 2, f->frame.y + TITLE_H / 2);
        if (cur < 0)
            cur = 0;
        int next = (cur + (e->key == KEY_RIGHT ? 1 : noutputs - 1)) % noutputs;
        struct rect o = next == 0 ? wm_work_area() : outputs[next];
        if (f->state == WIN_MAXIMIZED)
            wm_toggle_maximize(f);
        wm_move(f, o.x + (o.w - f->frame.w) / 2, o.y + MAX(0, (o.h - f->frame.h) / 3));
        wm_report(f);
        TEST_EVENT("WIN_OUTPUT id=%u app=%s output=%d", f->id, app_names[f->app], next);
        return true;
    }
    return false;
}

static bool handle_shortcut(const struct key_event *e)
{
    if (ctrl_alt_keys(e))
        return true;
    if (menu_keys(e))
        return true;
    if (notify_key(e)) /* 2.4 */
        return true;
    /* Alt+Tab cycles windows (Alt+Shift+Tab too, in the same order). */
    if (e->key == KEY_TAB && (e->mods & MOD_ALT) && !(e->mods & MOD_CTRL)) {
        wm_cycle();
        TEST_EVENT("ALT_TAB");
        return true;
    }
    if (!(e->mods & MOD_CTRL) || (e->mods & MOD_ALT))
        return false;
    struct window *f = wm_focused();
    if (e->key == KEY_TAB) {
        wm_cycle();
        return true;
    }
    if (e->key != KEY_CHAR)
        return false;
    if (e->ascii == '5') { /* 1.6: Images */
        launch_app(APP_VIEWER, NULL);
        return true;
    }
    switch (e->ascii) {
    case 'w': case 'W':
        if (f)
            wm_request_close(f);
        return true;
    case 'm': case 'M':
        if (f)
            wm_minimize(f);
        return true;
    case '1': launch_app(APP_TERMINAL, NULL); return true;
    case '2': launch_app(APP_FILES, NULL); return true;
    case '3': launch_app(APP_NOTES, NULL); return true;
    case '4': launch_app(APP_SETTINGS, NULL); return true;
    default: return false;
    }
}

/* 1.6: committed input-method text: S_TEXT events of at most 15 bytes,
 * split at code point boundaries. */
void ime_deliver(const char *utf8)
{
    struct window *f = wm_focused();
    if (!f)
        return;
    size_t n = strlen(utf8);
    for (size_t i = 0; i < n;) {
        size_t k = i;
        while (k < n && k - i < 15) {
            size_t nx = utf8_next(utf8, n, k);
            if (nx - i > 15)
                break;
            k = nx;
        }
        if (k == i)
            break;
        struct m_text t;
        memset(&t, 0, sizeof t);
        memcpy(t.utf8, utf8 + i, k - i);
        send_to(f->c, S_TEXT, f->cid, &t, sizeof t);
        i = k;
    }
}

static void deliver_key(const struct key_out *o, bool repeat)
{
    const struct key_event *e = &o->key;
    if (e->pressed && !repeat) {
        TEST_EVENT("KEY key=%u ascii=%u mods=%u", e->key, e->ascii, e->mods);
        if (handle_shortcut(e))
            return;
    }
    if (ime_key(o)) /* 1.6: the input method took it */
        return;
    struct window *f = wm_focused();
    if (!f)
        return;
    struct m_key k = { e->key, 0, e->ascii, e->mods, e->pressed, repeat };
    send_to(f->c, S_KEY, f->cid, &k, sizeof k);
    if (e->pressed && !keymap_is_modifier(e->key))
        a11y_announce(A11Y_EV_KEY, f, NULL); /* 2.4: the reader looks at the window's focus again */
    if (o->text[0] && e->pressed) {
        struct m_text t;
        memset(&t, 0, sizeof t);
        str_copy(t.utf8, o->text, sizeof t.utf8);
        send_to(f->c, S_TEXT, f->cid, &t, sizeof t);
    }
}

static bool key_is_down(uint16_t sc)
{
    for (int i = 0; i < 8; i++)
        if (keys_down[i] == sc)
            return true;
    return false;
}

static void set_key_down(uint16_t sc, bool on)
{
    for (int i = 0; i < 8; i++) {
        if (on && !keys_down[i]) {
            keys_down[i] = sc;
            return;
        }
        if (!on && keys_down[i] == sc)
            keys_down[i] = 0;
    }
}

static void handle_key(const struct aurora_input_event *e)
{
    bool pressed = (e->flags & AURORA_INPUT_PRESSED) != 0;
    if (pressed && key_is_down(e->code))
        return; /* hardware typematic: the server repeats keys itself */
    set_key_down(e->code, pressed);
    struct key_out o;
    if (!keymap_feed(e->code, pressed, &o))
        return;
    if (o.key.key == KEY_CAPSLOCK && pressed)
        ioctl(input_fd, AURORA_INPUT_SET_LEDS, (unsigned long)(keymap_caps() ? 4 : 0));
    if (keymap_is_modifier(o.key.key))
        osk_keys_changed(); /* OSK: Shift, AltGr and Caps Lock change the labels */
    if (pressed && !keymap_is_modifier(o.key.key) && repeat_rate) {
        repeat_sc = e->code;
        repeat_next = gui_now_ms() + repeat_delay;
    } else if (!pressed && e->code == repeat_sc) {
        repeat_sc = 0;
    }
    deliver_key(&o, false);
}

static void key_repeat(uint64_t now)
{
    if (!repeat_sc || now < repeat_next)
        return;
    repeat_next = now + 1000 / MAX(repeat_rate, 1u);
    struct key_out o;
    if (keymap_feed(repeat_sc, true, &o)) {
        o.key.mods = keymap_mods();
        deliver_key(&o, true);
    }
}

/* ---- OSK: the server side of the on-screen keyboard ---------------------------------- */

/* The OSK's keys take the same path as a physical keyboard's. */
void osk_inject(uint16_t scancode, bool pressed)
{
    struct aurora_input_event e;
    memset(&e, 0, sizeof e);
    e.type = AURORA_INPUT_KEY;
    e.flags = pressed ? AURORA_INPUT_PRESSED : 0;
    e.code = scancode;
    e.time_ms = (uint32_t)gui_now_ms();
    handle_key(&e);
}

/* The work area grew or shrank: windows are refitted into it (the OSK
 * never covers one), apps learn the new area, the menu its label. */
void osk_visibility_changed(void)
{
    aurora_items[AURORA_ITEM_OSK].label = osk_visible() ? "Hide On-Screen Keyboard" : "Show On-Screen Keyboard";
    if (menu_open)
        close_menu();
    wm_screen_changed();
    struct rect wa = wm_work_area();
    struct m_screen sm = { scr_w, scr_h, { wa.x, wa.y, wa.w, wa.h }, generation };
    broadcast(S_SCREEN, &sm, sizeof sm);
    broadcast_settings();
    compositor_damage_all();
}

/* After an OSK key press: a window dragged under the keyboard comes back
 * into the work area, so the field being typed in stays visible. */
void osk_after_key(void)
{
    struct window *f = wm_focused();
    if (f && rect_overlaps(f->frame, osk_rect()))
        wm_fit(f);
}

/* ---- messages from apps --------------------------------------------------------------- */

/* ---- 1.6: accessibility queries ------------------------------------------------------- */

static void a11y_done(void)
{
    if (!a11yq.req)
        return;
    struct m_a11y_tree end;
    memset(&end, 0, sizeof end);
    end.serial = a11yq.serial;
    end.count = 0xFFFFFFFFu;
    send_to(a11yq.req, S_A11Y_TREE, 0, &end, sizeof end);
    TEST_EVENT("A11Y_DONE serial=%u missing=%d", a11yq.serial, a11yq.outstanding);
    memset(&a11yq, 0, sizeof a11yq);
}

static void a11y_query(struct client *c, const struct m_a11y_query *q)
{
    if (a11yq.req)
        a11y_done(); /* one query at a time */
    a11yq.req = c;
    a11yq.serial = q->serial;
    a11yq.outstanding = 0;
    a11yq.deadline = gui_now_ms() + 2000;
    struct window *only = q->window == 0xFFFFFFFFu ? wm_focused() : q->window ? wm_get(q->window) : NULL;
    for (int i = wm_count() - 1; i >= 0; i--) {
        struct window *w = wm_at_z(i);
        if (!w->mapped || w->c == c || (q->window && w != only))
            continue;
        struct m_a11y_query fwd = { w->id, q->serial };
        send_to(w->c, S_A11Y_QUERY, w->cid, &fwd, sizeof fwd);
        a11yq.outstanding++;
    }
    if (!a11yq.outstanding)
        a11y_done();
}

static void a11y_reply(struct client *c, struct window *w, uint8_t *p, size_t len)
{
    struct m_a11y_tree t;
    memcpy(&t, p, sizeof t);
    if (!a11yq.req || t.serial != a11yq.serial || !w)
        return;
    t.window = w->id;
    memcpy(p, &t, sizeof t);
    send_to(a11yq.req, S_A11Y_TREE, 0, p, len);
    TEST_EVENT("A11Y_TREE app=%s win=%u nodes=%u", c->name, w->id, t.count);
    if (--a11yq.outstanding <= 0)
        a11y_done();
}

static void handle_message(struct client *c, uint8_t *buf, long n, int *fds, unsigned nfds)
{
    if (n < (long)sizeof(struct msg_hdr)) {
        for (unsigned i = 0; i < nfds; i++)
            close(fds[i]);
        return;
    }
    struct msg_hdr h;
    memcpy(&h, buf, sizeof h);
    if (PROTO_VERSION_MAJOR(h.version) != PROTO_MAJOR) {
        /* 1.0b: another major version (0 = a client from before 1.0) */
        for (unsigned i = 0; i < nfds; i++)
            close(fds[i]);
        struct m_name e;
        memset(&e, 0, sizeof e);
        str_copy(e.name, "version", sizeof e.name);
        send_to(c, S_ERROR, 0, &e, sizeof e);
        TEST_EVENT("PROTO_DROP side=server app=%s type=%u version=%#x", c->name, h.type, h.version);
        return;
    }
    uint8_t *p = buf + sizeof h;
    size_t len = (size_t)n - sizeof h;
    struct window *w = h.win ? wm_lookup(c, h.win) : NULL;
#define NEED(T) if (len < sizeof(T)) break
    switch (h.type) {
    case C_HELLO: {
        NEED(struct m_hello);
        struct m_hello m;
        memcpy(&m, p, sizeof m);
        m.name[sizeof m.name - 1] = 0;
        c->app = m.app >= 0 && m.app < APP_COUNT ? m.app : APP_OTHER;
        launching[c->app] = 0;
        str_copy(c->name, m.name, sizeof c->name);
        c->pid = m.pid;
        struct rect wa = wm_work_area();
        struct m_welcome wel = { PROTO_VERSION, scr_w, scr_h, { wa.x, wa.y, wa.w, wa.h }, g_theme->mode, { 0 } };
        send_to(c, S_WELCOME, 0, &wel, sizeof wel);
        TEST_EVENT("CLIENT app=%s pid=%d", c->name, c->pid);
        break;
    }
    case C_CREATE: {
        NEED(struct m_create);
        struct m_create m;
        memcpy(&m, p, sizeof m);
        m.title[sizeof m.title - 1] = 0;
        if (!wm_create(c, h.win, &m)) {
            struct m_name e = { "create" };
            send_to(c, S_ERROR, h.win, &e, sizeof e);
        }
        break;
    }
    case C_DESTROY:
        if (w)
            wm_destroy(w);
        break;
    case C_ATTACH: {
        if (len < sizeof(struct m_attach) || nfds < 1 || !w)
            break;
        struct m_attach m;
        memcpy(&m, p, sizeof m);
        wm_attach(w, m.buffer, fds[0], &m);
        fds[0] = -1;
        break;
    }
    case C_COMMIT: {
        NEED(struct m_commit);
        if (!w)
            break;
        struct m_commit m;
        memcpy(&m, p, sizeof m);
        wm_commit(w, &m);
        break;
    }
    case C_SET_TITLE: {
        NEED(struct m_title);
        if (!w)
            break;
        struct m_title m;
        memcpy(&m, p, sizeof m);
        m.title[sizeof m.title - 1] = 0;
        wm_set_title(w, m.title);
        break;
    }
    case C_WINDOW_OP: {
        NEED(struct m_op);
        if (!w)
            break;
        struct m_op m;
        memcpy(&m, p, sizeof m);
        if (m.op == OP_MINIMIZE)
            wm_minimize(w);
        else if (m.op == OP_MAXIMIZE)
            wm_toggle_maximize(w);
        else if (m.op == OP_FOCUS || m.op == OP_RESTORE)
            wm_focus(w);
        break;
    }
    case C_SET_CLIPBOARD: {
        NEED(struct m_clip);
        struct m_clip m;
        memcpy(&m, p, sizeof m);
        if (m.len > len - sizeof m || m.len > CLIP_MAX)
            break;
        char *d = malloc(m.len + 1);
        if (!d)
            break;
        memcpy(d, p + sizeof m, m.len);
        d[m.len] = 0;
        free(clip_data);
        clip_data = d;
        clip_len = m.len;
        memcpy(clip_mime, m.mime, sizeof clip_mime);
        clip_mime[sizeof clip_mime - 1] = 0;
        TEST_EVENT("CLIP_SET len=%u crc=%08x from=%s", clip_len, crc32_update(0, clip_data, clip_len), c->name);
        break;
    }
    case C_GET_CLIPBOARD: {
        static uint8_t out[sizeof(struct m_clip) + CLIP_MAX];
        struct m_clip m;
        memset(&m, 0, sizeof m);
        memcpy(m.mime, clip_mime, sizeof m.mime);
        m.len = clip_data ? clip_len : 0;
        memcpy(out, &m, sizeof m);
        if (m.len)
            memcpy(out + sizeof m, clip_data, m.len);
        send_to(c, S_CLIPBOARD, h.win, out, sizeof m + m.len);
        TEST_EVENT("CLIP_GET len=%u to=%s", m.len, c->name);
        break;
    }
    case C_LAUNCH: {
        NEED(struct m_launch);
        struct m_launch m;
        memcpy(&m, p, sizeof m);
        m.program[sizeof m.program - 1] = 0;
        m.arg[sizeof m.arg - 1] = 0;
        launch(m.program, m.arg);
        break;
    }
    case C_SET_THEME: {
        NEED(struct m_theme);
        if (p[0] != g_theme->mode)
            set_theme(p[0] <= THEME_CONTRAST ? p[0] : THEME_LIGHT);
        break;
    }
    case C_SET_MODE: {
        NEED(struct m_size);
        struct m_size m;
        memcpy(&m, p, sizeof m);
        if (m.w != scr_w || m.h != scr_h)
            set_mode(m.w, m.h);
        break;
    }
    case C_SET_KEYMAP: {
        NEED(struct m_name);
        struct m_name m;
        memcpy(&m, p, sizeof m);
        m.name[sizeof m.name - 1] = 0;
        if (keymap_load(m.name)) {
            save_settings();
            broadcast_settings();
        }
        break;
    }
    case C_SET_REPEAT: {
        NEED(struct m_repeat);
        struct m_repeat m;
        memcpy(&m, p, sizeof m);
        repeat_delay = CLAMP(m.delay_ms, 150u, 2000u);
        repeat_rate = MIN(m.rate_hz, 60u);
        TEST_EVENT("REPEAT delay=%u rate=%u", repeat_delay, repeat_rate);
        save_settings();
        broadcast_settings();
        break;
    }
    case C_GET_SETTINGS: {
        struct settings_payload s;
        fill_settings(&s);
        send_to(c, S_SETTINGS, 0, &s, sizeof s);
        break;
    }
    case C_TEXT_CURSOR: { /* 1.6 */
        NEED(struct m_rect);
        if (!w)
            break;
        struct m_rect m;
        memcpy(&m, p, sizeof m);
        w->caret = rect_make(m.x, m.y, MAX(m.w, 1), CLAMP(m.h, 1, 200));
        w->has_caret = true;
        if (w == wm_focused())
            ime_caret_for(w);
        break;
    }
    case C_DRAG_START: {
        NEED(struct m_drag);
        struct m_drag m;
        memcpy(&m, p, sizeof m);
        if (m.len > len - sizeof m || m.len > DRAG_MAX)
            break;
        dnd_start(c, &m, p + sizeof m);
        break;
    }
    case C_SET_IME: {
        NEED(struct m_name);
        struct m_name m;
        memcpy(&m, p, sizeof m);
        m.name[sizeof m.name - 1] = 0;
        if (ime_select(m.name)) {
            if (strcmp(m.name, "direct") && !ime_on())
                ime_toggle(); /* choosing an engine turns it on */
            save_settings();
            broadcast_settings();
            compositor_damage(rect_make(0, 0, scr_w, MENUBAR_H));
        }
        break;
    }
    case C_A11Y_QUERY: {
        NEED(struct m_a11y_query);
        struct m_a11y_query q;
        memcpy(&q, p, sizeof q);
        a11y_query(c, &q);
        break;
    }
    case C_A11Y_TREE: {
        NEED(struct m_a11y_tree);
        a11y_reply(c, w, p, len);
        break;
    }
    case C_LOGIN: {
        NEED(struct m_login);
        struct m_login m;
        memcpy(&m, p, sizeof m);
        memset(p, 0, sizeof m);
        handle_login(c, &m);
        break;
    }
    case C_SET_OSK: { /* OSK: 0..2 preference (remembered), 3 show, 4 hide */
        NEED(struct m_op);
        struct m_op m;
        memcpy(&m, p, sizeof m);
        TEST_EVENT("OSK_REQUEST op=%u from=%s", m.op, c->name);
        if (m.op <= OSK_OFF) {
            osk_set_mode((int)m.op);
            save_settings();
            broadcast_settings();
        } else if (m.op == 3 || m.op == 4) {
            osk_show(m.op == 3);
        }
        break;
    }
    case C_A11Y_WATCH: { /* 2.4 */
        NEED(struct m_op);
        struct m_op m;
        memcpy(&m, p, sizeof m);
        c->a11y_watch = m.op != 0;
        TEST_EVENT("A11Y_WATCH app=%s on=%d", c->name, c->a11y_watch);
        break;
    }
    case C_NOTIFY: { /* 2.4 */
        NEED(struct m_notify);
        struct m_notify m;
        memcpy(&m, p, sizeof m);
        m.app[sizeof m.app - 1] = 0;
        m.title[sizeof m.title - 1] = 0;
        m.body[sizeof m.body - 1] = 0;
        if (session_active())
            notify_post(m.app[0] ? m.app : c->name, m.title, m.body);
        break;
    }
    case C_POWER: {
        NEED(struct m_op);
        struct m_op m;
        memcpy(&m, p, sizeof m);
        if (m.op == 1 || m.op == 2 || m.op == 3) /* 3: suspend (1.4) */
            aurora_power((int)m.op);
        break;
    }
    default:
        break;
    }
#undef NEED
    for (unsigned i = 0; i < nfds; i++)
        if (fds[i] >= 0)
            close(fds[i]);
}

static void accept_clients(void)
{
    for (;;) {
        int fd = aurora_accept(listen_fd, O_CLOEXEC | O_NONBLOCK);
        if (fd < 0)
            return;
        struct client *c = NULL;
        for (int i = 0; i < MAX_CLIENTS && !c; i++)
            if (!clients[i].alive && clients[i].fd < 0)
                c = &clients[i];
        if (!c) {
            close(fd);
            continue;
        }
        memset(c, 0, sizeof *c);
        c->fd = fd;
        c->alive = true;
        c->app = APP_OTHER;
    }
}

static void read_client(struct client *c)
{
    static uint8_t buf[PROTO_MAX_MSG];
    for (int k = 0; k < 64 && c->alive; k++) {
        int fds[AURORA_MSG_FDS];
        unsigned nfds = AURORA_MSG_FDS;
        long n = proto_recv(c->fd, buf, sizeof buf, fds, &nfds, true);
        if (n == 0) {
            c->alive = false;
            return;
        }
        if (n < 0) {
            if (errno != EAGAIN)
                c->alive = false;
            return;
        }
        handle_message(c, buf, n, fds, nfds);
    }
}

static void read_input(void)
{
    struct aurora_input_event ev[64];
    for (;;) {
        ssize_t n = read(input_fd, ev, sizeof ev);
        if (n <= 0)
            break;
        bool moved = false;
        for (size_t i = 0; i < (size_t)n / sizeof ev[0]; i++) {
            if (ev[i].type == AURORA_INPUT_KEY) {
                osk_keyboard_seen(); /* OSK: a physical keyboard exists */
                handle_key(&ev[i]);
            } else if (ev[i].type == AURORA_INPUT_MOUSE) {
                int32_t ox = cur_x, oy = cur_y;
                handle_mouse(&ev[i]);
                moved |= ox != cur_x || oy != cur_y;
            }
        }
        if (moved)
            TEST_EVENT("CURSOR x=%d y=%d", cur_x, cur_y);
    }
}

/* ---- main ---------------------------------------------------------------------------------- */

#ifdef AURORA_TEST
/* 1.8 profiler acceptance (test builds only). /home/prof_load makes the
 * server recompose the whole screen every frame (a compositor workload);
 * /home/prof_hot also runs this deliberately hot function after every
 * frame, for twice as long as the frame took plus 4 ms, so a correct
 * profile must name it as the display server's hottest function. Checked
 * once a second. */
static int prof_mode;

static uint64_t mono_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

__attribute__((noinline)) uint64_t compositor_planted_hotspot(uint64_t us)
{
    uint64_t end = mono_us() + us;
    volatile uint64_t x = 0x9E3779B97F4A7C15ull;
    for (;;) {
        for (int i = 0; i < 65536; i++)
            x = x * 6364136223846793005ull + 1442695040888963407ull;
        if (mono_us() >= end)
            return x;
    }
}

static void prof_frame(void)
{
    uint64_t t0 = mono_us();
    compositor_frame();
    uint64_t dt = mono_us() - t0;
    if (prof_mode == 2)
        compositor_planted_hotspot(2 * dt + 4000);
}
#endif

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    signal(SIGCHLD, SIG_IGN); /* apps are reaped by the kernel */
    signal(SIGPIPE, SIG_IGN);
    for (int i = 0; i < MAX_CLIENTS; i++)
        clients[i].fd = -1;
    disp_fd = open("/dev/display", O_RDWR | O_CLOEXEC);
    input_fd = open("/dev/input", O_RDWR | O_CLOEXEC | O_NONBLOCK);
    if (disp_fd < 0 || input_fd < 0) {
        fprintf(stderr, "display: cannot open %s: %s\n", disp_fd < 0 ? "/dev/display" : "/dev/input",
                strerror(errno));
        return 1;
    }
    listen_fd = aurora_local_listen(DISPLAY_SOCKET, 16, O_CLOEXEC | O_NONBLOCK);
    if (listen_fd < 0) {
        fprintf(stderr, "display: cannot listen on %s: %s\n", DISPLAY_SOCKET, strerror(errno));
        return 1;
    }
    bool fonts = text_init();
    ime_init();
    load_settings();
    aurora_items[3].label = g_theme->dark ? "Light Appearance" : "Dark Appearance";
    struct aurora_display_info info;
    if (ioctl(disp_fd, AURORA_DISP_INFO, &info) != 0)
        return 1;
    scr_w = (int32_t)info.width;
    scr_h = (int32_t)info.height;
    generation = info.generation;
    read_outputs();
    if (!surface_alloc(&wallpaper, scr_w, scr_h) || !compositor_init(disp_fd, scr_w, scr_h, compose, paint_cursor)) {
        fprintf(stderr, "display: cannot allocate %dx%d buffers\n", scr_w, scr_h);
        return 1;
    }
    wallpaper_generate(&wallpaper);
    cur_x = desktop_primary().w / 2;
    cur_y = desktop_primary().h / 2;
    compositor_move_cursor(cur_x, cur_y);
    power_fd = open("/dev/power", O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    power_refresh();
    layout_menubar();
    /* OSK: shown at once if no physical keyboard has sent a key since boot
     * (the kernel counts them, so a restarted server knows too). */
    long seen = ioctl(input_fd, AURORA_INPUT_KEYS_SEEN, 0);
    osk_init(seen > 0);
    aurora_items[AURORA_ITEM_OSK].label = osk_visible() ? "Hide On-Screen Keyboard" : "Show On-Screen Keyboard";
    publish_screen();
    TEST_EVENT("CURSOR x=%d y=%d", cur_x, cur_y);
    TEST_EVENT("FONTS truetype=%d", fonts ? 1 : 0);
    compositor_frame();
    printf("AURORA_DESKTOP_READY %dx%d\n", scr_w, scr_h);
    fflush(stdout);
    TEST_EVENT("DISPLAY_READY w=%d h=%d pid=%d", scr_w, scr_h, (int)getpid());
    boot_reached_desktop();
    report_mem("startup");
    int pol = aurora_account_policy();
    if (pol >= 0 && (pol & AURORA_POLICY_AUTOLOGIN)) {
        /* Test builds only (the kernel decides): a root session, as before 1.3. */
        struct aurora_account root;
        memset(&root, 0, sizeof root);
        str_copy(root.name, "root", sizeof root.name);
        str_copy(root.home, "/home", sizeof root.home);
        start_session(&root, "autologin");
    } else {
        show_login();
    }

    uint64_t last_frame = 0;
    struct rect old_app = mb_app_rect;
    perf_init();
    for (;;) {
        struct pollfd pfd[4 + MAX_CLIENTS]; /* listen, input, power, clients, 2.1's btd */
        struct client *who[4 + MAX_CLIENTS];
        int n = 0;
        pfd[n].fd = listen_fd;
        pfd[n].events = POLLIN;
        who[n++] = NULL;
        pfd[n].fd = input_fd;
        pfd[n].events = POLLIN;
        who[n++] = NULL;
        pfd[n].fd = power_fd; /* -1 is ignored by poll */
        pfd[n].events = POLLIN;
        who[n++] = NULL;
        for (int i = 0; i < MAX_CLIENTS; i++)
            if (clients[i].alive) {
                pfd[n].fd = clients[i].fd;
                pfd[n].events = POLLIN;
                who[n++] = &clients[i];
            }
        int bt_slot = -1;
        if (btstatus_fd() >= 0) {
            bt_slot = n;
            pfd[n].fd = btstatus_fd();
            pfd[n].events = POLLIN;
            who[n++] = NULL;
        }
        uint64_t now = gui_now_ms();
        int timeout = (int)(1000 - now % 1000);
        if (compositor_pending() || perf_busy())
            timeout = (int)MAX(0, (int64_t)16 - (int64_t)(now - last_frame));
        if (repeat_sc)
            timeout = (int)MIN((int64_t)timeout, MAX(0, (int64_t)repeat_next - (int64_t)now));
#ifdef AURORA_TEST
        if (prof_mode)
            timeout = (int)MIN((int64_t)timeout, MAX(0, (int64_t)16 - (int64_t)(now - last_frame)));
#endif
        poll(pfd, (nfds_t)n, timeout);
        if (pfd[0].revents)
            accept_clients();
        if (pfd[1].revents)
            read_input();
        if (pfd[2].revents && power_fd >= 0)
            power_events();
        for (int i = 3; i < n; i++)
            if (i != bt_slot && pfd[i].revents && who[i]->alive)
                read_client(who[i]);
        bool bt_changed = bt_slot >= 0 && pfd[bt_slot].revents && btstatus_poll(gui_now_ms(), true);
        for (int i = 0; i < MAX_CLIENTS; i++)
            if (!clients[i].alive && clients[i].fd >= 0)
                drop_client(&clients[i]);
        now = gui_now_ms();
        key_repeat(now);
        notify_tick(now);
        if (a11yq.req && now > a11yq.deadline)
            a11y_done(); /* an app did not answer in time */
        if (now / 1000 != last_second) {
            last_second = now / 1000;
            compositor_damage(mb_clock_rect);
#ifdef AURORA_TEST
            int mode = access("/home/prof_hot", F_OK) == 0 ? 2 : access("/home/prof_load", F_OK) == 0 ? 1 : 0;
            if (mode != prof_mode)
                TEST_EVENT("PROF_MODE %d", mode);
            prof_mode = mode;
#endif
            bt_changed |= btstatus_poll(now, false);
            if (session_active())
                locale_poll(); /* 2.4 */
        }
        if (bt_changed) { /* the item's width changes: redraw the right side */
            struct rect old = mb_bt_rect;
            layout_menubar();
            compositor_damage(rect_make(MIN(old.x, mb_bt_rect.x), 0, scr_w - MIN(old.x, mb_bt_rect.x), MENUBAR_H));
        }
#ifdef AURORA_TEST
        if (prof_mode) {
            compositor_damage_all();
            if (now - last_frame >= 16) {
                prof_frame();
                last_frame = now;
            }
        }
#endif
        layout_menubar();
        if (old_app.w != mb_app_rect.w) {
            compositor_damage(rect_make(0, 0, scr_w, MENUBAR_H));
            old_app = mb_app_rect;
        }
        perf_poll(now);
        if (perf_busy() && now - last_frame >= 16)
            compositor_damage_all(); /* 1.0g full-screen frame run */
        if (compositor_pending() && now - last_frame >= 16) {
            uint64_t t0 = perf_tsc();
            uint64_t px = compositor_frame();
            perf_frame(perf_tsc() - t0, px);
            last_frame = now;
        }
    }
}
