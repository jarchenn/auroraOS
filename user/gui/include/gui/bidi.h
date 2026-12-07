#ifndef AURORA_GUI_BIDI_H
#define AURORA_GUI_BIDI_H
/* 1.6: the Unicode Bidirectional Algorithm (UAX #9, Unicode 17.0.0) for
 * right-to-left text: explicit embeddings, overrides and isolates (X1-X10),
 * weak types (W1-W7), paired brackets (N0), neutrals (N1-N2), implicit
 * levels (I1-I2), per-line whitespace reset (L1) and reordering (L2).
 * Portable C (user/gui/common/bidi.c), host-tested against the full
 * BidiCharacterTest.txt (tests/host/test_bidi.c). Tables are generated
 * from the pinned Unicode data by tools/gen_unicode.py. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum bidi_class {
    BIDI_L = 0, BIDI_R, BIDI_AL, BIDI_EN, BIDI_ES, BIDI_ET, BIDI_AN, BIDI_CS, BIDI_NSM, BIDI_BN,
    BIDI_B, BIDI_S, BIDI_WS, BIDI_ON, BIDI_LRE, BIDI_LRO, BIDI_RLE, BIDI_RLO, BIDI_PDF, BIDI_LRI,
    BIDI_RLI, BIDI_FSI, BIDI_PDI, BIDI_NCLASSES
};

enum bidi_dir { BIDI_DIR_LTR = 0, BIDI_DIR_RTL = 1, BIDI_DIR_AUTO = 2 };

#define BIDI_REMOVED 0xFF /* level of a character removed by rule X9 */
#define BIDI_MAX_LEN 65536

uint8_t bidi_class_of(uint32_t cp);
/* Bidi_Mirroring_Glyph, or 0 if the character has none. */
uint32_t bidi_mirror(uint32_t cp);
/* True if the text has any character of class R, AL or AN, or an explicit
 * right-to-left formatting character: only then does it need bidi. */
bool bidi_needed(const uint32_t *cp, size_t n);

/* Resolves the embedding levels of the paragraph(s) in cp[0..n) (rules
 * P1-I2). levels[i] is the level of character i, or BIDI_REMOVED for
 * characters X9 removes. Returns the level of the first paragraph, or -1
 * if n is too large or memory runs out. */
int bidi_resolve(const uint32_t *cp, size_t n, int dir, uint8_t *levels);

/* Rule L1 for one line cp[0..n) (a slice of a resolved paragraph): resets
 * trailing whitespace, isolate controls and separators to the paragraph
 * level. Then L2: order[k] is the logical index of the character shown
 * k-th from the left. Characters at BIDI_REMOVED are left out of `order`
 * when skip_removed is set (the conformance test does that); otherwise they
 * take the level of the character before them. Returns the number of
 * entries written to order. */
size_t bidi_reorder_line(const uint32_t *cp, size_t n, int para_level, uint8_t *levels, uint32_t *order,
                         bool skip_removed);

#endif
