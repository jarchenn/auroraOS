/* Font file validation (gui/fontcheck.h). */
#include "gui/fontcheck.h"

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

struct table {
    uint32_t off, len;
    bool present;
};

struct font {
    const uint8_t *d;
    size_t n;
    struct table head, hhea, maxp, hmtx, cmap, loca, glyf, cff;
    uint16_t nglyphs, nlong;
    int loca_long;
    uint32_t cff_glyphs; /* CharStrings count */
};

#define TAG(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

static bool parse(struct font *f, const uint8_t *d, size_t n)
{
    *f = (struct font){ 0 };
    f->d = d;
    f->n = n;
    if (!d || n < 12)
        return false;
    uint32_t base = 0;
    if (rd32(d) == TAG('t', 't', 'c', 'f')) { /* a collection: the first font, as text.c uses */
        if (n < 16 || rd32(d + 8) == 0)
            return false;
        base = rd32(d + 12);
        if (base > n || n - base < 12)
            return false;
    }
    uint32_t ver = rd32(d + base);
    if (ver != 0x00010000u && ver != TAG('t', 'r', 'u', 'e') && ver != TAG('O', 'T', 'T', 'O'))
        return false;
    uint16_t num = rd16(d + base + 4);
    if (num == 0 || num > 512 || (uint64_t)base + 12 + (uint64_t)num * 16 > n)
        return false;
    for (uint16_t i = 0; i < num; i++) {
        const uint8_t *r = d + base + 12 + (size_t)i * 16;
        uint32_t tag = rd32(r), off = rd32(r + 8), len = rd32(r + 12);
        if ((uint64_t)off + len > n)
            return false;
        struct table t = { off, len, true }, *slot = NULL;
        switch (tag) {
        case TAG('h', 'e', 'a', 'd'): slot = &f->head; break;
        case TAG('h', 'h', 'e', 'a'): slot = &f->hhea; break;
        case TAG('m', 'a', 'x', 'p'): slot = &f->maxp; break;
        case TAG('h', 'm', 't', 'x'): slot = &f->hmtx; break;
        case TAG('c', 'm', 'a', 'p'): slot = &f->cmap; break;
        case TAG('l', 'o', 'c', 'a'): slot = &f->loca; break;
        case TAG('g', 'l', 'y', 'f'): slot = &f->glyf; break;
        case TAG('C', 'F', 'F', ' '): slot = &f->cff; break;
        default: break;
        }
        /* The first of duplicate tables wins, as in stb_truetype's lookup. */
        if (slot && !slot->present)
            *slot = t;
    }
    if (!f->head.present || f->head.len < 54 || !f->hhea.present || f->hhea.len < 36 || !f->maxp.present ||
        f->maxp.len < 6 || !f->hmtx.present || !f->cmap.present || f->cmap.len < 4)
        return false;
    if (rd16(d + f->head.off + 18) == 0) /* unitsPerEm: the scale divides by it */
        return false;
    f->nglyphs = rd16(d + f->maxp.off + 4);
    f->nlong = rd16(d + f->hhea.off + 34);
    f->loca_long = (int16_t)rd16(d + f->head.off + 50) != 0;
    if (f->nglyphs == 0 || f->nlong == 0 || f->nlong > f->nglyphs)
        return false;
    if ((uint64_t)f->nlong * 4 + ((uint64_t)f->nglyphs - f->nlong) * 2 > f->hmtx.len)
        return false;
    bool glyf = f->glyf.present && f->loca.present;
    if (!glyf && !f->cff.present)
        return false;
    return true;
}

static bool cmap_ok(const struct font *f)
{
    const uint8_t *c = f->d + f->cmap.off;
    uint32_t clen = f->cmap.len;
    uint16_t nsub = rd16(c + 2);
    if (4 + (uint64_t)nsub * 8 > clen)
        return false;
    for (uint16_t i = 0; i < nsub; i++) {
        uint32_t off = rd32(c + 4 + (size_t)i * 8 + 4);
        if (off > clen || clen - off < 4)
            return false;
        const uint8_t *s = c + off;
        uint32_t room = clen - off;
        uint16_t fmt = rd16(s);
        uint32_t slen;
        if (fmt == 8 || fmt == 10 || fmt == 12 || fmt == 13 || fmt == 14) {
            if (room < 8)
                return false;
            slen = fmt == 14 ? rd32(s + 2) : rd32(s + 4);
        } else {
            slen = rd16(s + 2);
        }
        if (slen > room)
            return false;
        switch (fmt) {
        case 0:
            if (slen < 6 + 256)
                return false;
            break;
        case 4: {
            if (slen < 14)
                return false;
            uint32_t seg2 = rd16(s + 6);
            if (seg2 & 1 || 16 + (uint64_t)seg2 * 4 > slen)
                return false;
            /* idRangeOffset targets: every glyphIndexArray read must be inside. */
            for (uint32_t k = 0; k < seg2; k += 2) {
                uint16_t end = rd16(s + 14 + k), start = rd16(s + 16 + seg2 + k);
                uint16_t ro = rd16(s + 16 + seg2 * 3 + k);
                if (ro && start <= end) {
                    uint64_t first = 16 + (uint64_t)seg2 * 3 + k + ro;
                    uint64_t last = first + ((uint64_t)end - start) * 2;
                    if (last + 2 > slen)
                        return false;
                }
            }
            break;
        }
        case 6: {
            if (slen < 10 || 10 + (uint64_t)rd16(s + 8) * 2 > slen)
                return false;
            break;
        }
        case 12: case 13:
            if (slen < 16 || 16 + (uint64_t)rd32(s + 12) * 12 > slen)
                return false;
            break;
        default:
            break; /* stb_truetype reads only formats 0, 4, 6, 12 and 13 */
        }
    }
    return true;
}

/* Byte range of glyph gid inside glyf (relative to the file). */
static bool glyph_range(const struct font *f, int gid, uint32_t *off, uint32_t *len)
{
    if (gid < 0 || gid >= f->nglyphs)
        return false;
    uint64_t need = (uint64_t)(gid + 2) * (f->loca_long ? 4 : 2);
    if (need > f->loca.len)
        return false;
    const uint8_t *l = f->d + f->loca.off;
    uint32_t a, b;
    if (f->loca_long) {
        a = rd32(l + (size_t)gid * 4);
        b = rd32(l + (size_t)gid * 4 + 4);
    } else {
        a = rd16(l + (size_t)gid * 2) * 2u;
        b = rd16(l + (size_t)gid * 2 + 2) * 2u;
    }
    if (b < a || b > f->glyf.len)
        return false;
    *off = f->glyf.off + a;
    *len = b - a;
    return true;
}

static bool glyf_glyph_ok(const struct font *f, int gid, int depth)
{
    if (depth > 8)
        return false;
    uint32_t off, len;
    if (!glyph_range(f, gid, &off, &len))
        return false;
    if (len == 0)
        return true; /* empty glyph (space) */
    if (len < 10)
        return false;
    const uint8_t *g = f->d + off;
    int16_t nc = (int16_t)rd16(g);
    if (nc >= 0) {
        uint64_t p = 10 + (uint64_t)nc * 2;
        if (p + 2 > len)
            return false;
        uint32_t points = 0, prev_end = 0;
        for (int i = 0; i < nc; i++) {
            uint32_t e = rd16(g + 10 + (size_t)i * 2);
            if (i && e < points - 1)
                return false; /* end points must increase */
            prev_end = points;
            points = e + 1;
        }
        uint16_t il = rd16(g + p);
        p += 2 + il;
        uint64_t xs = 0, ys = 0;
        uint8_t fl = 0;
        for (uint32_t i = 0; i < points;) {
            if (p >= len)
                return false;
            fl = g[p++];
            uint32_t rep = 1;
            if (fl & 8) {
                if (p >= len)
                    return false;
                rep += g[p++];
            }
            if (rep > points - i)
                rep = points - i; /* stb_truetype stops at the last point too */
            uint32_t xb = (fl & 2) ? 1 : (fl & 16) ? 0 : 2, yb = (fl & 4) ? 1 : (fl & 32) ? 0 : 2;
            xs += (uint64_t)xb * rep;
            ys += (uint64_t)yb * rep;
            i += rep;
        }
        /* stb_truetype reads one point past a final one-point contour whose
         * point is off the curve (DejaVu has on-curve ones, which are fine). */
        if (nc > 0 && points - prev_end < 2 && !(fl & 1))
            return false;
        return p + xs + ys <= len;
    }
    /* composite */
    uint64_t p = 10;
    for (int comps = 0; comps < 64; comps++) {
        if (p + 4 > len)
            return false;
        uint16_t fl = rd16(g + p), cg = rd16(g + p + 2);
        /* stb_truetype handles only offset (x, y) components and reads the
         * component's glyph id as signed: anything else misparses there. */
        if (!(fl & 2) || cg >= 0x8000)
            return false;
        p += 4 + ((fl & 1) ? 4 : 2);
        if (fl & 8)
            p += 2;
        else if (fl & 0x40)
            p += 4;
        else if (fl & 0x80)
            p += 8;
        if (p > len || !glyf_glyph_ok(f, cg, depth + 1))
            return false;
        if (!(fl & 0x20))
            return true;
    }
    return false;
}

/* ---- CFF ---------------------------------------------------------------------------
 * stb_truetype reads the CFF table through a buffer it sizes at 512 MiB, so
 * its own bounds checks do not hold there: every structure it follows is
 * checked here against the real table length. */

struct cff {
    const uint8_t *d;
    uint32_t n;
};

/* An INDEX at `pos`: its end and count. */
static bool cff_index(const struct cff *c, uint32_t pos, uint32_t *end, uint32_t *count)
{
    if (pos > c->n || c->n - pos < 2)
        return false;
    uint32_t cnt = rd16(c->d + pos);
    *count = cnt;
    if (cnt == 0) {
        *end = pos + 2;
        return true;
    }
    if (c->n - pos < 3)
        return false;
    uint32_t os = c->d[pos + 2];
    if (os < 1 || os > 4)
        return false;
    uint64_t offs = (uint64_t)pos + 3;
    if (offs + (uint64_t)(cnt + 1) * os > c->n)
        return false;
    uint64_t data = offs + (uint64_t)(cnt + 1) * os - 1; /* offsets are 1-based from here */
    uint32_t prev = 0;
    for (uint32_t i = 0; i <= cnt; i++) {
        uint32_t v = 0;
        for (uint32_t k = 0; k < os; k++)
            v = v << 8 | c->d[offs + (uint64_t)i * os + k];
        if ((i == 0 && v != 1) || v < prev || data + v > c->n)
            return false;
        prev = v;
    }
    *end = (uint32_t)(data + prev);
    return true;
}

static bool cff_item(const struct cff *c, uint32_t pos, uint32_t i, uint32_t *a, uint32_t *b)
{
    uint32_t end, cnt;
    if (!cff_index(c, pos, &end, &cnt) || i >= cnt)
        return false;
    uint32_t os = c->d[pos + 2];
    uint64_t offs = (uint64_t)pos + 3, data = offs + (uint64_t)(cnt + 1) * os - 1;
    uint32_t s = 0, e = 0;
    for (uint32_t k = 0; k < os; k++) {
        s = s << 8 | c->d[offs + (uint64_t)i * os + k];
        e = e << 8 | c->d[offs + (uint64_t)(i + 1) * os + k];
    }
    *a = (uint32_t)(data + s);
    *b = (uint32_t)(data + e);
    return true;
}

/* The integer operands (up to 2, into v) of DICT key `key` in [a, b):
 * returns their count, 0 if the key is absent, -1 if the DICT is damaged. */
static int cff_dict(const struct cff *c, uint32_t a, uint32_t b, int key, int32_t *v)
{
    int32_t ops[48];
    int n = 0;
    for (uint32_t p = a; p < b;) {
        uint8_t b0 = c->d[p];
        if (b0 >= 28) { /* operands, read exactly as stb_truetype skips them */
            int32_t val = 0;
            if (b0 == 31 || b0 == 255) {
                p++; /* reserved: stb_truetype consumes one byte (value 0) */
            } else if (b0 == 30) {
                p++;
                while (p < b && (c->d[p] & 0xF) != 0xF && (c->d[p] >> 4) != 0xF)
                    p++;
                p++;
            } else if (b0 == 28) {
                if (p + 3 > b)
                    return -1;
                val = (int16_t)rd16(c->d + p + 1);
                p += 3;
            } else if (b0 == 29) {
                if (p + 5 > b)
                    return -1;
                val = (int32_t)rd32(c->d + p + 1);
                p += 5;
            } else if (b0 <= 246) {
                val = b0 - 139;
                p++;
            } else {
                if (p + 2 > b)
                    return -1;
                val = b0 <= 250 ? (b0 - 247) * 256 + c->d[p + 1] + 108 : -(b0 - 251) * 256 - c->d[p + 1] - 108;
                p += 2;
            }
            if (n < 48)
                ops[n++] = val;
            continue;
        }
        int op = c->d[p++];
        if (op == 12) {
            if (p >= b)
                return -1;
            op = 0x100 | c->d[p++];
        }
        if (op == key) {
            for (int i = 0; i < n && i < 2; i++)
                v[i] = ops[i];
            return n;
        }
        n = 0;
    }
    return 0;
}

/* A Private DICT (size, offset) and its local Subrs INDEX. */
static bool cff_private(const struct cff *c, int32_t size, int32_t off)
{
    if (size <= 0 || off <= 0)
        return true; /* none: stb_truetype then uses no local subrs */
    if ((uint64_t)off + (uint64_t)size > c->n)
        return false;
    int32_t subrs[2] = { 0, 0 };
    int k = cff_dict(c, (uint32_t)off, (uint32_t)(off + size), 19, subrs);
    if (k < 0)
        return false;
    if (k > 0 && subrs[0] != 0) {
        uint32_t end, cnt;
        if (subrs[0] < 0 || !cff_index(c, (uint32_t)off + (uint32_t)subrs[0], &end, &cnt))
            return false;
    }
    return true;
}

static bool cff_ok(struct font *f)
{
    struct cff c = { f->d + f->cff.off, f->cff.len };
    if (c.n < 4)
        return false;
    uint32_t end, cnt, a, b;
    if (!cff_index(&c, c.d[2], &end, &cnt)) /* Name INDEX after the header */
        return false;
    uint32_t top = end;
    if (!cff_index(&c, top, &end, &cnt) || cnt < 1 || !cff_item(&c, top, 0, &a, &b)) /* Top DICT */
        return false;
    if (!cff_index(&c, end, &end, &cnt)) /* String INDEX */
        return false;
    if (!cff_index(&c, end, &end, &cnt)) /* Global Subrs */
        return false;
    int32_t v[2] = { 0, 0 }, cs = 0, fdarray = 0, fdselect = 0;
    if (cff_dict(&c, a, b, 17, v) > 0)
        cs = v[0];
    v[0] = 2;
    if (cff_dict(&c, a, b, 0x100 | 6, v) > 0 && v[0] != 2)
        return false;
    if (cff_dict(&c, a, b, 0x100 | 36, v) > 0)
        fdarray = v[0];
    if (cff_dict(&c, a, b, 0x100 | 37, v) > 0)
        fdselect = v[0];
    int32_t pv[2] = { 0, 0 };
    if (cff_dict(&c, a, b, 18, pv) < 0 || !cff_private(&c, pv[0], pv[1]))
        return false;
    if (cs <= 0 || !cff_index(&c, (uint32_t)cs, &end, &cnt) || cnt == 0)
        return false;
    f->cff_glyphs = cnt;
    if (fdarray) {
        uint32_t nfd;
        if (fdarray < 0 || fdselect <= 0 || !cff_index(&c, (uint32_t)fdarray, &end, &nfd) || nfd == 0)
            return false;
        for (uint32_t i = 0; i < nfd; i++) {
            if (!cff_item(&c, (uint32_t)fdarray, i, &a, &b))
                return false;
            pv[0] = pv[1] = 0;
            if (cff_dict(&c, a, b, 18, pv) < 0 || !cff_private(&c, pv[0], pv[1]))
                return false;
        }
        uint32_t fs = (uint32_t)fdselect;
        if (fs >= c.n)
            return false;
        uint8_t fmt = c.d[fs];
        if (fmt == 0) {
            if ((uint64_t)fs + 1 + f->nglyphs > c.n)
                return false;
            for (uint32_t g = 0; g < f->nglyphs; g++)
                if (c.d[fs + 1 + g] >= nfd)
                    return false;
        } else if (fmt == 3) {
            if ((uint64_t)fs + 5 > c.n)
                return false;
            uint32_t nr = rd16(c.d + fs + 1);
            if ((uint64_t)fs + 3 + (uint64_t)nr * 3 + 2 > c.n)
                return false;
            for (uint32_t r = 0; r < nr; r++)
                if (c.d[fs + 3 + r * 3 + 2] >= nfd)
                    return false;
        } else {
            return false;
        }
    }
    return true;
}

bool font_sfnt_ok(const uint8_t *data, size_t len)
{
    struct font f;
    if (!parse(&f, data, len) || !cmap_ok(&f))
        return false;
    if (f.cff.present && !cff_ok(&f))
        return false;
    if (f.glyf.present && f.loca.present) {
        if ((uint64_t)(f.nglyphs + 1) * (f.loca_long ? 4 : 2) > f.loca.len)
            return false;
    }
    return true;
}

bool font_glyph_ok(const uint8_t *data, size_t len, int gid)
{
    struct font f;
    if (!parse(&f, data, len))
        return false;
    if (gid < 0 || gid >= f.nglyphs)
        return false;
    if (f.glyf.present && f.loca.present)
        return glyf_glyph_ok(&f, gid, 0);
    if (f.cff.present) /* charstrings are then read through checked buffers */
        return cff_ok(&f) && (uint32_t)gid < f.cff_glyphs;
    return true;
}
