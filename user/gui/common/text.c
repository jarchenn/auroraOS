/* TrueType text with a glyph cache, gamma-correct blending and kerning
 * (gui/text.h). 1.6: font fallback (DejaVu Sans, then Noto Sans CJK JP) for
 * code points a face lacks, and complex text - right-to-left, joining and
 * combining scripts - laid out with the bidi algorithm (gui/bidi.h) and
 * shaped with HarfBuzz; see the "complex text" section at the end. */
#include "gui/text.h"
#include "gui/bidi.h"
#include "gui/fontcheck.h"
#include "graphics/font.h"
#include <hb.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_assert(x) ((void)0)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wunused-parameter"
#pragma clang diagnostic ignored "-Wsign-compare"
#include "stb_truetype.h"
#pragma clang diagnostic pop

#define CACHE_SLOTS 512 /* per font; open addressing on the code point */

struct glyph {
    uint32_t cp;      /* key: the code point, or GID_KEY(face, gi) (1.6); 0 = empty slot */
    int gi;           /* glyph index in the face */
    uint8_t face;     /* 1.6: the face the glyph comes from (fallback) */
    int16_t x0, y0;   /* bitmap offset from the pen (y from the baseline) */
    int16_t w, h;
    float adv;        /* advance in pixels */
    uint8_t *alpha;   /* w * h coverage */
};

struct face {
    const char *path;
    bool tried, ok;
    uint8_t *data;
    stbtt_fontinfo info;
    hb_font_t *hb;    /* 1.6: HarfBuzz font on the same data (lazily) */
    long len;
};

#define NFACES 4
#define FACE_SANS 0
#define FACE_CJK 3
#define GID_KEY(face, gi) (0x40000000u | ((uint32_t)(face) << 16) | (uint32_t)(gi))

struct text_font {
    int face;
    int px;
    bool bitmap;
    const struct font_data *bmp;
    float scale;
    int32_t ascent, height, cell;
    struct glyph *cache;
    float fscale[NFACES]; /* 1.6: scale of each fallback face at this size (0 = not set) */
};

static struct face faces[NFACES] = {
    { "/system/fonts/DejaVuSans.ttf", false, false, NULL, { 0 }, NULL, 0 },
    { "/system/fonts/DejaVuSans-Bold.ttf", false, false, NULL, { 0 }, NULL, 0 },
    { "/system/fonts/DejaVuSansMono.ttf", false, false, NULL, { 0 }, NULL, 0 },
    { "/system/fonts/NotoSansCJKjp-Aurora.otf", false, false, NULL, { 0 }, NULL, 0 }, /* 1.6 */
};

static struct text_font f_ui = { .face = 0, .px = 13 }, f_bold = { .face = 1, .px = 13 },
                        f_small = { .face = 0, .px = 11 }, f_title = { .face = 1, .px = 20 },
                        f_mono = { .face = 2, .px = 15 };
struct text_font *const FONT_UI = &f_ui;
struct text_font *const FONT_UI_BOLD = &f_bold;
struct text_font *const FONT_SMALL = &f_small;
struct text_font *const FONT_TITLE = &f_title;
struct text_font *const FONT_MONO = &f_mono;

static struct text_font extra[24];
static int nextra;
static uint64_t st_hits, st_misses, st_glyphs;

/* ---- gamma ------------------------------------------------------------------ */

static uint16_t to_lin[256];    /* sRGB byte -> linear 0..4095 */
static uint8_t to_srgb[4096];   /* linear -> sRGB byte */
static bool gamma_ready;

static void gamma_init(void)
{
    for (int i = 0; i < 256; i++) {
        double c = i / 255.0;
        double l = c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
        to_lin[i] = (uint16_t)(l * 4095.0 + 0.5);
    }
    for (int i = 0; i < 4096; i++) {
        double l = i / 4095.0;
        double c = l <= 0.0031308 ? l * 12.92 : 1.055 * pow(l, 1.0 / 2.4) - 0.055;
        int v = (int)(c * 255.0 + 0.5);
        to_srgb[i] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
    }
    gamma_ready = true;
}

static inline uint32_t blend_lin(uint32_t dst, uint32_t src, uint32_t a)
{
    if (a >= 255)
        return src;
    uint32_t out = 0;
    for (int sh = 0; sh <= 16; sh += 8) {
        uint32_t d = to_lin[(dst >> sh) & 0xFF], s = to_lin[(src >> sh) & 0xFF];
        uint32_t l = (s * a + d * (255 - a)) / 255;
        out |= (uint32_t)to_srgb[l] << sh;
    }
    return out;
}

/* ---- loading ------------------------------------------------------------------ */

static bool load_face(int i)
{
    struct face *fc = &faces[i];
    if (fc->tried)
        return fc->ok;
    fc->tried = true;
    FILE *f = fopen(fc->path, "rb");
    if (!f)
        return false;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > (16l << 20)) {
        fclose(f);
        return false;
    }
    fc->data = malloc((size_t)n);
    if (!fc->data || fread(fc->data, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(fc->data);
        fc->data = NULL;
        return false;
    }
    fclose(f);
    fc->len = n;
    /* 1.6: structural check before stb_truetype touches the file */
    if (!font_sfnt_ok(fc->data, (size_t)n) ||
        !stbtt_InitFont(&fc->info, fc->data, stbtt_GetFontOffsetForIndex(fc->data, 0))) {
        free(fc->data);
        fc->data = NULL;
        return false;
    }
    fc->ok = true;
    return true;
}

static void setup(struct text_font *f)
{
    if (f->cache || f->bitmap)
        return;
    if (!gamma_ready)
        gamma_init();
    if (load_face(f->face)) {
        stbtt_fontinfo *info = &faces[f->face].info;
        int asc, desc, gap;
        stbtt_GetFontVMetrics(info, &asc, &desc, &gap);
        f->scale = stbtt_ScaleForPixelHeight(info, (float)f->px);
        /* Line box: ascent + descent, rounded up, plus a little air. */
        f->ascent = (int32_t)ceilf(asc * f->scale);
        int32_t descent = (int32_t)ceilf(-desc * f->scale);
        f->height = f->ascent + descent + (f->px >= 16 ? 2 : 1);
        int adv, lsb;
        stbtt_GetCodepointHMetrics(info, 'n', &adv, &lsb);
        f->cell = (int32_t)lroundf(adv * f->scale);
        if (f->face == 2) {
            stbtt_GetCodepointHMetrics(info, 'M', &adv, &lsb);
            f->cell = (int32_t)lroundf(adv * f->scale);
        }
        f->cache = calloc(CACHE_SLOTS, sizeof(struct glyph));
        if (f->cache)
            return;
    }
    /* Fallback: the bitmap font nearest in size. */
    f->bitmap = true;
    f->bmp = f->px >= 18 ? &font_spleen_12x24 : &font_spleen_8x16;
    f->ascent = f->bmp->height - 3;
    f->height = f->bmp->height;
    f->cell = f->bmp->width;
}

bool text_init(void)
{
    struct text_font *all[] = { FONT_UI, FONT_UI_BOLD, FONT_SMALL, FONT_TITLE, FONT_MONO };
    bool ok = true;
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        setup(all[i]);
        ok &= !all[i]->bitmap;
    }
    return ok;
}

struct text_font *text_font_at(int face, int px)
{
    if (face < 0 || face > 2)
        face = 0;
    if (px < 6)
        px = 6;
    if (px > 96)
        px = 96;
    struct text_font *std[] = { FONT_UI, FONT_UI_BOLD, FONT_SMALL, FONT_TITLE, FONT_MONO };
    for (size_t i = 0; i < sizeof std / sizeof std[0]; i++)
        if (std[i]->face == face && std[i]->px == px) {
            setup(std[i]);
            return std[i];
        }
    for (int i = 0; i < nextra; i++)
        if (extra[i].face == face && extra[i].px == px)
            return &extra[i];
    if (nextra >= (int)(sizeof extra / sizeof extra[0]))
        return face == 2 ? FONT_MONO : FONT_UI;
    struct text_font *f = &extra[nextra++];
    memset(f, 0, sizeof *f);
    f->face = face;
    f->px = px;
    setup(f);
    return f;
}

bool text_font_is_bitmap(const struct text_font *f)
{
    setup((struct text_font *)f);
    return f->bitmap;
}

int32_t text_height(const struct text_font *f)
{
    setup((struct text_font *)f);
    return f->height;
}

int32_t text_ascent(const struct text_font *f)
{
    setup((struct text_font *)f);
    return f->ascent;
}

int32_t text_cell_width(const struct text_font *f)
{
    setup((struct text_font *)f);
    return f->cell;
}

/* ---- UTF-8 ------------------------------------------------------------------------ */

uint32_t utf8_decode(const char *s, size_t n, size_t *len)
{
    const uint8_t *u = (const uint8_t *)s;
    *len = 1;
    if (n == 0)
        return 0xFFFD;
    uint8_t b = u[0];
    if (b < 0x80)
        return b;
    int need;
    uint32_t cp, min;
    if ((b & 0xE0) == 0xC0) {
        need = 1;
        cp = b & 0x1F;
        min = 0x80;
    } else if ((b & 0xF0) == 0xE0) {
        need = 2;
        cp = b & 0x0F;
        min = 0x800;
    } else if ((b & 0xF8) == 0xF0) {
        need = 3;
        cp = b & 0x07;
        min = 0x10000;
    } else {
        return 0xFFFD;
    }
    if ((size_t)need >= n)
        return 0xFFFD;
    for (int i = 1; i <= need; i++) {
        if ((u[i] & 0xC0) != 0x80)
            return 0xFFFD;
        cp = (cp << 6) | (u[i] & 0x3F);
    }
    if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
        return 0xFFFD;
    *len = (size_t)need + 1;
    return cp;
}

size_t utf8_encode(uint32_t cp, char out[4])
{
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

size_t utf8_prev(const char *s, size_t i)
{
    if (i == 0)
        return 0;
    size_t k = i - 1;
    while (k > 0 && i - k < 4 && ((uint8_t)s[k] & 0xC0) == 0x80)
        k--;
    return k;
}

size_t utf8_next(const char *s, size_t n, size_t i)
{
    if (i >= n)
        return n;
    size_t len;
    utf8_decode(s + i, n - i, &len);
    return i + len;
}

/* ---- glyphs ------------------------------------------------------------------------ */

/* 1.6: the scale of face `fi` inside font f: fallback faces are scaled to
 * the primary face's em size, so CJK glyphs match the Latin text. */
static float face_scale(struct text_font *f, int fi)
{
    if (fi == f->face)
        return f->scale;
    if (f->fscale[fi] == 0) {
        /* em size in pixels of the primary face: scale / (1 / unitsPerEm) */
        float em = f->scale / stbtt_ScaleForMappingEmToPixels(&faces[f->face].info, 1.0f);
        f->fscale[fi] = stbtt_ScaleForMappingEmToPixels(&faces[fi].info, em);
    }
    return f->fscale[fi];
}

/* 1.6: the face that has a glyph for cp: the font's own, else DejaVu Sans,
 * else the CJK face; the own face (its .notdef) if none has it. */
static int face_for(struct text_font *f, uint32_t cp, int *gi)
{
    *gi = stbtt_FindGlyphIndex(&faces[f->face].info, (int)cp);
    if (*gi || cp < 0x80)
        return f->face;
    if (f->face != FACE_SANS && load_face(FACE_SANS)) {
        int g = stbtt_FindGlyphIndex(&faces[FACE_SANS].info, (int)cp);
        if (g) {
            *gi = g;
            return FACE_SANS;
        }
    }
    if (load_face(FACE_CJK)) {
        int g = stbtt_FindGlyphIndex(&faces[FACE_CJK].info, (int)cp);
        if (g) {
            *gi = g;
            return FACE_CJK;
        }
    }
    return f->face;
}

static void raster(struct text_font *f, struct glyph *g)
{
    stbtt_fontinfo *info = &faces[g->face].info;
    float sc = face_scale(f, g->face);
    if (!font_glyph_ok(faces[g->face].data, (size_t)faces[g->face].len, g->gi)) {
        g->adv = 0; /* 1.6: a damaged glyph is not drawn */
        g->w = g->h = 0;
        return;
    }
    int adv, lsb;
    stbtt_GetGlyphHMetrics(info, g->gi, &adv, &lsb);
    g->adv = adv * sc;
    int x0, y0, x1, y1;
    stbtt_GetGlyphBitmapBox(info, g->gi, sc, sc, &x0, &y0, &x1, &y1);
    g->x0 = (int16_t)x0;
    g->y0 = (int16_t)y0;
    g->w = (int16_t)(x1 - x0);
    g->h = (int16_t)(y1 - y0);
    if (g->w > 0 && g->h > 0 && g->w < 512 && g->h < 512) {
        g->alpha = malloc((size_t)g->w * (size_t)g->h);
        if (g->alpha) {
            stbtt_MakeGlyphBitmap(info, g->alpha, g->w, g->h, g->w, sc, sc, g->gi);
            st_glyphs++;
        }
    }
}

/* key: a code point, or GID_KEY(face, gi) for a glyph a shaper chose. */
static struct glyph *glyph(struct text_font *f, uint32_t cp)
{
    uint32_t h = (cp * 2654435761u) % CACHE_SLOTS;
    for (int probe = 0; probe < CACHE_SLOTS; probe++) {
        struct glyph *g = &f->cache[(h + (uint32_t)probe) % CACHE_SLOTS];
        if (g->cp == cp) {
            st_hits++;
            return g;
        }
        if (g->cp == 0) {
            st_misses++;
            g->cp = cp;
            if (cp & 0x40000000u) {
                g->face = (uint8_t)((cp >> 16) & 0xFF);
                g->gi = (int)(cp & 0xFFFF);
            } else {
                g->face = (uint8_t)face_for(f, cp, &g->gi);
            }
            raster(f, g);
            return g;
        }
    }
    /* Cache full (more than CACHE_SLOTS distinct code points): evict all. */
    for (int i = 0; i < CACHE_SLOTS; i++) {
        free(f->cache[i].alpha);
        f->cache[i] = (struct glyph){ 0 };
    }
    return glyph(f, cp);
}

static void blit_glyph(struct surface *s, const struct glyph *g, int32_t x, int32_t base, uint32_t c)
{
    if (!g->alpha || !s)
        return;
    int32_t gx = x + g->x0, gy = base + g->y0;
    struct rect r = rect_intersect(s->clip, rect_make(gx, gy, g->w, g->h));
    for (int32_t y = r.y; y < r.y + r.h; y++) {
        const uint8_t *a = g->alpha + (size_t)(y - gy) * (size_t)g->w + (size_t)(r.x - gx);
        uint32_t *p = s->px + (size_t)y * (size_t)s->stride + (size_t)r.x;
        for (int32_t i = 0; i < r.w; i++)
            if (a[i])
                p[i] = blend_lin(p[i], c, a[i]);
    }
}

static bool is_complex(const char *t, size_t n);
static int32_t run_complex(struct surface *s, struct text_font *f, int32_t x, int32_t y, const char *t, size_t n,
                           uint32_t c);

/* Draws or measures; returns the advance. */
static int32_t run(struct surface *s, const struct text_font *cf, int32_t x, int32_t y, const char *t, size_t n,
                   uint32_t c)
{
    struct text_font *f = (struct text_font *)cf;
    setup(f);
    if (!f->bitmap && is_complex(t, n))
        return run_complex(s, f, x, y, t, n, c); /* 1.6 */
    if (f->bitmap) {
        /* Bitmap fallback: ASCII only, one cell per code point. */
        int32_t adv = 0;
        for (size_t i = 0; i < n;) {
            size_t len;
            uint32_t cp = utf8_decode(t + i, n - i, &len);
            char ch = cp >= 32 && cp < 127 ? (char)cp : '?';
            if (s)
                draw_text_n(s, f->bmp, x + adv, y, &ch, 1, c);
            adv += f->bmp->width;
            i += len;
        }
        return adv;
    }
    stbtt_fontinfo *info = &faces[f->face].info;
    float pen = 0;
    int prev = -1;
    int32_t base = y + f->ascent;
    for (size_t i = 0; i < n;) {
        size_t len;
        uint32_t cp = utf8_decode(t + i, n - i, &len);
        i += len;
        if (cp == '\t')
            cp = ' ';
        if (cp < 32)
            continue;
        struct glyph *g = glyph(f, cp);
        if (prev >= 0 && f->face != 2 && g->face == f->face)
            pen += stbtt_GetGlyphKernAdvance(info, prev, g->gi) * f->scale;
        if (s) {
            int32_t gx = x + (int32_t)lroundf(pen);
            if (f->face == 2 && g->face != f->face) /* 1.6: a fallback glyph is centred in its cells */
                gx += (int32_t)lroundf(((float)(f->cell * text_cp_cells(cp)) - g->adv) / 2);
            blit_glyph(s, g, gx, base, c);
        }
        /* 1.6: a wide (CJK) glyph in the monospaced face takes two cells. */
        pen += f->face == 2 ? (float)(f->cell * text_cp_cells(cp)) : g->adv;
        prev = g->face == f->face ? g->gi : -1;
    }
    return (int32_t)lroundf(pen);
}

int32_t text_draw(struct surface *s, const struct text_font *f, int32_t x, int32_t y, const char *t, uint32_t c)
{
    return run(s, f, x, y, t, strlen(t), c);
}

int32_t text_draw_n(struct surface *s, const struct text_font *f, int32_t x, int32_t y, const char *t, size_t n,
                    uint32_t c)
{
    return run(s, f, x, y, t, n, c);
}

int32_t text_draw_cp(struct surface *s, const struct text_font *f, int32_t x, int32_t y, uint32_t cp, uint32_t c)
{
    char b[4];
    size_t n = utf8_encode(cp, b);
    return run(s, f, x, y, b, n, c);
}

int32_t text_width(const struct text_font *f, const char *t) { return run(NULL, f, 0, 0, t, strlen(t), 0); }
int32_t text_width_n(const struct text_font *f, const char *t, size_t n) { return run(NULL, f, 0, 0, t, n, 0); }

void text_draw_fit(struct surface *s, const struct text_font *f, int32_t x, int32_t y, const char *t, int32_t max_w,
                   uint32_t c)
{
    size_t n = strlen(t);
    if (text_width_n(f, t, n) <= max_w) {
        run(s, f, x, y, t, n, c);
        return;
    }
    const char *ell = "\xE2\x80\xA6"; /* U+2026 */
    int32_t ew = text_width(f, ell);
    size_t k = text_fit(f, t, n, max_w - ew, false);
    int32_t w = run(s, f, x, y, t, k, c);
    run(s, f, x + w, y, ell, 3, c);
}

size_t text_fit(const struct text_font *f, const char *t, size_t n, int32_t max_w, bool words)
{
    size_t last_space = 0, i = 0;
    while (i < n) {
        size_t next = utf8_next(t, n, i);
        if (text_width_n(f, t, next) > max_w)
            break;
        if (t[i] == ' ')
            last_space = next;
        i = next;
    }
    if (i < n && words && last_space)
        return last_space;
    return i;
}

static int32_t complex_offset(struct text_font *f, const char *t, size_t n, size_t i);
static size_t complex_index_at(struct text_font *f, const char *t, size_t n, int32_t x);

int32_t text_offset(const struct text_font *f, const char *t, size_t n, size_t i)
{
    setup((struct text_font *)f);
    if (!f->bitmap && is_complex(t, n))
        return complex_offset((struct text_font *)f, t, n, i < n ? i : n); /* 1.6: visual caret position */
    return text_width_n(f, t, i < n ? i : n);
}

size_t text_index_at(const struct text_font *f, const char *t, size_t n, int32_t x)
{
    setup((struct text_font *)f);
    if (!f->bitmap && is_complex(t, n))
        return complex_index_at((struct text_font *)f, t, n, x); /* 1.6 */
    size_t i = 0;
    int32_t prev = 0;
    while (i < n) {
        size_t next = utf8_next(t, n, i);
        int32_t w = text_width_n(f, t, next);
        if (x < (prev + w) / 2)
            return i;
        prev = w;
        i = next;
    }
    return n;
}

int32_t text_wrap(struct surface *s, const struct text_font *f, int32_t x, int32_t y, int32_t w, int32_t line_h,
                  const char *t, uint32_t c)
{
    while (*t) {
        const char *nl = strchr(t, '\n');
        size_t len = nl ? (size_t)(nl - t) : strlen(t);
        size_t off = 0;
        if (len == 0)
            y += line_h;
        while (off < len) {
            size_t k = text_fit(f, t + off, len - off, w, true);
            if (k == 0)
                k = utf8_next(t + off, len - off, 0); /* one code point even if too wide */
            size_t draw = k;
            while (draw > 0 && t[off + draw - 1] == ' ')
                draw--;
            if (s)
                run(s, f, x, y, t + off, draw, c);
            y += line_h;
            off += k;
            while (off < len && t[off] == ' ')
                off++;
        }
        if (!nl)
            break;
        t = nl + 1;
    }
    return y;
}

void text_stats(uint64_t *hits, uint64_t *misses, uint64_t *glyphs)
{
    *hits = st_hits;
    *misses = st_misses;
    *glyphs = st_glyphs;
}

/* ==== 1.6: complex text ===========================================================
 *
 * Text with right-to-left characters, joining scripts (Arabic), Indic or
 * Thai, or combining marks goes through this path; everything else keeps
 * the 0.7 path above (so Latin rendering, and the 0.7 golden images, are
 * unchanged: decision D-1.6-2).
 *
 *   1. decode UTF-8; resolve bidi levels (UAX #9, auto paragraph direction)
 *      and reorder the line (L1, L2)
 *   2. split the logical text into runs of one level and one face (font
 *      fallback per character; marks stay with their base)
 *   3. shape each run with HarfBuzz (direction from the level, script and
 *      language guessed per run), the whole string as context
 *   4. lay the runs out in visual order; glyphs are rasterized by glyph id
 *      through the same cache (GID_KEY) and blended like any other glyph.
 */

#define CX_MAX_CP 2048 /* longer strings fall back to the simple path */
#define CX_MAX_GLYPHS 4096

struct lglyph {
    struct glyph *g;
    int32_t x, dy;        /* pen position (pixels from the start), vertical offset */
    int32_t x0, x1;       /* the glyph's advance box */
    uint32_t cluster;     /* byte offset of its cluster */
    bool rtl;
};

static struct lglyph lay[CX_MAX_GLYPHS];
static size_t nlay;
static uint32_t cx_cp[CX_MAX_CP], cx_order[CX_MAX_CP], cx_off[CX_MAX_CP + 1];
static uint8_t cx_lev[CX_MAX_CP], cx_face[CX_MAX_CP];
static int32_t cx_width;
static uint64_t st_shaped;

static bool cp_complex(uint32_t cp)
{
    return (cp >= 0x0300 && cp <= 0x036F) ||   /* combining diacritics */
           (cp >= 0x0590 && cp <= 0x08FF) ||   /* Hebrew, Arabic, Syriac, Thaana, NKo, ... */
           (cp >= 0x0900 && cp <= 0x0EFF) ||   /* Indic, Sinhala, Thai, Lao */
           cp == 0x200C || cp == 0x200D || cp == 0x200E || cp == 0x200F ||
           (cp >= 0x202A && cp <= 0x202E) || (cp >= 0x2066 && cp <= 0x2069) ||
           (cp >= 0xFB1D && cp <= 0xFDFF) || (cp >= 0xFE70 && cp <= 0xFEFF) ||
           (cp >= 0x10800 && cp <= 0x10FFF) || (cp >= 0x1E800 && cp <= 0x1EFFF);
}

static bool is_complex(const char *t, size_t n)
{
    size_t i = 0;
    while (i < n && (uint8_t)t[i] < 0x80)
        i++;
    while (i < n) {
        size_t len;
        uint32_t cp = utf8_decode(t + i, n - i, &len);
        if (cp_complex(cp))
            return true;
        i += len;
    }
    return false;
}

int text_cp_cells(uint32_t cp)
{
    /* East Asian Wide and Fullwidth (the ranges that matter for the faces
     * shipped): Hangul Jamo, CJK radicals..Yi, Hangul syllables, CJK
     * compatibility, vertical and full-width forms, the supplementary
     * ideographic planes. */
    if ((cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0x303E) || (cp >= 0x3041 && cp <= 0x33FF) ||
        (cp >= 0x3400 && cp <= 0x4DBF) || (cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0xA000 && cp <= 0xA4CF) ||
        (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFE30 && cp <= 0xFE4F) ||
        (cp >= 0xFF00 && cp <= 0xFF60) || (cp >= 0xFFE0 && cp <= 0xFFE6) || (cp >= 0x20000 && cp <= 0x3FFFD))
        return 2;
    return 1;
}

static hb_font_t *face_hb(int fi)
{
    struct face *fc = &faces[fi];
    if (!fc->hb && fc->ok) {
        hb_blob_t *blob = hb_blob_create((const char *)fc->data, (unsigned)fc->len, HB_MEMORY_MODE_READONLY, NULL,
                                         NULL);
        hb_face_t *face = hb_face_create(blob, 0);
        fc->hb = hb_font_create(face);
        hb_face_destroy(face);
        hb_blob_destroy(blob);
    }
    return fc->hb;
}

/* Lays out t[0..n) into lay[]; returns false if the text is too long. */
static bool layout(struct text_font *f, const char *t, size_t n)
{
    size_t m = 0;
    for (size_t i = 0; i < n;) {
        if (m >= CX_MAX_CP)
            return false;
        size_t len;
        cx_off[m] = (uint32_t)i;
        cx_cp[m] = utf8_decode(t + i, n - i, &len);
        i += len;
        m++;
    }
    cx_off[m] = (uint32_t)n;
    int para = 0;
    if (bidi_needed(cx_cp, m)) {
        para = bidi_resolve(cx_cp, m, BIDI_DIR_AUTO, cx_lev);
        if (para < 0)
            return false;
        bidi_reorder_line(cx_cp, m, para, cx_lev, cx_order, false);
    } else {
        memset(cx_lev, 0, m);
    }
    /* Faces: marks (and joiners) stay with the preceding character. */
    for (size_t k = 0; k < m; k++) {
        uint8_t bc = bidi_class_of(cx_cp[k]);
        int gi;
        if (k > 0 && (bc == BIDI_NSM || cx_cp[k] == 0x200C || cx_cp[k] == 0x200D))
            cx_face[k] = cx_face[k - 1];
        else
            cx_face[k] = (uint8_t)face_for(f, cx_cp[k] == '\t' ? ' ' : cx_cp[k], &gi);
    }
    /* Logical runs of one level and one face, then their visual order:
     * walk the characters in visual order and emit each run when its first
     * character in that order is reached. */
    struct { size_t a, b; } runs[256];
    size_t nruns = 0;
    for (size_t k = 0; k < m;) {
        size_t e = k + 1;
        while (e < m && cx_lev[e] == cx_lev[k] && cx_face[e] == cx_face[k])
            e++;
        if (nruns == 256)
            return false;
        runs[nruns].a = k;
        runs[nruns].b = e;
        nruns++;
        k = e;
    }
    size_t vis[256], nvis = 0;
    if (nruns == 1) {
        vis[nvis++] = 0;
    } else {
        /* L2 on runs: reverse sequences at each level from the highest to
         * the lowest odd level. */
        uint8_t hi = 0, lo = 0xFF;
        for (size_t r = 0; r < nruns; r++) {
            vis[r] = r;
            uint8_t l = cx_lev[runs[r].a];
            if (l > hi)
                hi = l;
            if ((l & 1) && l < lo)
                lo = l;
        }
        nvis = nruns;
        for (int l = hi; lo != 0xFF && l >= (int)lo; l--)
            for (size_t k = 0; k < nvis;) {
                if (cx_lev[runs[vis[k]].a] < l) {
                    k++;
                    continue;
                }
                size_t e = k;
                while (e < nvis && cx_lev[runs[vis[e]].a] >= l)
                    e++;
                for (size_t a = k, b = e - 1; a < b; a++, b--) {
                    size_t tmp = vis[a];
                    vis[a] = vis[b];
                    vis[b] = tmp;
                }
                k = e;
            }
    }
    nlay = 0;
    float pen = 0;
    hb_buffer_t *buf = hb_buffer_create();
    for (size_t v = 0; v < nvis; v++) {
        size_t a = runs[vis[v]].a, b = runs[vis[v]].b;
        int fi = cx_face[a];
        bool rtl = cx_lev[a] & 1;
        hb_font_t *hf = face_hb(fi);
        float sc = face_scale(f, fi);
        hb_buffer_clear_contents(buf);
        hb_buffer_add_utf8(buf, t, (int)n, cx_off[a], (int)(cx_off[b] - cx_off[a]));
        hb_buffer_set_direction(buf, rtl ? HB_DIRECTION_RTL : HB_DIRECTION_LTR);
        hb_buffer_guess_segment_properties(buf);
        if (!hf)
            continue;
        hb_shape(hf, buf, NULL, 0);
        st_shaped++;
        unsigned gn = 0;
        hb_glyph_info_t *gi = hb_buffer_get_glyph_infos(buf, &gn);
        hb_glyph_position_t *gp = hb_buffer_get_glyph_positions(buf, NULL);
        for (unsigned k = 0; k < gn && nlay < CX_MAX_GLYPHS; k++) {
            struct lglyph *L = &lay[nlay++];
            L->g = glyph(f, GID_KEY(fi, gi[k].codepoint & 0xFFFF));
            int32_t x0 = (int32_t)lroundf(pen);
            L->x = (int32_t)lroundf(pen + gp[k].x_offset * sc);
            L->dy = -(int32_t)lroundf(gp[k].y_offset * sc);
            pen += gp[k].x_advance * sc;
            L->x0 = x0;
            L->x1 = (int32_t)lroundf(pen);
            L->cluster = gi[k].cluster;
            L->rtl = rtl;
        }
    }
    hb_buffer_destroy(buf);
    cx_width = (int32_t)lroundf(pen);
    return true;
}

static int32_t run_complex(struct surface *s, struct text_font *f, int32_t x, int32_t y, const char *t, size_t n,
                           uint32_t c)
{
    if (!layout(f, t, n)) {
        /* Too long for the layout buffers: draw it without shaping. */
        int32_t adv = 0;
        for (size_t i = 0; i < n;) {
            size_t len;
            uint32_t cp = utf8_decode(t + i, n - i, &len);
            struct glyph *g = glyph(f, cp < 32 ? ' ' : cp);
            if (s)
                blit_glyph(s, g, x + adv, y + f->ascent, c);
            adv += (int32_t)lroundf(g->adv);
            i += len;
        }
        return adv;
    }
    if (s)
        for (size_t k = 0; k < nlay; k++)
            blit_glyph(s, lay[k].g, x + lay[k].x, y + f->ascent + lay[k].dy, c);
    return cx_width;
}

/* Byte range [a, b) of the cluster glyph k belongs to. */
static void cluster_range(size_t k, size_t n, uint32_t *a, uint32_t *b)
{
    *a = lay[k].cluster;
    uint32_t end = (uint32_t)n;
    for (size_t j = 0; j < nlay; j++)
        if (lay[j].cluster > *a && lay[j].cluster < end)
            end = lay[j].cluster;
    *b = end;
}

static int32_t complex_offset(struct text_font *f, const char *t, size_t n, size_t i)
{
    if (!layout(f, t, n))
        return text_width_n(f, t, i);
    if (nlay == 0)
        return 0;
    for (size_t k = 0; k < nlay; k++) {
        uint32_t a, b;
        cluster_range(k, n, &a, &b);
        if (i < a || i >= b)
            continue;
        /* Inside a cluster (a ligature): interpolate by bytes. */
        int32_t w = lay[k].x1 - lay[k].x0;
        int32_t part = (int32_t)((int64_t)w * (int64_t)(i - a) / (int64_t)(b - a));
        return lay[k].rtl ? lay[k].x1 - part : lay[k].x0 + part;
    }
    /* i == n: after the logically last character. */
    size_t last = 0;
    for (size_t k = 0; k < nlay; k++)
        if (lay[k].cluster >= lay[last].cluster)
            last = k;
    return lay[last].rtl ? lay[last].x0 : lay[last].x1;
}

static size_t complex_index_at(struct text_font *f, const char *t, size_t n, int32_t x)
{
    if (!layout(f, t, n) || nlay == 0)
        return 0;
    /* The caret boundary nearest to x among every glyph's two edges. */
    size_t best = 0;
    int32_t best_d = INT32_MAX;
    for (size_t k = 0; k < nlay; k++) {
        uint32_t a, b;
        cluster_range(k, n, &a, &b);
        int32_t left = lay[k].x0, right = lay[k].x1;
        size_t at_left = lay[k].rtl ? b : a, at_right = lay[k].rtl ? a : b;
        int32_t dl = x > left ? x - left : left - x, dr = x > right ? x - right : right - x;
        if (dl < best_d) {
            best_d = dl;
            best = at_left;
        }
        if (dr < best_d) {
            best_d = dr;
            best = at_right;
        }
    }
    return best > n ? n : best;
}

bool text_is_rtl(const char *t, size_t n)
{
    size_t m = 0;
    for (size_t i = 0; i < n && m < CX_MAX_CP;) {
        size_t len;
        uint32_t cp = utf8_decode(t + i, n - i, &len);
        uint8_t bc = bidi_class_of(cp);
        if (bc == BIDI_L)
            return false;
        if (bc == BIDI_R || bc == BIDI_AL)
            return true;
        i += len;
        m++;
    }
    return false;
}

void text_shape_stats(uint64_t *runs) { *runs = st_shaped; }

bool text_needs_shaping(const char *t, size_t n) { return is_complex(t, n); }
