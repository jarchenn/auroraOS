/* Images (1.6): a PNG/JPEG viewer. Opens a file given by Files (Enter or
 * double-click on an image), a drop, or the open dialog (Ctrl+O). Fully
 * keyboard driven: Left/Right previous/next image in the folder, 1 = actual
 * size, 0 = fit, + / - zoom, arrows with Shift pan. Transparent images are
 * composited over a flat grey (VIEW_BG) so what is shown is reproducible. */
#include "desktop/desktop.h"
#include "gui/tk.h"
#include "gui/image.h"
#include "apps/app_util.h"
#include "fs/vfs.h"
#include "lib.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>

#define TOOLBAR_H 36
#define VIEW_BG RGB(0x80, 0x80, 0x80)

static struct {
    uint32_t win_id;
    char path[VFS_PATH_MAX + 1];
    struct image img;
    int err;
    int zoom;      /* percent; 0 = fit */
    int32_t pan_x, pan_y;
    struct rect shown; /* where the image was last drawn (content coordinates) */
    int shown_zoom;
} V;

static bool is_image_name(const char *n)
{
    size_t l = strlen(n);
    const char *e = l >= 4 ? n + l - 4 : "";
    return !strcasecmp(e, ".png") || !strcasecmp(e, ".jpg") || (l >= 5 && !strcasecmp(n + l - 5, ".jpeg"));
}

static void set_title(void)
{
    struct window *w = wm_get(V.win_id);
    if (!w)
        return;
    const char *slash = strrchr(V.path, '/');
    char t[96];
    snprintf(t, sizeof t, "%s - Images", V.path[0] ? (slash ? slash + 1 : V.path) : "No image");
    wm_set_title(w, t);
    wm_invalidate(w);
}

static void load(const char *path)
{
    image_free(&V.img);
    str_copy(V.path, path, sizeof V.path);
    V.err = image_load(path, &V.img);
    V.zoom = 100;
    V.pan_x = V.pan_y = 0;
    if (V.err == IMAGE_OK)
        TEST_EVENT("VIEWER_LOAD path=%s result=0 w=%d h=%d channels=%d crc=%08x", path, V.img.w, V.img.h,
                   V.img.channels, image_crc(&V.img));
    else
        TEST_EVENT("VIEWER_LOAD path=%s result=%d error=%s", path, V.err, image_strerror(V.err));
    set_title();
}

/* The previous / next image file in the same folder (sorted by name). */
static void step(int dir)
{
    char parent[VFS_PATH_MAX + 1], name[VFS_NAME_MAX + 1];
    if (!V.path[0] || vfs_split(V.path, parent, sizeof parent, name, sizeof name) != VFS_OK)
        return;
    struct vfs_dirent d;
    char best[VFS_NAME_MAX + 1] = "";
    for (uint32_t i = 0; vfs_readdir(parent, i, &d) == VFS_OK; i++) {
        if (d.type != VFS_FILE || !is_image_name(d.name))
            continue;
        int c = strcmp(d.name, name);
        if (dir > 0 && c > 0 && (!best[0] || strcmp(d.name, best) < 0))
            str_copy(best, d.name, sizeof best);
        if (dir < 0 && c < 0 && (!best[0] || strcmp(d.name, best) > 0))
            str_copy(best, d.name, sizeof best);
    }
    if (!best[0])
        return;
    char full[VFS_PATH_MAX + 1];
    snprintf(full, sizeof full, "%s%s%s", parent, strcmp(parent, "/") ? "/" : "", best);
    load(full);
}

static int fit_zoom(struct surface *s)
{
    if (V.err || !V.img.rgba)
        return 100;
    int zw = (s->w - 16) * 100 / V.img.w, zh = (s->h - TOOLBAR_H - 16) * 100 / V.img.h;
    int z = MIN(zw, zh);
    return CLAMP(z, 5, 800);
}

static void render(struct window *w, struct surface *s)
{
    (void)w;
    const struct theme *t = g_theme;
    draw_fill(s, rect_make(0, 0, s->w, s->h), VIEW_BG);
    draw_fill(s, rect_make(0, 0, s->w, TOOLBAR_H), t->title_active);
    draw_hline(s, 0, TOOLBAR_H - 1, s->w, t->separator);
    char info[160];
    int zoom = V.zoom ? V.zoom : fit_zoom(s);
    if (!V.path[0])
        snprintf(info, sizeof info, "No image - Ctrl+O to open one");
    else if (V.err)
        snprintf(info, sizeof info, "%s: %s", V.path, image_strerror(V.err));
    else
        snprintf(info, sizeof info, "%s  %dx%d  %d%%  (Left/Right: other images, 1: actual size, 0: fit)", V.path,
                 V.img.w, V.img.h, zoom);
    text_draw_fit(s, FONT_UI, 12, (TOOLBAR_H - text_height(FONT_UI)) / 2, info, s->w - 24, V.err ? t->danger : t->text);
    if (V.err || !V.img.rgba)
        return;
    int32_t dw = (int32_t)((int64_t)V.img.w * zoom / 100), dh = (int32_t)((int64_t)V.img.h * zoom / 100);
    int32_t ax = s->w, ay = s->h - TOOLBAR_H;
    int32_t x0 = (ax - dw) / 2 + V.pan_x, y0 = TOOLBAR_H + (ay - dh) / 2 + V.pan_y;
    struct rect area = rect_intersect(s->clip, rect_make(0, TOOLBAR_H, s->w, s->h - TOOLBAR_H));
    struct rect dst = rect_intersect(area, rect_make(x0, y0, dw, dh));
    for (int32_t y = dst.y; y < dst.y + dst.h; y++) {
        int32_t sy = (int32_t)((int64_t)(y - y0) * 100 / zoom);
        if (sy >= V.img.h)
            sy = V.img.h - 1;
        uint32_t *row = s->px + (size_t)y * (size_t)s->stride;
        const uint8_t *src = V.img.rgba + (size_t)sy * (size_t)V.img.w * 4;
        for (int32_t x = dst.x; x < dst.x + dst.w; x++) {
            int32_t sx = (int32_t)((int64_t)(x - x0) * 100 / zoom);
            if (sx >= V.img.w)
                sx = V.img.w - 1;
            const uint8_t *p = src + (size_t)sx * 4;
            uint32_t a = p[3];
            uint32_t r = (p[0] * a + 0x80 * (255 - a) + 127) / 255;
            uint32_t g = (p[1] * a + 0x80 * (255 - a) + 127) / 255;
            uint32_t b = (p[2] * a + 0x80 * (255 - a) + 127) / 255;
            row[x] = RGB(r, g, b);
        }
    }
    struct rect shown = rect_make(x0, y0, dw, dh);
    if (shown.x != V.shown.x || shown.y != V.shown.y || shown.w != V.shown.w || shown.h != V.shown.h ||
        zoom != V.shown_zoom) {
        V.shown = shown;
        V.shown_zoom = zoom;
        TEST_EVENT("VIEWER_VIEW x=%d y=%d w=%d h=%d zoom=%d", shown.x, shown.y, shown.w, shown.h, zoom);
    }
}

static void open_done(void *ctx, const char *path)
{
    (void)ctx;
    if (path)
        load(path);
}

static void key(struct window *w, const struct key_event *e)
{
    bool shift = (e->mods & MOD_SHIFT) != 0;
    if ((e->mods & MOD_CTRL) && e->key == KEY_CHAR && (e->ascii | 0x20) == 'o') {
        char dir[VFS_PATH_MAX + 1] = "/system/share/images", name[VFS_NAME_MAX + 1];
        if (V.path[0])
            vfs_split(V.path, dir, sizeof dir, name, sizeof name);
        file_dialog(w, FD_OPEN, dir, NULL, open_done, NULL);
        return;
    }
    switch (e->key) {
    case KEY_LEFT: if (shift) V.pan_x += 32; else step(-1); break;
    case KEY_RIGHT: if (shift) V.pan_x -= 32; else step(1); break;
    case KEY_UP: if (shift) V.pan_y += 32; break;
    case KEY_DOWN: if (shift) V.pan_y -= 32; break;
    case KEY_HOME: V.pan_x = V.pan_y = 0; break;
    default: return;
    }
    wm_invalidate(w);
}

static void text(struct window *w, const char *utf8)
{
    if (!strcmp(utf8, "1"))
        V.zoom = 100;
    else if (!strcmp(utf8, "0"))
        V.zoom = 0;
    else if (!strcmp(utf8, "+") || !strcmp(utf8, "="))
        V.zoom = MIN((V.zoom ? V.zoom : fit_zoom(&w->content)) * 2, 800);
    else if (!strcmp(utf8, "-"))
        V.zoom = MAX((V.zoom ? V.zoom : fit_zoom(&w->content)) / 2, 5);
    else
        return;
    V.pan_x = V.pan_y = 0;
    TEST_EVENT("VIEWER_ZOOM zoom=%d", V.zoom);
    wm_invalidate(w);
}

static void drop(struct window *w, int32_t x, int32_t y, const char *mime, const char *data, size_t len)
{
    (void)x;
    (void)y;
    if (strcmp(mime, "text/uri-list") || !len)
        return;
    char path[VFS_PATH_MAX + 1];
    size_t n = strcspn(data, "\r\n");
    if (n == 0 || n > VFS_PATH_MAX)
        return;
    memcpy(path, data, n);
    path[n] = 0;
    TEST_EVENT("VIEWER_DROP path=%s", path);
    load(path);
    wm_focus(w);
}

static int a11y(struct window *w, struct a11y_node *out, int max)
{
    if (max < 1)
        return 0;
    char v[64];
    snprintf(v, sizeof v, V.err ? "error" : "%dx%d", V.img.w, V.img.h);
    const char *slash = strrchr(V.path, '/');
    a11y_node_set(&out[0], A11Y_IMAGE, 1, V.shown, slash ? slash + 1 : V.path, v, 0);
    return 1;
}

static void destroyed(struct window *w)
{
    (void)w;
    V.win_id = 0;
    image_free(&V.img);
}

static void resized(struct window *w) { wm_invalidate(w); }

static const struct window_ops ops = {
    .render = render, .key = key, .text = text, .drop = drop, .a11y = a11y, .destroyed = destroyed,
    .resized = resized,
};

static struct window *viewer_open(const char *path)
{
    struct window *w = wm_get(V.win_id);
    if (!w) {
        w = wm_create_ex(APP_VIEWER, "Images", 520, 400, WINF_RESIZABLE, 240, 160, 0, 0, &ops, NULL);
        if (!w)
            return NULL;
        V.win_id = w->id;
    }
    if (path)
        load(path);
    else
        set_title();
    wm_focus(w);
    return w;
}

int main(int argc, char **argv) { return app_main(APP_VIEWER, "Images", viewer_open, argc, argv); }
