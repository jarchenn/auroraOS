/* 1.6: fuzz the font loader as user/gui/common/text.c drives it: the
 * sfnt check (font_sfnt_ok), stb_truetype initialization, HarfBuzz face,
 * font and shaping of Latin, Arabic and Japanese text, then glyph metrics
 * and rasterization by the glyph ids HarfBuzz chose (bounded to 511 px,
 * as text.c does). */
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <hb.h>
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_assert(x) ((void)0)
#include "stb_truetype.h"
#include "gui/fontcheck.h"

static const char *const texts[] = {
    "Aa fi 123",
    "\xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7 \xD8\xA8\xD8\xA7\xD9\x84\xD8\xB9\xD8\xA7\xD9\x84\xD9\x85",
    "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E\xE3\x81\xAE",
};

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 12 || size > (4u << 20))
        return 0;
    if (!font_sfnt_ok(data, size))
        return 0;
    stbtt_fontinfo info;
    int off = stbtt_GetFontOffsetForIndex(data, 0);
    if (off < 0 || !stbtt_InitFont(&info, data, off))
        return 0;
    hb_blob_t *blob = hb_blob_create((const char *)data, (unsigned)size, HB_MEMORY_MODE_READONLY, NULL, NULL);
    hb_face_t *face = hb_face_create(blob, 0);
    hb_font_t *font = hb_font_create(face);
    float scale = stbtt_ScaleForPixelHeight(&info, 16.0f);
    hb_buffer_t *buf = hb_buffer_create();
    for (size_t t = 0; t < sizeof texts / sizeof texts[0]; t++) {
        hb_buffer_clear_contents(buf);
        hb_buffer_add_utf8(buf, texts[t], -1, 0, -1);
        hb_buffer_guess_segment_properties(buf);
        hb_shape(font, buf, NULL, 0);
        unsigned n = 0;
        hb_glyph_info_t *gi = hb_buffer_get_glyph_infos(buf, &n);
        for (unsigned k = 0; k < n && k < 16; k++) {
            int g = (int)(gi[k].codepoint & 0xFFFF);
            if (!font_glyph_ok(data, size, g))
                continue;
            int adv, lsb, x0, y0, x1, y1;
            stbtt_GetGlyphHMetrics(&info, g, &adv, &lsb);
            stbtt_GetGlyphBitmapBox(&info, g, scale, scale, &x0, &y0, &x1, &y1);
            int w = x1 - x0, h = y1 - y0;
            if (w > 0 && h > 0 && w < 512 && h < 512) {
                unsigned char *px = malloc((size_t)w * (size_t)h);
                if (px)
                    stbtt_MakeGlyphBitmap(&info, px, w, h, w, scale, scale, g);
                free(px);
            }
        }
    }
    hb_buffer_destroy(buf);
    hb_font_destroy(font);
    hb_face_destroy(face);
    hb_blob_destroy(blob);
    return 0;
}
