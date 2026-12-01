/* 1.6: build-time font subsetter (host tool, built by tools/cjkfont.py
 * against the pinned HarfBuzz's own subsetter, harfbuzz-subset.cc).
 *
 *   cjksubset <in.otf> <codepoints.txt> <out.otf>
 *   cjksubset <in.ttf> --all <out.ttf>      (every code point the font maps)
 *
 * codepoints.txt holds one hexadecimal code point per line; --all keeps
 * the whole character set and only drops the hints (integration of
 * 1.6/1.8: the DejaVu fonts, see tools/cjkfont.py). Hinting is
 * dropped (the desktop rasterizes unhinted); everything else the
 * subsetter keeps by default (cmap, CFF, hmtx, GSUB/GPOS closure). */
#include <hb.h>
#include <hb-subset.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    if (argc != 4) {
        fprintf(stderr, "usage: cjksubset in.otf codepoints.txt out.otf\n");
        return 2;
    }
    hb_blob_t *blob = hb_blob_create_from_file_or_fail(argv[1]);
    if (!blob) {
        fprintf(stderr, "cjksubset: cannot read %s\n", argv[1]);
        return 1;
    }
    hb_face_t *face = hb_face_create(blob, 0);
    hb_subset_input_t *in = hb_subset_input_create_or_fail();
    if (!in)
        return 1;
    hb_set_t *uni = hb_subset_input_unicode_set(in);
    unsigned n = 0;
    if (!strcmp(argv[2], "--all")) {
        hb_face_collect_unicodes(face, uni);
        n = hb_set_get_population(uni);
    } else {
        FILE *f = fopen(argv[2], "r");
        if (!f) {
            fprintf(stderr, "cjksubset: cannot read %s\n", argv[2]);
            return 1;
        }
        char line[64];
        while (fgets(line, sizeof line, f)) {
            unsigned long cp = strtoul(line, NULL, 16);
            if (cp) {
                hb_set_add(uni, (hb_codepoint_t)cp);
                n++;
            }
        }
        fclose(f);
    }
    hb_subset_input_set_flags(in, HB_SUBSET_FLAGS_NO_HINTING);
    hb_face_t *out = hb_subset_or_fail(face, in);
    if (!out) {
        fprintf(stderr, "cjksubset: subsetting failed\n");
        return 1;
    }
    hb_blob_t *ob = hb_face_reference_blob(out);
    unsigned len = 0;
    const char *data = hb_blob_get_data(ob, &len);
    FILE *o = fopen(argv[3], "wb");
    if (!o || fwrite(data, 1, len, o) != len) {
        fprintf(stderr, "cjksubset: cannot write %s\n", argv[3]);
        return 1;
    }
    fclose(o);
    printf("cjksubset: %u code points requested, %u glyphs, %u bytes\n", n, hb_face_get_glyph_count(out), len);
    return 0;
}
