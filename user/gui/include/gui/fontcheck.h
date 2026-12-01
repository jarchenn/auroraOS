#ifndef AURORA_GUI_FONTCHECK_H
#define AURORA_GUI_FONTCHECK_H
/* 1.6: structural validation of TrueType/OpenType files before
 * stb_truetype reads them (stb_truetype trusts its input; HarfBuzz does
 * its own checking). text.c loads only fonts that pass font_sfnt_ok and
 * rasterizes only glyphs that pass font_glyph_ok; the font fuzzer
 * (tools/fuzz/harness/fuzz_otfont.c) runs the same gates. Portable C. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Table directory inside the file; head, hhea, maxp, hmtx and cmap present
 * and large enough; hmtx covering every glyph; every cmap subtable inside
 * cmap; for glyf fonts, loca inside its table, monotonic and inside glyf. */
bool font_sfnt_ok(const uint8_t *data, size_t len);
/* Glyph `gid` exists and, for glyf outlines, its contours, flags and
 * coordinates (and those of composite components, at most 8 levels) lie
 * inside the glyph's data. CFF glyphs are bounds-checked by stb_truetype's
 * own buffer reader. */
bool font_glyph_ok(const uint8_t *data, size_t len, int gid);

#endif
