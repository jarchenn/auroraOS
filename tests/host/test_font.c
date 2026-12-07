/* 0.9d: the TrueType font sanity check (graphics/font_check.c). */
#include "harness.h"
#include "graphics/font.h"
#include <stdlib.h>
#include <string.h>

const char *t_suite = "font";

static void w32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}
static void w16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

/* Builds a minimal sfnt with `num` table records; the first is 'glyf'. */
static size_t build(uint8_t *buf, uint16_t num, uint32_t glyf_off, uint32_t glyf_len)
{
    w32(buf, 0x00010000);
    w16(buf + 4, num);
    w16(buf + 6, 0);
    w16(buf + 8, 0);
    w16(buf + 10, 0);
    for (uint16_t i = 0; i < num; i++) {
        uint8_t *rec = buf + 12 + i * 16;
        w32(rec, i == 0 ? 0x676C7966u : 0x6E616D65u);
        w32(rec + 4, 0);
        w32(rec + 8, i == 0 ? glyf_off : 12 + (uint32_t)num * 16);
        w32(rec + 12, i == 0 ? glyf_len : 0);
    }
    return 12 + (size_t)num * 16;
}

TEST(font_accepts_sane_and_rejects_malformed)
{
    uint8_t buf[4096];
    memset(buf, 0, sizeof buf);
    size_t n = build(buf, 2, 300, 100);
    size_t total = 300 + 100;
    CHECK(font_file_ok(buf, total));
    /* Too short */
    CHECK(!font_file_ok(buf, 8));
    /* Bad magic */
    uint8_t save = buf[0];
    buf[0] = 0xAA;
    CHECK(!font_file_ok(buf, total));
    buf[0] = save;
    /* numTables = 0 */
    w16(buf + 4, 0);
    CHECK(!font_file_ok(buf, total));
    /* Enormous numTables: directory runs past the file */
    w16(buf + 4, 0xF7FF);
    CHECK(!font_file_ok(buf, total));
    /* The exact crash the fuzzer found: 00 01 00 00 F7 FF (truncated). */
    uint8_t crash[] = { 0x00, 0x01, 0x00, 0x00, 0xF7, 0xFF };
    CHECK(!font_file_ok(crash, sizeof crash));
    /* A table record whose offset+length overflows the file is rejected. */
    n = build(buf, 1, 4000000u, 4000000u);
    CHECK(!font_file_ok(buf, n + 16));
    /* No glyf or CFF table: not a usable font. */
    memset(buf, 0, sizeof buf);
    w32(buf, 0x00010000);
    w16(buf + 4, 1);
    w32(buf + 12, 0x6E616D65u); /* 'name' only */
    w32(buf + 20, 28);
    w32(buf + 24, 0);
    CHECK(!font_file_ok(buf, 28));
    (void)n;
}

void run_tests(void)
{
    RUN(font_accepts_sane_and_rejects_malformed);
}
