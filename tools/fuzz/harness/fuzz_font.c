/* 0.9d: fuzz the TrueType font parser (stb_truetype, the kernel's font
 * backend). Parses the font tables and rasterizes a couple of glyphs; a
 * crash means a malformed font file could crash the display server. */
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "stb_truetype.h"
#include "graphics/font.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 4 || size > (4u << 20))
        return 0;
    /* The display server runs this check before touching stb_truetype; so
     * does the fuzzer. A font that fails it is never parsed. */
    if (!font_file_ok(data, size))
        return 0;
    int off = stbtt_GetFontOffsetForIndex(data, 0);
    if (off < 0)
        return 0;
    stbtt_fontinfo f;
    if (!stbtt_InitFont(&f, data, off))
        return 0;
    float scale = stbtt_ScaleForPixelHeight(&f, 16.0f);
    for (int cp = 'A'; cp <= 'C'; cp++) {
        int w = 0, h = 0, xo = 0, yo = 0;
        unsigned char *bmp = stbtt_GetCodepointBitmap(&f, 0, scale, cp, &w, &h, &xo, &yo);
        free(bmp);
    }
    int adv = 0, lsb = 0;
    stbtt_GetCodepointHMetrics(&f, 'A', &adv, &lsb);
    return 0;
}
