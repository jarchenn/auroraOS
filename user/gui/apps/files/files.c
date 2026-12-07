/* Files: browses the real VFS. Re-reads the directory whenever the VFS
 * generation counter changes, so edits from Terminal/Notes show up. */
#include "desktop/desktop.h"
#include "gui/tk.h"
#include "apps/app_util.h"
#include "fs/vfs.h"
#include "gui/image.h"
#include "gui/i18n.h"
#include "lib.h"
#include <aurora.h>
#include <errno.h>
#include <stdio.h>
#include <strings.h>
#include <string.h>

#define MAX_ENTRIES 128
#define TOOLBAR_H 44
#define SIDEBAR_W 150
#define ROW_H 26
#define HEADER_H 26
#define FOOTER_H 26

static struct {
    uint32_t win_id;
    char path[VFS_PATH_MAX + 1];
    struct vfs_dirent ents[MAX_ENTRIES];
    int n;
    bool truncated;
    int sel;
    int scroll;
    uint32_t gen;
    int err;
    bool dir_ro;
    int hover_btn; /* 1 = up, 2 = refresh, 10+i sidebar, 20+i device, 30+i eject */
    int hover_row;
    /* 1.6 */
    bool side_focus;   /* Tab moves the keyboard between the list and Locations */
    int place_sel;
    int press_row;     /* row under a button press (drag source), -1 */
    int32_t press_x, press_y;
    bool dragged;
    /* 1.7: removable media under /media, with an Eject button each */
    struct aurora_media media[8];
    int nmedia;
    char msg[96];       /* the result of the last eject, shown in the footer */
    uint64_t msg_until;
    /* 2.4: the preview (Space) of the selected entry, and snapshots */
    bool preview;
    char pv_path[VFS_PATH_MAX + 1];
    struct image pv_img;
    int pv_err;
    char pv_text[1200];
    char pv_info[160];
    struct aurora_snapshot snaps[MAX_ENTRIES];
} F;

#define SNAP_DIR "/snapshots"

static struct {
    const char *label;
    const char *path;
} places[] = {
    { "Home", "/home" }, /* 1.3: the session's home (set in main) */
    { "Notes", "/home/notes" },
    { "System", "/system" },
    { "Root", "/" },
    { "Snapshots", SNAP_DIR }, /* 2.4: PFS snapshots of /home (1.7), read-only */
};

static struct rect up_btn(void) { return rect_make(10, 9, 30, 26); }
static struct rect refresh_btn(struct surface *s) { return rect_make(s->w - 90, 9, 80, 26); }
static struct rect place_rect(int i) { return rect_make(8, TOOLBAR_H + 30 + i * 28, SIDEBAR_W - 16, 26); }
#define NPLACES ((int)(sizeof places / sizeof places[0]))
static int devices_y(void) { return TOOLBAR_H + 30 + NPLACES * 28 + 12; }
static struct rect device_rect(int i) { return rect_make(8, devices_y() + 22 + i * 28, SIDEBAR_W - 16 - 30, 26); }
static struct rect eject_rect(int i) { return rect_make(SIDEBAR_W - 36, devices_y() + 22 + i * 28, 28, 26); }

static void load_media(void)
{
    int n = aurora_media_list(F.media, 8);
    F.nmedia = n < 0 ? 0 : n > 8 ? 8 : n;
}

static void eject(int i)
{
    if (i < 0 || i >= F.nmedia)
        return;
    char name[64];
    str_copy(name, F.media[i].name, sizeof name);
    int r = aurora_media_eject(name);
    if (r == 0)
        k_snprintf(F.msg, sizeof F.msg, "%s can be removed safely", name);
    else if (errno == EBUSY)
        k_snprintf(F.msg, sizeof F.msg, "%s is in use: close its files first", name);
    else
        k_snprintf(F.msg, sizeof F.msg, "%s: %s", name, strerror(errno));
    F.msg_until = aurora_uptime_ms() + 8000;
    TEST_EVENT("FILES_EJECT name=%s ok=%d errno=%d", name, r == 0 ? 1 : 0, r == 0 ? 0 : errno);
    char prefix[80];
    k_snprintf(prefix, sizeof prefix, "/media/%s", name);
    if (r == 0 && (str_starts_with(F.path, prefix)))
        F.path[0] = 0; /* navigated away below */
}

/* 2.4: /snapshots lists every snapshot, mounted or not (SNAP_LIST). */
static void reload_snapshots(void)
{
    int n = aurora_snapshot(AURORA_SNAP_LIST, NULL, F.snaps, MAX_ENTRIES);
    F.err = n < 0 ? VFS_ENOTSUP : VFS_OK;
    F.dir_ro = true;
    for (int i = 0; i < n && i < MAX_ENTRIES; i++) {
        memset(&F.ents[F.n], 0, sizeof F.ents[0]);
        str_copy(F.ents[F.n].name, F.snaps[i].name, sizeof F.ents[0].name);
        F.ents[F.n].type = VFS_DIR;
        F.ents[F.n].readonly = true;
        F.ents[F.n].size = F.snaps[i].files;
        F.n++;
    }
}

static void reload(void)
{
    F.n = 0;
    F.truncated = false;
    if (!strcmp(F.path, SNAP_DIR)) {
        reload_snapshots();
        if (F.sel >= F.n)
            F.sel = F.n - 1;
        load_media();
        F.gen = vfs_generation();
        TEST_EVENT("FILES path=%s entries=%d err=%d", F.path, F.n, F.err);
        for (int i = 0; i < F.n && i < 24; i++)
            TEST_EVENT("FILES_ENTRY i=%d name=%s", i, F.ents[i].name);
        return;
    }
    struct vfs_stat st;
    F.err = vfs_stat(F.path, &st);
    if (F.err == VFS_OK && st.type != VFS_DIR)
        F.err = VFS_ENOTDIR;
    F.dir_ro = F.err == VFS_OK && st.readonly;
    if (F.err == VFS_OK) {
        /* Directories first, then files; both already sorted by name. */
        struct vfs_dirent d;
        for (int pass = 0; pass < 2; pass++) {
            for (uint32_t i = 0; vfs_readdir(F.path, i, &d) == VFS_OK; i++) {
                if ((pass == 0) != (d.type == VFS_DIR))
                    continue;
                if (F.n >= MAX_ENTRIES) {
                    F.truncated = true;
                    break;
                }
                F.ents[F.n++] = d;
            }
        }
    }
    if (F.sel >= F.n)
        F.sel = F.n - 1;
    load_media();
    F.gen = vfs_generation();
    TEST_EVENT("FILES path=%s entries=%d err=%d", F.path, F.n, F.err);
    for (int i = 0; i < F.n && i < 24; i++) /* 1.6: row order for the tests */
        TEST_EVENT("FILES_ENTRY i=%d name=%s", i, F.ents[i].name);
}

static void navigate(const char *path)
{
    char norm[VFS_PATH_MAX + 1];
    if (vfs_normalize("/", path, norm, sizeof norm) != VFS_OK)
        return;
    str_copy(F.path, norm, sizeof F.path);
    F.sel = -1;
    F.scroll = 0;
    reload();
    char title[80];
    k_snprintf(title, sizeof title, "Files - %s", F.path);
    struct window *w = wm_get(F.win_id);
    if (w) {
        wm_set_title(w, title);
        wm_invalidate(w);
    }
}

static void go_up(void)
{
    if (!strcmp(F.path, "/"))
        return;
    char parent[VFS_PATH_MAX + 1];
    char name[VFS_NAME_MAX + 1];
    if (vfs_split(F.path, parent, sizeof parent, name, sizeof name) == VFS_OK)
        navigate(parent);
}

static bool is_image(const char *n)
{
    size_t l = strlen(n);
    return (l >= 4 && (!strcasecmp(n + l - 4, ".png") || !strcasecmp(n + l - 4, ".jpg"))) ||
           (l >= 5 && !strcasecmp(n + l - 5, ".jpeg"));
}

static void entry_path(int i, char *full, size_t cap)
{
    str_copy(full, F.path, cap);
    if (strcmp(full, "/"))
        str_append(full, "/", cap);
    str_append(full, F.ents[i].name, cap);
}

static void open_entry(int i)
{
    if (i < 0 || i >= F.n)
        return;
    char full[VFS_PATH_MAX + 1];
    entry_path(i, full, sizeof full);
    TEST_EVENT("FILES_OPEN path=%s", full);
    if (!strcmp(F.path, SNAP_DIR) && !(F.snaps[i].flags & AURORA_SNAP_MOUNTED)) {
        /* 2.4: a snapshot is browsed read-only once mounted (root only, 1.7) */
        if (aurora_snapshot(AURORA_SNAP_MOUNT, F.ents[i].name, NULL, 0) != 0) {
            k_snprintf(F.msg, sizeof F.msg, errno == EPERM || errno == EACCES
                                                ? "An administrator must mount it: sudo snapshot mount %s"
                                                : "Cannot mount %s: %s", F.ents[i].name, strerror(errno));
            F.msg_until = aurora_uptime_ms() + 8000;
            TEST_EVENT("FILES_SNAPSHOT name=%s mounted=0 errno=%d", F.ents[i].name, errno);
            struct window *w = wm_get(F.win_id);
            if (w)
                wm_invalidate(w);
            return;
        }
        TEST_EVENT("FILES_SNAPSHOT name=%s mounted=1", F.ents[i].name);
    }
    if (F.ents[i].type == VFS_DIR)
        navigate(full);
    else
        ui_launch(app_for_path(full), full); /* 1.6 Images; 2.4 Music, Code; Notes for the rest */
}

/* ---- 2.4: previews ------------------------------------------------------------------ */

static void preview_load(void)
{
    char full[VFS_PATH_MAX + 1] = "";
    if (F.sel >= 0 && F.sel < F.n)
        entry_path(F.sel, full, sizeof full);
    if (!strcmp(full, F.pv_path))
        return;
    image_free(&F.pv_img);
    str_copy(F.pv_path, full, sizeof F.pv_path);
    F.pv_text[0] = 0;
    F.pv_err = 0;
    if (!full[0] || F.ents[F.sel].type == VFS_DIR)
        return;
    if (is_image(F.ents[F.sel].name)) {
        F.pv_err = image_load(full, &F.pv_img);
        TEST_EVENT("FILES_PREVIEW path=%s kind=image result=%d w=%d h=%d", full, F.pv_err, F.pv_img.w, F.pv_img.h);
        return;
    }
    size_t len = 0;
    int r = vfs_read_file(full, F.pv_text, sizeof F.pv_text - 1, &len);
    if (r != VFS_OK && r != VFS_EFBIG)
        len = 0;
    F.pv_text[len] = 0;
    size_t bin = 0;
    for (size_t k = 0; k < len; k++)
        if ((unsigned char)F.pv_text[k] < 0x20 && F.pv_text[k] != '\n' && F.pv_text[k] != '\t')
            bin++, F.pv_text[k] = ' ';
    if (bin > len / 8)
        str_copy(F.pv_text, "(binary file)", sizeof F.pv_text);
    TEST_EVENT("FILES_PREVIEW path=%s kind=text bytes=%zu binary=%d", full, len, bin > len / 8);
}

static struct rect preview_rect(struct surface *s)
{
    return rect_make(SIDEBAR_W + 24, TOOLBAR_H + 16, s->w - SIDEBAR_W - 48, s->h - TOOLBAR_H - FOOTER_H - 28);
}

static void paint_preview(struct surface *s)
{
    const struct theme *t = g_theme;
    struct rect r = preview_rect(s);
    draw_shadow(s, r, 10, 14, 90);
    draw_round_rect(s, r, 10, t->win_bg, 255, 0xF);
    draw_round_frame(s, r, 10, t->mode == THEME_CONTRAST ? t->focus_ring : t->separator, 255);
    if (F.sel < 0 || F.sel >= F.n) {
        text_draw(s, FONT_UI, r.x + 16, r.y + 16, "Nothing selected", t->text_dim);
        return;
    }
    const struct vfs_dirent *e = &F.ents[F.sel];
    text_draw_fit(s, FONT_UI_BOLD, r.x + 16, r.y + 12, e->name, r.w - 32, t->text);
    char info[160], when[48] = "", size[24];
    struct vfs_stat st;
    char full[VFS_PATH_MAX + 1];
    entry_path(F.sel, full, sizeof full);
    if (!strcmp(F.path, SNAP_DIR))
        i18n_datetime(F.snaps[F.sel].time, when, sizeof when);
    else if (vfs_stat(full, &st) == VFS_OK && st.mtime > 0)
        i18n_datetime(st.mtime, when, sizeof when);
    i18n_integer(e->size, size, sizeof size);
    if (!strcmp(F.path, SNAP_DIR))
        snprintf(info, sizeof info, _("Snapshot of /home, %u files, %s; %s"), F.snaps[F.sel].files, when,
                 _((F.snaps[F.sel].flags & AURORA_SNAP_MOUNTED) ? "mounted" : "Enter mounts it"));
    else if (e->type == VFS_DIR)
        snprintf(info, sizeof info, "%s, %s", _("Folder"), when);
    else if (F.pv_img.rgba)
        snprintf(info, sizeof info, _("Image, %d x %d pixels, %s bytes, %s"), F.pv_img.w, F.pv_img.h, size, when);
    else
        snprintf(info, sizeof info, _("%s, %s bytes, %s"), _(is_image(e->name) ? "Image (unreadable)" : "Text"), size,
                 when);
    if (strcmp(info, F.pv_info)) {
        str_copy(F.pv_info, info, sizeof F.pv_info);
        TEST_EVENT("FILES_PREVIEW_INFO \"%s\"", info);
    }
    text_draw_fit(s, FONT_UI, r.x + 16, r.y + 32, info, r.w - 32, t->text_dim);
    struct rect body = rect_make(r.x + 16, r.y + 58, r.w - 32, r.h - 74);
    draw_hline(s, r.x + 8, body.y - 6, r.w - 16, t->separator);
    if (F.pv_img.rgba) {
        /* scaled to fit (never enlarged), nearest neighbour, over grey */
        int64_t zw = (int64_t)body.w * 1000 / F.pv_img.w, zh = (int64_t)body.h * 1000 / F.pv_img.h;
        int64_t z = MIN(MIN(zw, zh), 1000);
        int32_t dw = (int32_t)(F.pv_img.w * z / 1000), dh = (int32_t)(F.pv_img.h * z / 1000);
        int32_t x0 = body.x + (body.w - dw) / 2, y0 = body.y + (body.h - dh) / 2;
        struct rect dst = rect_intersect(s->clip, rect_make(x0, y0, dw, dh));
        for (int32_t y = dst.y; y < dst.y + dst.h; y++) {
            int32_t sy = (int32_t)((int64_t)(y - y0) * 1000 / z);
            for (int32_t x = dst.x; x < dst.x + dst.w; x++) {
                int32_t sx = (int32_t)((int64_t)(x - x0) * 1000 / z);
                const uint8_t *p = F.pv_img.rgba + ((size_t)MIN(sy, F.pv_img.h - 1) * (size_t)F.pv_img.w +
                                                    (size_t)MIN(sx, F.pv_img.w - 1)) * 4;
                uint32_t a = p[3];
                s->px[(size_t)y * (size_t)s->stride + (size_t)x] =
                    RGB((p[0] * a + 0x80 * (255 - a) + 127) / 255, (p[1] * a + 0x80 * (255 - a) + 127) / 255,
                        (p[2] * a + 0x80 * (255 - a) + 127) / 255);
            }
        }
        return;
    }
    if (e->type == VFS_FILE && F.pv_text[0]) {
        int32_t lh = text_height(FONT_MONO) + 2, y = body.y;
        for (char *ln = F.pv_text; *ln && y + lh <= body.y + body.h;) {
            char *nl = strchr(ln, '\n');
            char row[160];
            size_t l = nl ? (size_t)(nl - ln) : strlen(ln);
            l = MIN(l, sizeof row - 1);
            memcpy(row, ln, l);
            row[l] = 0;
            for (char *c = row; *c; c++)
                if (*c == '\t')
                    *c = ' ';
            text_draw_fit(s, FONT_MONO, body.x, y, row, body.w, t->text);
            y += lh;
            if (!nl)
                break;
            ln = nl + 1;
        }
    }
}

static int visible_rows(struct surface *s) { return (s->h - TOOLBAR_H - HEADER_H - FOOTER_H) / ROW_H; }

static void render(struct window *w, struct surface *s)
{
    UNUSED(w);
    const struct theme *t = g_theme;
    if (F.gen != vfs_generation())
        reload();
    draw_fill(s, rect_make(0, 0, s->w, s->h), t->win_bg);
    /* Toolbar */
    draw_fill(s, rect_make(0, 0, s->w, TOOLBAR_H), t->title_active);
    draw_hline(s, 0, TOOLBAR_H - 1, s->w, t->separator);
    widget_button(s, up_btn(), "<", BTN_NORMAL, F.hover_btn == 1);
    widget_field(s, rect_make(48, 9, s->w - 48 - 100, 26), F.path, false, false);
    widget_button(s, refresh_btn(s), "Refresh", BTN_NORMAL, F.hover_btn == 2);
    /* Sidebar */
    draw_fill(s, rect_make(0, TOOLBAR_H, SIDEBAR_W, s->h - TOOLBAR_H), t->sidebar_bg);
    draw_vline(s, SIDEBAR_W - 1, TOOLBAR_H, s->h - TOOLBAR_H, t->separator);
    text_draw(s, FONT_UI, 16, TOOLBAR_H + 10, _("Locations"), t->text_dim);
    for (int i = 0; i < (int)ARRAY_LEN(places); i++) {
        struct rect r = place_rect(i);
        bool cur = !strcmp(F.path, places[i].path);
        if (cur)
            draw_round_rect(s, r, 6, t->selection, 255, 0xF);
        else if (F.hover_btn == 10 + i)
            draw_round_rect(s, r, 6, t->button_hover, 255, 0xF);
        if (F.side_focus && i == F.place_sel) /* 1.6: keyboard focus */
            draw_round_frame(s, rect_inset(r, -1), 7, g_theme->focus_ring, 255);
        app_draw_folder_icon(s, r.x + 8, r.y + 5);
        text_draw(s, FONT_UI, r.x + 34, r.y + 5, _(places[i].label), cur ? t->sel_text : t->text);
    }
    if (F.nmedia) {
        text_draw(s, FONT_UI, 16, devices_y(), "Devices", t->text_dim);
        for (int i = 0; i < F.nmedia; i++) {
            struct rect r = device_rect(i), e = eject_rect(i);
            char where[80];
            k_snprintf(where, sizeof where, "/media/%s", F.media[i].name);
            bool cur = str_starts_with(F.path, where);
            if (cur)
                draw_round_rect(s, r, 6, t->selection, 255, 0xF);
            else if (F.hover_btn == 20 + i)
                draw_round_rect(s, r, 6, t->button_hover, 255, 0xF);
            app_draw_folder_icon(s, r.x + 8, r.y + 5);
            text_draw_fit(s, FONT_UI, r.x + 34, r.y + 5, F.media[i].name, r.w - 38, cur ? t->sel_text : t->text);
            widget_button(s, e, "^", BTN_NORMAL, F.hover_btn == 30 + i);
            TEST_EVENT("FILES_DEVICE i=%d name=%s x=%d y=%d eject_x=%d eject_y=%d", i, F.media[i].name, r.x + r.w / 2,
                       r.y + r.h / 2, e.x + e.w / 2, e.y + e.h / 2);
        }
    }
    /* List */
    int32_t lx = SIDEBAR_W;
    int32_t lw = s->w - SIDEBAR_W;
    int32_t y = TOOLBAR_H;
    text_draw(s, FONT_UI, lx + 40, y + 5, _("Name"), t->text_dim);
    text_draw(s, FONT_UI, lx + lw - 200, y + 5, _("Size"), t->text_dim);
    text_draw(s, FONT_UI, lx + lw - 110, y + 5, _("Kind"), t->text_dim);
    draw_hline(s, lx, y + HEADER_H - 1, lw, t->separator);
    y += HEADER_H;
    if (F.err) {
        char msg[96];
        k_snprintf(msg, sizeof msg, "Cannot open %s: %s", F.path, vfs_strerror(F.err));
        text_draw(s, FONT_UI, lx + 20, y + 20, msg, t->danger);
    } else if (F.n == 0) {
        const char *m = "This folder is empty";
        text_draw(s, FONT_UI, lx + (lw - text_width(FONT_UI, m)) / 2, y + 60, m, t->text_dim);
    }
    int rows = visible_rows(s);
    for (int i = F.scroll; i < F.n && i < F.scroll + rows; i++) {
        struct rect r = rect_make(lx + 6, y, lw - 12, ROW_H);
        bool sel = i == F.sel;
        if (sel)
            draw_round_rect(s, r, 6, t->accent, 255, 0xF);
        else if (i == F.hover_row)
            draw_round_rect(s, r, 6, t->button_hover, 255, 0xF);
        uint32_t fg = sel ? t->accent_text : t->text;
        uint32_t dim = sel ? t->accent_text : t->text_dim;
        if (F.ents[i].type == VFS_DIR)
            app_draw_folder_icon(s, r.x + 8, r.y + 5);
        else
            app_draw_file_icon(s, r.x + 8, r.y + 5);
        text_draw_fit(s, FONT_UI, r.x + 34, r.y + 5, F.ents[i].name, lw - 260, fg);
        char size[24] = "--";
        if (F.ents[i].type == VFS_FILE)
            k_snprintf(size, sizeof size, "%u B", F.ents[i].size);
        text_draw(s, FONT_UI, lx + lw - 200, r.y + 5, size, dim);
        text_draw(s, FONT_UI, lx + lw - 110, r.y + 5,
                  _(!strcmp(F.path, SNAP_DIR) ? ((F.snaps[i].flags & AURORA_SNAP_MOUNTED) ? "Mounted" : "Snapshot")
                    : F.ents[i].type == VFS_DIR ? "Folder" : is_image(F.ents[i].name) ? "Image" : "Text"), dim);
        y += ROW_H;
    }
    if (F.preview) {
        preview_load();
        paint_preview(s);
    }
    /* Footer */
    int32_t fy = s->h - FOOTER_H;
    draw_fill(s, rect_make(lx, fy, lw, FOOTER_H), t->win_bg);
    draw_hline(s, lx, fy, lw, t->separator);
    char foot[96];
    k_snprintf(foot, sizeof foot, F.n == 1 ? _("%d item%s") : _("%d items%s"), F.n, F.truncated ? _(" (list truncated)") : "");
    if (F.msg[0] && aurora_uptime_ms() < F.msg_until)
        str_copy(foot, F.msg, sizeof foot);
    text_draw(s, FONT_UI, lx + 12, fy + 5, foot, t->text_dim);
    bool on_disk = vfs_home_persistent() && str_starts_with(F.path, "/home");
    bool on_media = str_starts_with(F.path, "/media/");
    if (str_starts_with(F.path, SNAP_DIR))
        F.dir_ro = true; /* 2.4: snapshots are read-only */
    const char *loc = F.dir_ro ? "Read-only" : on_disk ? "Data disk - persistent"
                      : on_media ? "Removable - eject before unplugging"
                                 : "RAM storage - resets on restart";
    if (F.err == VFS_OK)
        widget_badge(s, lx + lw - 16 - text_width(FONT_UI, loc) - 12, fy + 4, loc,
                     F.dir_ro ? t->warning_bg : t->selection, F.dir_ro ? t->warning_text : t->sel_text);
}

static int row_at(struct surface *s, int32_t x, int32_t y)
{
    if (x < SIDEBAR_W || y < TOOLBAR_H + HEADER_H || y >= s->h - FOOTER_H)
        return -1;
    int i = F.scroll + (y - TOOLBAR_H - HEADER_H) / ROW_H;
    return i < F.n ? i : -1;
}

static void mouse(struct window *w, const struct win_mouse *m)
{
    struct surface *s = &w->content;
    if (m->kind == WM_MOUSE_UP) {
        F.press_row = -1;
        return;
    }
    /* 1.6: dragging a row (6 px with the button down) starts a drag and
     * drop with the file's path ("text/uri-list"). */
    if (m->kind == WM_MOUSE_MOVE && (m->buttons & 1) && F.press_row >= 0 && F.press_row < F.n && !F.dragged) {
        int32_t dx = m->x - F.press_x, dy = m->y - F.press_y;
        if (dx * dx + dy * dy >= 36) {
            char full[VFS_PATH_MAX + 2];
            entry_path(F.press_row, full, sizeof full - 1);
            str_append(full, "\n", sizeof full);
            F.dragged = true;
            TEST_EVENT("FILES_DRAG name=%s", F.ents[F.press_row].name);
            ui_drag_start("text/uri-list", F.ents[F.press_row].name, full, strlen(full));
            F.press_row = -1;
            return;
        }
    }
    if (m->kind == WM_MOUSE_MOVE) {
        int hb = 0;
        if (rect_contains(up_btn(), m->x, m->y))
            hb = 1;
        else if (rect_contains(refresh_btn(s), m->x, m->y))
            hb = 2;
        for (int i = 0; i < (int)ARRAY_LEN(places); i++)
            if (rect_contains(place_rect(i), m->x, m->y))
                hb = 10 + i;
        for (int i = 0; i < F.nmedia; i++) {
            if (rect_contains(device_rect(i), m->x, m->y))
                hb = 20 + i;
            if (rect_contains(eject_rect(i), m->x, m->y))
                hb = 30 + i;
        }
        int hr = row_at(s, m->x, m->y);
        if (hb != F.hover_btn || hr != F.hover_row) {
            F.hover_btn = hb;
            F.hover_row = hr;
            wm_invalidate(w);
        }
        return;
    }
    if (m->kind != WM_MOUSE_DOWN)
        return;
    if (rect_contains(up_btn(), m->x, m->y)) {
        go_up();
        return;
    }
    if (rect_contains(refresh_btn(s), m->x, m->y)) {
        reload();
        wm_invalidate(w);
        return;
    }
    for (int i = 0; i < (int)ARRAY_LEN(places); i++)
        if (rect_contains(place_rect(i), m->x, m->y)) {
            navigate(places[i].path);
            return;
        }
    for (int i = 0; i < F.nmedia; i++) {
        if (rect_contains(eject_rect(i), m->x, m->y)) {
            eject(i);
            if (!F.path[0])
                navigate(app_home());
            else
                reload();
            wm_invalidate(w);
            return;
        }
        if (rect_contains(device_rect(i), m->x, m->y)) {
            char where[80];
            k_snprintf(where, sizeof where, "/media/%s", F.media[i].name);
            navigate(where);
            return;
        }
    }
    int r = row_at(s, m->x, m->y);
    F.press_row = r;
    F.press_x = m->x;
    F.press_y = m->y;
    F.dragged = false;
    F.side_focus = false;
    if (r >= 0) {
        F.sel = r;
        TEST_EVENT("FILES_SELECT name=%s clicks=%u", F.ents[r].name, m->clicks);
        if (m->clicks >= 2)
            open_entry(r);
        wm_invalidate(w);
    }
}

static void key(struct window *w, const struct key_event *e)
{
    int rows = visible_rows(&w->content);
    /* 1.6: Tab moves between the file list and Locations; F5 refreshes. */
    if (e->key == KEY_TAB && !(e->mods & (MOD_CTRL | MOD_ALT))) {
        F.side_focus = !F.side_focus;
        TEST_EVENT("FILES_FOCUS %s", F.side_focus ? "locations" : "list");
        wm_invalidate(w);
        return;
    }
    if (e->key == KEY_F5) {
        reload();
        wm_invalidate(w);
        return;
    }
    if (F.preview && e->key == KEY_ESC) {
        F.preview = false;
        TEST_EVENT("FILES_PREVIEW_OPEN 0");
        wm_invalidate(w);
        return;
    }
    if (F.side_focus) {
        int np = (int)ARRAY_LEN(places);
        if (e->key == KEY_UP)
            F.place_sel = (F.place_sel + np - 1) % np;
        else if (e->key == KEY_DOWN)
            F.place_sel = (F.place_sel + 1) % np;
        else if (e->key == KEY_ENTER) {
            F.side_focus = false;
            navigate(places[F.place_sel].path);
            return;
        } else if (e->key == KEY_BACKSPACE) {
            go_up();
            return;
        } else {
            return;
        }
        wm_invalidate(w);
        return;
    }
    switch (e->key) {
    case KEY_UP: if (F.sel > 0) F.sel--; else F.sel = 0; break;
    case KEY_DOWN: if (F.sel < F.n - 1) F.sel++; break;
    case KEY_HOME: F.sel = F.n ? 0 : -1; break;
    case KEY_END: F.sel = F.n - 1; break;
    case KEY_PGUP: F.sel = MAX(F.n ? 0 : -1, F.sel - rows); break;
    case KEY_PGDN: F.sel = MIN(F.n - 1, F.sel + rows); break;
    case KEY_ENTER: open_entry(F.sel); return;
    case KEY_BACKSPACE: go_up(); return;
    default: return;
    }
    if (F.sel >= 0 && F.sel < F.n)
        TEST_EVENT("FILES_SELECT name=%s clicks=0", F.ents[F.sel].name);
    if (F.sel >= 0 && F.sel < F.scroll)
        F.scroll = F.sel;
    if (F.sel >= F.scroll + rows)
        F.scroll = F.sel - rows + 1;
    wm_invalidate(w);
}

/* 2.4: Space shows or hides the preview of the selected entry. */
static void text_in(struct window *w, const char *utf8)
{
    if (strcmp(utf8, " ") || F.side_focus)
        return;
    F.preview = !F.preview;
    F.pv_path[0] = 0;
    TEST_EVENT("FILES_PREVIEW_OPEN %d", F.preview ? 1 : 0);
    wm_invalidate(w);
}

static void tick(struct window *w, uint64_t now)
{
    UNUSED(now);
    if (F.gen != vfs_generation()) {
        /* a stick that went away takes the folder with it */
        struct vfs_stat st;
        if (str_starts_with(F.path, "/media/") && vfs_stat(F.path, &st) != VFS_OK)
            navigate(app_home());
        wm_invalidate(w);
    }
    if (F.msg[0] && aurora_uptime_ms() >= F.msg_until) {
        F.msg[0] = 0;
        wm_invalidate(w);
    }
}

static void destroyed(struct window *w)
{
    UNUSED(w);
    F.win_id = 0;
    image_free(&F.pv_img);
}

static void resized(struct window *w) { wm_invalidate(w); }

static int a11y(struct window *w, struct a11y_node *out, int max)
{
    struct surface *s = &w->content;
    int n = 0;
    if (n < max)
        a11y_node_set(&out[n++], A11Y_BUTTON, 1, up_btn(), "Up", NULL, 0);
    if (n < max)
        a11y_node_set(&out[n++], A11Y_LABEL, 1, rect_make(48, 9, s->w - 148, 26), "Location", F.path, 0);
    if (n < max)
        a11y_node_set(&out[n++], A11Y_BUTTON, 1, refresh_btn(s), "Refresh", NULL, 0);
    if (n < max)
        a11y_node_set(&out[n++], A11Y_LIST, 1, rect_make(0, TOOLBAR_H, SIDEBAR_W, s->h - TOOLBAR_H), "Locations",
                      places[F.place_sel].label, F.side_focus ? A11Y_FOCUSED : 0);
    for (int i = 0; i < (int)ARRAY_LEN(places) && n < max; i++)
        a11y_node_set(&out[n++], A11Y_LIST_ITEM, 2, place_rect(i), places[i].label, places[i].path,
                      !strcmp(F.path, places[i].path) ? A11Y_SELECTED : 0);
    if (n < max)
        a11y_node_set(&out[n++], A11Y_LIST, 1,
                      rect_make(SIDEBAR_W, TOOLBAR_H + HEADER_H, s->w - SIDEBAR_W, s->h - TOOLBAR_H - HEADER_H - FOOTER_H),
                      "Files", F.sel >= 0 && F.sel < F.n ? F.ents[F.sel].name : "", F.side_focus ? 0 : A11Y_FOCUSED);
    int rows = visible_rows(s);
    for (int i = F.scroll; i < F.n && i < F.scroll + rows && n < max; i++)
        a11y_node_set(&out[n++], A11Y_LIST_ITEM, 2,
                      rect_make(SIDEBAR_W + 6, TOOLBAR_H + HEADER_H + (i - F.scroll) * ROW_H, s->w - SIDEBAR_W - 12, ROW_H),
                      F.ents[i].name, F.ents[i].type == VFS_DIR ? "folder" : "file", i == F.sel ? A11Y_SELECTED : 0);
    if (F.preview && n < max)
        a11y_node_set(&out[n++], F.pv_img.rgba ? A11Y_IMAGE : A11Y_TEXT_AREA, 1, preview_rect(s), "Preview",
                      F.sel >= 0 && F.sel < F.n ? F.ents[F.sel].name : "", 0);
    return n;
}

static const struct window_ops ops = {
    .render = render, .key = key, .text = text_in, .mouse = mouse, .tick = tick, .destroyed = destroyed,
    .resized = resized, .a11y = a11y,
};

static struct window *files_open(const char *path)
{
    struct window *w = wm_get(F.win_id);
    if (!w) {
        w = wm_create(APP_FILES, "Files", 640, 420, &ops, NULL);
        if (!w)
            return NULL;
        F.win_id = w->id;
        F.hover_row = -1;
        F.press_row = -1;
        places[0].path = app_home();
        places[1].path = app_notes_dir();
        navigate(path ? path : app_home());
    } else if (path) {
        navigate(path);
    }
    wm_focus(w);
    return w;
}

int main(int argc, char **argv)
{
    i18n_init("files");
    return app_main(APP_FILES, "Files", files_open, argc, argv);
}
