/* 0.9d: a bounds check for TrueType/OpenType font files, run before the
 * data is handed to stb_truetype. stb_truetype trusts its input and reads
 * out of bounds on a malformed font (found by the font fuzzer); this
 * validator rejects such files first, so the display server never passes
 * stb a font whose table directory or any table record points outside the
 * file. Portable and host-tested; the font fuzzer gates stb on it. */
#include "graphics/font.h"

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

/* Checks one sfnt table directory at offset `base`. */
static bool check_sfnt(const uint8_t *d, size_t len, uint32_t base)
{
    if (base > len || len - base < 12)
        return false;
    uint32_t tag = rd32(d + base);
    if (tag != 0x00010000u && tag != 0x74727565u /* 'true' */ && tag != 0x4F54544Fu /* 'OTTO' */)
        return false;
    uint16_t num = rd16(d + base + 4);
    if (num == 0 || num > 4096)
        return false;
    uint64_t dir = (uint64_t)base + 12;
    if (dir + (uint64_t)num * 16 > len)
        return false;
    bool have_required = false;
    for (uint16_t i = 0; i < num; i++) {
        const uint8_t *rec = d + dir + (uint64_t)i * 16;
        uint32_t ttag = rd32(rec);
        uint32_t off = rd32(rec + 8), tlen = rd32(rec + 12);
        if ((uint64_t)off + tlen > len)
            return false;
        if (ttag == 0x676C7966u /* glyf */ || ttag == 0x43464620u /* 'CFF ' */)
            have_required = true;
    }
    return have_required;
}

bool font_file_ok(const uint8_t *data, size_t len)
{
    if (!data || len < 12)
        return false;
    uint32_t tag = rd32(data);
    if (tag == 0x74746366u) { /* 'ttcf': a collection */
        if (len < 16)
            return false;
        uint32_t n = rd32(data + 8);
        if (n == 0 || n > 256 || 12 + (uint64_t)n * 4 > len)
            return false;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t off = rd32(data + 12 + i * 4);
            if (!check_sfnt(data, len, off))
                return false;
        }
        return true;
    }
    return check_sfnt(data, len, 0);
}
