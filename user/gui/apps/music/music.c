/* Music (2.4): plays the WAV files in /system/share/music and ~/Music
 * (16-bit PCM, 48 kHz) through the mixer, by running `play` for the
 * current track; at its end the next one starts. Keyboard: Up/Down
 * select, Enter plays the selection, Space pauses and resumes (the
 * mixer's pause, as a headset's button), N next, B previous, X stop.
 * Files and Search open .wav files here. */
#include "desktop/desktop.h"
#include "gui/tk.h"
#include "gui/i18n.h"
#include "apps/app_util.h"
#include "fs/vfs.h"
#include "lib.h"
#include "../../../bin/wav.h"
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

#define MAX_TRACKS 64
#define BAR_H 92

static struct {
    uint32_t win_id;
    struct tk_panel panel;
    struct tk_widget *list;
    char paths[MAX_TRACKS][VFS_PATH_MAX + 1];
    char titles[MAX_TRACKS][64];
    uint32_t ms[MAX_TRACKS];
    int n;
    int playing;        /* index, -1 = stopped */
    pid_t child;
    bool paused;
    uint64_t started, paused_at, paused_total;
} P = { .playing = -1 };

static size_t f_read(void *ctx, void *buf, size_t n) { return fread(buf, 1, n, ctx); }
static int f_skip(void *ctx, uint64_t n) { return fseek(ctx, (long)n, SEEK_CUR) ? -1 : 0; }

/* Duration from the header; 0 if the file is not one `play` accepts. */
static uint32_t duration_ms(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    struct wav_info wi;
    int r = wav_parse_header(f_read, f_skip, f, &wi);
    fclose(f);
    if (r != WAV_OK || wi.format != 1 || wi.bits != 16 || wi.rate != 48000 || !wi.channels)
        return 0;
    return (uint32_t)((uint64_t)wi.data_len * 1000 / (48000u * wi.channels * 2));
}

static void add_dir(const char *dir)
{
    struct vfs_dirent d;
    for (uint32_t i = 0; vfs_readdir(dir, i, &d) == VFS_OK && P.n < MAX_TRACKS; i++) {
        size_t l = strlen(d.name);
        if (d.type != VFS_FILE || l < 5 || strcasecmp(d.name + l - 4, ".wav"))
            continue;
        snprintf(P.paths[P.n], sizeof P.paths[0], "%s/%s", dir, d.name);
        snprintf(P.titles[P.n], sizeof P.titles[0], "%.*s", (int)(l - 4), d.name);
        for (char *c = P.titles[P.n]; *c; c++)
            if (*c == '-' || *c == '_')
                *c = ' ';
        P.ms[P.n] = duration_ms(P.paths[P.n]);
        P.n++;
    }
}

static int find_or_add(const char *path)
{
    for (int i = 0; i < P.n; i++)
        if (!strcmp(P.paths[i], path))
            return i;
    if (P.n >= MAX_TRACKS)
        return -1;
    str_copy(P.paths[P.n], path, sizeof P.paths[0]);
    const char *b = strrchr(path, '/');
    str_copy(P.titles[P.n], b ? b + 1 : path, sizeof P.titles[0]);
    P.ms[P.n] = duration_ms(path);
    return P.n++;
}

static const char *item(void *ctx, int i, int *icon)
{
    (void)ctx;
    static char row[96];
    *icon = 2;
    snprintf(row, sizeof row, "%s%s   %u:%02u", i == P.playing ? "> " : "", P.titles[i], P.ms[i] / 60000,
             P.ms[i] / 1000 % 60);
    return row;
}

static void stop(void)
{
    if (P.child > 0) {
        kill(P.child, SIGTERM);
        waitpid(P.child, NULL, 0);
    }
    if (P.paused) {
        pid_t k;
        char *argv[] = { "play", "-k", "play", NULL };
        posix_spawn(&k, "/system/bin/play", NULL, NULL, argv, environ);
        waitpid(k, NULL, 0);
    }
    P.child = 0;
    P.paused = false;
    if (P.playing >= 0)
        TEST_EVENT("MUSIC stop index=%d", P.playing);
    P.playing = -1;
}

static void start(int i)
{
    stop();
    if (i < 0 || i >= P.n)
        return;
    char *argv[] = { "play", P.paths[i], NULL };
    if (posix_spawn(&P.child, "/system/bin/play", NULL, NULL, argv, environ) != 0) {
        P.child = 0;
        return;
    }
    P.playing = i;
    P.started = gui_now_ms();
    P.paused_total = 0;
    tk_list_select(P.list, i);
    TEST_EVENT("MUSIC play index=%d path=%s ms=%u pid=%d", i, P.paths[i], P.ms[i], (int)P.child);
}

static void toggle_pause(void)
{
    if (P.playing < 0) {
        start(P.list->selected >= 0 ? P.list->selected : 0);
        return;
    }
    pid_t k;
    char *argv[] = { "play", "-k", P.paused ? "play" : "pause", NULL };
    if (posix_spawn(&k, "/system/bin/play", NULL, NULL, argv, environ) == 0)
        waitpid(k, NULL, 0);
    P.paused = !P.paused;
    if (P.paused)
        P.paused_at = gui_now_ms();
    else
        P.paused_total += gui_now_ms() - P.paused_at;
    TEST_EVENT("MUSIC paused=%d", P.paused);
}

static uint64_t elapsed(void)
{
    if (P.playing < 0)
        return 0;
    uint64_t now = P.paused ? P.paused_at : gui_now_ms();
    return MIN(now - P.started - P.paused_total, (uint64_t)P.ms[P.playing]);
}

static void render(struct window *w, struct surface *s)
{
    (void)w;
    const struct theme *t = g_theme;
    draw_fill(s, rect_make(0, 0, s->w, s->h), t->win_bg);
    tk_render(&P.panel, s);
    int32_t y = s->h - BAR_H;
    draw_fill(s, rect_make(0, y, s->w, BAR_H), t->sidebar_bg);
    draw_hline(s, 0, y, s->w, t->separator);
    const char *title = P.playing >= 0 ? P.titles[P.playing] : _("Nothing playing");
    text_draw_fit(s, FONT_UI_BOLD, 16, y + 10, title, s->w - 140, t->text);
    if (P.paused)
        text_draw(s, FONT_UI, s->w - 16 - text_width(FONT_UI, _("Paused")), y + 10, _("Paused"), t->text_dim);
    uint32_t total = P.playing >= 0 ? P.ms[P.playing] : 0, el = (uint32_t)elapsed();
    struct rect bar = rect_make(16, y + 34, s->w - 32, 8);
    draw_round_rect(s, bar, 4, t->field_bg, 255, 0xF);
    draw_round_frame(s, bar, 4, t->field_border, 255);
    if (total)
        draw_round_rect(s, rect_make(bar.x, bar.y, (int32_t)((int64_t)bar.w * el / total), bar.h), 4, t->accent, 255, 0xF);
    char tm[48];
    snprintf(tm, sizeof tm, "%u:%02u / %u:%02u", el / 60000, el / 1000 % 60, total / 60000, total / 1000 % 60);
    text_draw(s, FONT_SMALL, 16, y + 48, tm, t->text_dim);
    text_draw_fit(s, FONT_SMALL, 16, y + 68, _("Enter: play  Space: pause  N: next  B: previous  X: stop"), s->w - 32,
                  t->text_dim);
}

static void key(struct window *w, const struct key_event *e)
{
    if (e->key == KEY_ENTER) {
        start(P.list->selected);
    } else if (e->key == KEY_ESC) {
        wm_request_close(w);
        return;
    } else if (!tk_key(&P.panel, e)) {
        return;
    }
    wm_invalidate(w);
}

static void text(struct window *w, const char *utf8)
{
    char c = (char)(utf8[1] ? 0 : utf8[0] | 0x20);
    if (c == ' ')
        toggle_pause();
    else if (c == 'n')
        start(P.playing >= 0 ? (P.playing + 1) % P.n : 0);
    else if (c == 'b')
        start(P.playing > 0 ? P.playing - 1 : 0);
    else if (c == 'x')
        stop();
    else
        return;
    wm_invalidate(w);
}

static void mouse(struct window *w, const struct win_mouse *m)
{
    if (tk_mouse(&P.panel, m))
        wm_invalidate(w);
}

static void activate(struct tk_widget *wd, void *ctx)
{
    (void)wd;
    (void)ctx;
    start(P.list->selected);
}

static void tick(struct window *w, uint64_t now)
{
    (void)now;
    if (P.child > 0) {
        int st;
        if (waitpid(P.child, &st, WNOHANG) == P.child) {
            int done = P.playing;
            P.child = 0;
            TEST_EVENT("MUSIC end index=%d status=%d", done, WIFEXITED(st) ? WEXITSTATUS(st) : -1);
            P.playing = -1;
            if (done + 1 < P.n)
                start(done + 1); /* the next track */
        }
    }
    tk_tick(&P.panel, now);
    if (P.playing >= 0 || P.child)
        wm_invalidate(w);
}

static void resized(struct window *w)
{
    P.list->r = rect_make(12, 12, w->content.w - 24, w->content.h - BAR_H - 24);
    wm_invalidate(w);
}

static int a11y(struct window *w, struct a11y_node *out, int max)
{
    int n = tk_a11y(&P.panel, out, max, 1);
    if (n < max) {
        char v[64];
        uint32_t el = (uint32_t)elapsed();
        snprintf(v, sizeof v, "%s %u:%02u", P.paused ? _("Paused") : "", el / 60000, el / 1000 % 60);
        a11y_node_set(&out[n++], A11Y_LABEL, 1, rect_make(0, w->content.h - BAR_H, w->content.w, BAR_H),
                      P.playing >= 0 ? P.titles[P.playing] : _("Nothing playing"), v, 0);
    }
    return n;
}

static bool close_request(struct window *w)
{
    (void)w;
    stop();
    return true;
}

static const struct window_ops ops = { .render = render, .key = key, .text = text, .mouse = mouse, .tick = tick,
                                       .resized = resized, .a11y = a11y, .close_request = close_request };

static struct window *music_open(const char *arg)
{
    struct window *w = wm_get(P.win_id);
    if (!w) {
        w = wm_create_ex(APP_OTHER, _("Music"), 460, 380, WINF_RESIZABLE, 320, 240, 0, 0, &ops, NULL);
        if (!w)
            return NULL;
        P.win_id = w->id;
        add_dir("/system/share/music");
        char mine[VFS_PATH_MAX + 1];
        snprintf(mine, sizeof mine, "%s/Music", app_home());
        add_dir(mine);
        tk_init(&P.panel, w);
        P.list = tk_add(&P.panel, TK_LIST, rect_make(12, 12, 436, 380 - BAR_H - 24), NULL);
        P.list->on_activate = activate;
        tk_list_set(P.list, P.n, item, NULL);
        tk_list_select(P.list, P.n ? 0 : -1);
        tk_focus(&P.panel, P.list);
        TEST_EVENT("MUSIC tracks=%d", P.n);
    }
    if (arg && arg[0]) {
        int i = find_or_add(arg);
        tk_list_set(P.list, P.n, item, NULL);
        start(i);
    }
    wm_focus(w);
    return w;
}

int main(int argc, char **argv)
{
    i18n_init("music");
    return app_main(APP_OTHER, "Music", music_open, argc, argv);
}
