/* 1.6: the font validation gate (user/gui/common/fontcheck.c): every
 * glyph of the shipped fonts (DejaVu Sans, Sans Bold, Sans Mono, the
 * Noto Sans CJK JP subset) passes, and damaged copies (cut tables, loca
 * pointing outside glyf, a cmap subtable running past its table, glyph ids
 * past numGlyphs) are refused. */
#include "harness.h"
#include "gui/fontcheck.h"
#include <stdlib.h>

const char *t_suite = "fontcheck";

static uint8_t *load(const char *rel, size_t *n)
{
    char path[1024];
    const char *f = __FILE__;
    const char *cut = strstr(f, "tests");
    snprintf(path, sizeof path, "%.*s%s", (int)(cut ? cut - f : 0), f, rel);
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return NULL;
    fseek(fp, 0, SEEK_END);
    long len = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *d = malloc((size_t)len);
    if (d && fread(d, 1, (size_t)len, fp) != (size_t)len) {
        free(d);
        d = NULL;
    }
    fclose(fp);
    *n = (size_t)len;
    return d;
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static bool table(const uint8_t *d, const char *tag, uint32_t *off, uint32_t *len)
{
    uint16_t num = rd16(d + 4);
    for (uint16_t i = 0; i < num; i++)
        if (!memcmp(d + 12 + i * 16, tag, 4)) {
            *off = rd32(d + 12 + i * 16 + 8);
            *len = rd32(d + 12 + i * 16 + 12);
            return true;
        }
    return false;
}

static void every_glyph(const char *rel)
{
    size_t n = 0;
    uint8_t *d = load(rel, &n);
    CHECK(d != NULL);
    if (!d)
        return;
    CHECK(font_sfnt_ok(d, n));
    uint32_t off, len;
    CHECK(table(d, "maxp", &off, &len));
    int glyphs = rd16(d + off + 4), bad = 0;
    for (int g = 0; g < glyphs; g++)
        bad += !font_glyph_ok(d, n, g);
    printf("  %s: %d glyphs, %d refused\n", rel, glyphs, bad);
    CHECK_EQ(bad, 0);
    CHECK(!font_glyph_ok(d, n, glyphs));
    CHECK(!font_glyph_ok(d, n, -1));
    /* Truncated: the table directory points past the end. */
    CHECK(!font_sfnt_ok(d, n / 2));
    CHECK(!font_sfnt_ok(d, 11));
    free(d);
}

TEST(shipped_fonts)
{
    every_glyph("third_party/dejavu-2.37/ttf/DejaVuSans.ttf");
    every_glyph("third_party/dejavu-2.37/ttf/DejaVuSans-Bold.ttf");
    every_glyph("third_party/dejavu-2.37/ttf/DejaVuSansMono.ttf");
    every_glyph("build/cjk/NotoSansCJKjp-Aurora.otf");
    /* the copies in the image: hints dropped, same glyphs (tools/cjkfont.py) */
    every_glyph("build/fonts/DejaVuSans.ttf");
    every_glyph("build/fonts/DejaVuSans-Bold.ttf");
    every_glyph("build/fonts/DejaVuSansMono.ttf");
}

TEST(damaged)
{
    size_t n = 0;
    uint8_t *d = load("third_party/dejavu-2.37/ttf/DejaVuSans.ttf", &n);
    CHECK(d != NULL);
    if (!d)
        return;
    uint32_t off = 0, len = 0, goff = 0, glen = 0;
    /* loca entry of glyph 36 pointing past glyf */
    CHECK(table(d, "loca", &off, &len) && table(d, "glyf", &goff, &glen));
    uint8_t *copy = malloc(n);
    memcpy(copy, d, n);
    int lf = (int16_t)rd16(d + (table(d, "head", &off, &len), off) + 50);
    CHECK(table(d, "loca", &off, &len));
    uint8_t *e = copy + off + (lf ? 37 * 4 : 37 * 2);
    if (lf) {
        e[0] = 0x7F;
        e[1] = e[2] = e[3] = 0xFF;
    } else {
        e[0] = e[1] = 0xFF;
    }
    CHECK(!font_glyph_ok(copy, n, 36));
    CHECK(font_glyph_ok(copy, n, 40));
    /* A simple glyph whose point count is inflated past its data. */
    memcpy(copy, d, n);
    uint32_t a = lf ? rd32(d + off + 36 * 4) : rd16(d + off + 36 * 2) * 2u;
    uint8_t *g = copy + goff + a;
    int16_t nc = (int16_t)rd16(g);
    CHECK(nc > 0);
    g[10 + (nc - 1) * 2] = 0x7F; /* last end point -> 0x7Fxx */
    CHECK(!font_glyph_ok(copy, n, 36));
    /* cmap: a subtable offset past the table */
    memcpy(copy, d, n);
    CHECK(table(d, "cmap", &off, &len));
    uint8_t *sub = copy + off + 4 + 4;
    sub[0] = 0x7F;
    CHECK(!font_sfnt_ok(copy, n));
    /* hhea numberOfHMetrics larger than numGlyphs */
    memcpy(copy, d, n);
    CHECK(table(d, "hhea", &off, &len));
    copy[off + 34] = 0xFF;
    copy[off + 35] = 0xFF;
    CHECK(!font_sfnt_ok(copy, n));
    /* unitsPerEm = 0 */
    memcpy(copy, d, n);
    CHECK(table(d, "head", &off, &len));
    copy[off + 18] = copy[off + 19] = 0;
    CHECK(!font_sfnt_ok(copy, n));
    free(copy);
    free(d);
}

void run_tests(void)
{
    RUN(shipped_fonts);
    RUN(damaged);
}
