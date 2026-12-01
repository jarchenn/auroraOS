/* System Monitor (2.4): CPU load per processor, memory, and the process
 * list, refreshed every second (SYS_CPUINFO, SYS_SYSINFO, SYS_PROCLIST).
 * Keyboard: Up/Down/PgUp/PgDn select a process, S changes the sort
 * order (CPU time, memory, PID), Delete asks the selected process to end
 * (SIGTERM; the kernel only allows the user's own processes, or root),
 * P pauses the refresh. */
#include "desktop/desktop.h"
#include "gui/tk.h"
#include "gui/i18n.h"
#include "apps/app_util.h"
#include "lib.h"
#include <aurora.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HEAD_H 132
#define ROW_H 22
#define COLS_Y (HEAD_H + 4)

enum { SORT_CPU = 0, SORT_MEM, SORT_PID, NSORT };
static const char *const sort_names[NSORT] = { N_("CPU time"), N_("Memory"), N_("PID") };

static struct {
    uint32_t win_id;
    struct aurora_procs procs;
    struct aurora_cpus cpus, prev;
    struct aurora_sysinfo sys;
    int order[AURORA_MAX_PROCS];
    int sel_pid, top, sort;
    bool paused;
    int load[AURORA_MAX_CPUS]; /* percent busy since the last refresh */
    uint64_t last;
    char msg[96];
} M = { .sel_pid = -1 };

static int cmp_order(const void *a, const void *b)
{
    const typeof(M.procs.p[0]) *x = &M.procs.p[*(const int *)a], *y = &M.procs.p[*(const int *)b];
    if (M.sort == SORT_CPU && x->cpu_ms != y->cpu_ms)
        return x->cpu_ms < y->cpu_ms ? 1 : -1;
    if (M.sort == SORT_MEM && x->mem_kib != y->mem_kib)
        return x->mem_kib < y->mem_kib ? 1 : -1;
    return x->pid - y->pid;
}

static void refresh(void)
{
    M.prev = M.cpus;
    if (aurora_cpuinfo(&M.cpus) != 0 || aurora_proclist(&M.procs) != 0 || aurora_sysinfo(&M.sys) != 0)
        return;
    for (uint32_t i = 0; i < M.cpus.n && i < AURORA_MAX_CPUS; i++) {
        uint64_t dt = M.cpus.cpu[i].ticks - M.prev.cpu[i].ticks, di = M.cpus.cpu[i].idle_ticks - M.prev.cpu[i].idle_ticks;
        M.load[i] = dt && di <= dt ? (int)((dt - di) * 100 / dt) : 0;
    }
    uint32_t n = MIN(M.procs.n, (uint32_t)AURORA_MAX_PROCS);
    for (uint32_t i = 0; i < n; i++)
        M.order[i] = (int)i;
    qsort(M.order, n, sizeof M.order[0], cmp_order);
    TEST_EVENT("MONITOR procs=%u cpus=%u free_pages=%llu sort=%s", n, M.cpus.n, (unsigned long long)M.sys.free_pages,
               sort_names[M.sort]);
}

static int nprocs(void) { return (int)MIN(M.procs.n, (uint32_t)AURORA_MAX_PROCS); }

static int sel_index(void)
{
    for (int i = 0; i < nprocs(); i++)
        if (M.procs.p[M.order[i]].pid == M.sel_pid)
            return i;
    return -1;
}

static int rows(struct surface *s) { return (s->h - COLS_Y - 26 - 24) / ROW_H; }

static void bar(struct surface *s, struct rect r, int pct, uint32_t c)
{
    const struct theme *t = g_theme;
    draw_round_rect(s, r, 4, t->field_bg, 255, 0xF);
    draw_round_frame(s, r, 4, t->field_border, 255);
    int32_t w = (r.w - 4) * CLAMP(pct, 0, 100) / 100;
    if (w > 0)
        draw_round_rect(s, rect_make(r.x + 2, r.y + 2, w, r.h - 4), 3, c, 255, 0xF);
}

static void render(struct window *w, struct surface *s)
{
    (void)w;
    const struct theme *t = g_theme;
    draw_fill(s, rect_make(0, 0, s->w, s->h), t->win_bg);
    /* processors */
    text_draw(s, FONT_UI_BOLD, 16, 12, _("Processors"), t->text);
    int ncpu = (int)MIN(M.cpus.n, 8u);
    int32_t bw = (s->w - 32 - (ncpu - 1) * 8) / MAX(ncpu, 1);
    for (int i = 0; i < ncpu; i++) {
        struct rect r = rect_make(16 + i * (bw + 8), 32, bw, 16);
        bar(s, r, M.load[i], t->accent);
        char l[32];
        snprintf(l, sizeof l, "CPU %d  %d%%", i, M.load[i]);
        text_draw_fit(s, FONT_SMALL, r.x, r.y + 19, l, bw, t->text_dim);
    }
    /* memory */
    text_draw(s, FONT_UI_BOLD, 16, 72, _("Memory"), t->text);
    uint64_t total = M.sys.total_pages, used = total - M.sys.free_pages;
    struct rect mr = rect_make(16, 92, s->w - 32, 16);
    bar(s, mr, total ? (int)(used * 100 / total) : 0, RGB(0x34, 0xA8, 0x53));
    char mem[96], a[32], b[32];
    i18n_integer((long long)(used * 4), a, sizeof a);
    i18n_integer((long long)(total * 4), b, sizeof b);
    snprintf(mem, sizeof mem, _("%s of %s KiB used"), a, b);
    text_draw(s, FONT_SMALL, 16, 111, mem, t->text_dim);
    uint64_t up = M.sys.uptime_ms / 1000;
    char info[96];
    snprintf(info, sizeof info, _("%u processes, %u threads, up %u:%02u:%02u"), M.sys.procs, M.sys.threads,
             (unsigned)(up / 3600), (unsigned)(up / 60 % 60), (unsigned)(up % 60));
    text_draw(s, FONT_SMALL, s->w - 16 - text_width(FONT_SMALL, info), 111, info, t->text_dim);
    /* processes */
    static const int32_t cx[] = { 16, 70, 250, 310, 400, 490 };
    static const char *const cols[] = { N_("PID"), N_("Name"), N_("User"), N_("CPU ms"), N_("Memory KiB"), N_("Threads") };
    draw_fill(s, rect_make(0, COLS_Y, s->w, ROW_H), t->sidebar_bg);
    for (int i = 0; i < 6; i++)
        text_draw(s, FONT_UI_BOLD, cx[i], COLS_Y + 3, _(cols[i]), t->text);
    int nr = rows(s), si = sel_index();
    if (si >= 0 && si < M.top)
        M.top = si;
    if (si >= M.top + nr)
        M.top = si - nr + 1;
    for (int k = 0; k < nr && M.top + k < nprocs(); k++) {
        const typeof(M.procs.p[0]) *p = &M.procs.p[M.order[M.top + k]];
        int32_t y = COLS_Y + ROW_H * (k + 1);
        bool sel = p->pid == M.sel_pid;
        if (sel)
            draw_fill(s, rect_make(4, y, s->w - 8, ROW_H), t->accent);
        uint32_t fg = sel ? t->accent_text : t->text;
        char v[6][40];
        snprintf(v[0], sizeof v[0], "%d", p->pid);
        snprintf(v[1], sizeof v[1], "%s", p->name);
        snprintf(v[2], sizeof v[2], "%u", p->uid);
        i18n_integer((long long)p->cpu_ms, v[3], sizeof v[3]);
        i18n_integer((long long)p->mem_kib, v[4], sizeof v[4]);
        snprintf(v[5], sizeof v[5], "%u", p->nthreads);
        for (int i = 0; i < 6; i++)
            text_draw_fit(s, FONT_UI, cx[i], y + 3, v[i], (i < 5 ? cx[i + 1] : s->w) - cx[i] - 8, fg);
    }
    /* footer */
    int32_t fy = s->h - 24;
    draw_hline(s, 0, fy, s->w, t->separator);
    char foot[160];
    snprintf(foot, sizeof foot, _("Sorted by %s (S)  Delete: end process  P: %s"), _(sort_names[M.sort]),
             M.paused ? _("resume") : _("pause"));
    text_draw_fit(s, FONT_SMALL, 16, fy + 5, M.msg[0] ? M.msg : foot, s->w - 32, M.msg[0] ? t->danger : t->text_dim);
}

static void move_sel(struct window *w, int delta)
{
    int i = sel_index(), n = nprocs();
    if (!n)
        return;
    i = CLAMP(i < 0 ? 0 : i + delta, 0, n - 1);
    M.sel_pid = M.procs.p[M.order[i]].pid;
    M.msg[0] = 0;
    TEST_EVENT("MONITOR_SELECT pid=%d name=%s", M.sel_pid, M.procs.p[M.order[i]].name);
    wm_invalidate(w);
}

static void key(struct window *w, const struct key_event *e)
{
    int nr = rows(&w->content);
    switch (e->key) {
    case KEY_UP: move_sel(w, -1); return;
    case KEY_DOWN: move_sel(w, 1); return;
    case KEY_PGUP: move_sel(w, -nr); return;
    case KEY_PGDN: move_sel(w, nr); return;
    case KEY_HOME: move_sel(w, -nprocs()); return;
    case KEY_END: move_sel(w, nprocs()); return;
    case KEY_ESC: wm_request_close(w); return;
    case KEY_DELETE:
        if (M.sel_pid > 0) {
            int r = kill(M.sel_pid, SIGTERM);
            snprintf(M.msg, sizeof M.msg, r == 0 ? _("Asked process %d to end") : _("Cannot end process %d: %s"),
                     M.sel_pid, strerror(errno));
            TEST_EVENT("MONITOR_KILL pid=%d result=%d", M.sel_pid, r == 0 ? 0 : errno);
            refresh();
            wm_invalidate(w);
        }
        return;
    default: return;
    }
}

static void text(struct window *w, const char *utf8)
{
    if (!strcmp(utf8, "s") || !strcmp(utf8, "S")) {
        M.sort = (M.sort + 1) % NSORT;
        refresh();
    } else if (!strcmp(utf8, "p") || !strcmp(utf8, "P")) {
        M.paused = !M.paused;
        TEST_EVENT("MONITOR paused=%d", M.paused);
    } else {
        return;
    }
    wm_invalidate(w);
}

static void mouse(struct window *w, const struct win_mouse *m)
{
    if (m->kind == WM_MOUSE_WHEEL) {
        move_sel(w, -m->wheel);
        return;
    }
    if (m->kind != WM_MOUSE_DOWN || m->y < COLS_Y + ROW_H)
        return;
    int k = M.top + (m->y - COLS_Y - ROW_H) / ROW_H;
    if (k < nprocs()) {
        M.sel_pid = M.procs.p[M.order[k]].pid;
        wm_invalidate(w);
    }
}

static void tick(struct window *w, uint64_t now)
{
    if (M.paused || now - M.last < 1000)
        return;
    M.last = now;
    refresh();
    wm_invalidate(w);
}

static int a11y(struct window *w, struct a11y_node *out, int max)
{
    struct surface *s = &w->content;
    int n = 0, si = sel_index();
    char v[64];
    snprintf(v, sizeof v, "%d%%", M.load[0]);
    if (n < max)
        a11y_node_set(&out[n++], A11Y_LABEL, 1, rect_make(16, 32, s->w - 32, 16), _("Processors"), v, 0);
    if (n < max)
        a11y_node_set(&out[n++], A11Y_LIST, 1, rect_make(0, COLS_Y, s->w, s->h - COLS_Y - 24), _("Processes"),
                      si >= 0 ? M.procs.p[M.order[si]].name : "", A11Y_FOCUSED);
    for (int k = 0; k < rows(s) && M.top + k < nprocs() && n < max; k++) {
        const typeof(M.procs.p[0]) *p = &M.procs.p[M.order[M.top + k]];
        snprintf(v, sizeof v, "pid %d", p->pid);
        a11y_node_set(&out[n++], A11Y_LIST_ITEM, 2, rect_make(4, COLS_Y + ROW_H * (k + 1), s->w - 8, ROW_H), p->name, v,
                      p->pid == M.sel_pid ? A11Y_SELECTED : 0);
    }
    return n;
}

static void destroyed(struct window *w)
{
    (void)w;
    M.win_id = 0;
}

static void resized(struct window *w) { wm_invalidate(w); }

static const struct window_ops ops = { .render = render, .key = key, .text = text, .mouse = mouse, .tick = tick,
                                       .a11y = a11y, .destroyed = destroyed, .resized = resized };

static struct window *monitor_open(const char *arg)
{
    (void)arg;
    struct window *w = wm_get(M.win_id);
    if (!w) {
        w = wm_create_ex(APP_OTHER, _("System Monitor"), 600, 440, WINF_RESIZABLE, 520, 300, 0, 0, &ops, NULL);
        if (!w)
            return NULL;
        M.win_id = w->id;
        refresh();
    }
    wm_focus(w);
    return w;
}

int main(int argc, char **argv)
{
    i18n_init("monitor");
    return app_main(APP_OTHER, "Monitor", monitor_open, argc, argv);
}
