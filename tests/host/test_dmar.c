/* 2.0a DMAR parser (kernel/drivers/dmar.c): a well-formed table, device
 * scopes, RMRRs, and rejection of truncated/short/bad-checksum/bad-length
 * tables and over-long structures. */
#include "harness.h"
#include "drivers/dmar.h"
#include <string.h>

const char *t_suite = "dmar";

static uint8_t buf[1024];
static uint32_t len;

static void put8(uint32_t off, uint8_t v) { buf[off] = v; }
static void put16(uint32_t off, uint16_t v) { buf[off] = v & 0xFF; buf[off + 1] = v >> 8; }
static void put32(uint32_t off, uint32_t v) { for (int i = 0; i < 4; i++) buf[off + i] = (v >> (8 * i)) & 0xFF; }
static void put64(uint32_t off, uint64_t v) { for (int i = 0; i < 8; i++) buf[off + i] = (v >> (8 * i)) & 0xFF; }

static void fix_checksum(void)
{
    buf[9] = 0;
    uint8_t s = 0;
    for (uint32_t i = 0; i < len; i++)
        s = (uint8_t)(s + buf[i]);
    buf[9] = (uint8_t)(-s);
}

/* Builds: DMAR header, one DRHD (INCLUDE_PCI_ALL) with an endpoint scope,
 * and one RMRR with an endpoint scope. */
static void build(void)
{
    memset(buf, 0, sizeof buf);
    memcpy(buf, "DMAR", 4);
    put8(36, 47); /* host address width = 48 - 1 */
    put8(37, 1);  /* flags: INTR_REMAP */
    uint32_t off = 48;

    /* DRHD: type 0, length, flags INCLUDE_PCI_ALL, size, segment, base */
    uint32_t drhd = off;
    put16(off, 0);
    put8(off + 4, 1);  /* flags: INCLUDE_PCI_ALL */
    put8(off + 5, 0);  /* size exponent */
    put16(off + 6, 0); /* segment */
    put64(off + 8, 0xFED90000);
    /* device scope: type 1 (endpoint), length 8, enum 0, bus 0, dev 2 fn 0 */
    uint32_t sc = off + 16;
    put8(sc, 1);
    put8(sc + 1, 8);
    put8(sc + 4, 0); /* enum id */
    put8(sc + 5, 0); /* start bus */
    put8(sc + 6, 2); /* device */
    put8(sc + 7, 0); /* function */
    put16(drhd + 2, 16 + 8);
    off += 16 + 8;

    /* RMRR: type 1, length, reserved, segment, base, limit, then a scope */
    uint32_t rmrr = off;
    put16(off, 1);
    put16(off + 6, 0);           /* segment */
    put64(off + 8, 0x3E000000);  /* base */
    put64(off + 16, 0x3E7FFFFF); /* limit (inclusive) */
    uint32_t rsc = off + 24;
    put8(rsc, 1);
    put8(rsc + 1, 8);
    put8(rsc + 5, 0);
    put8(rsc + 6, 2);
    put8(rsc + 7, 0);
    put16(rmrr + 2, 24 + 8);
    off += 24 + 8;

    len = off;
    put32(4, len);
    fix_checksum();
}

TEST(well_formed_table)
{
    build();
    struct dmar_info info;
    CHECK_EQ(dmar_parse(buf, len, &info), DMAR_OK);
    CHECK_EQ(info.haw, 48);
    CHECK_EQ(info.flags & DMAR_FLAG_INTR_REMAP, DMAR_FLAG_INTR_REMAP);
    CHECK_EQ(info.nunits, 1);
    CHECK_EQ(info.units[0].base, 0xFED90000);
    CHECK_EQ(info.units[0].include_all, 1);
    CHECK_EQ(info.units[0].nscopes, 1);
    CHECK_EQ(info.units[0].scopes[0].type, DMAR_SCOPE_ENDPOINT);
    CHECK_EQ(info.units[0].scopes[0].path[0][0], 2);
    CHECK_EQ(info.nrmrr, 1);
    CHECK_EQ(info.rmrr[0].base, 0x3E000000);
    CHECK_EQ(info.rmrr[0].limit, 0x3E7FFFFF);
    CHECK_EQ(info.rmrr[0].nscopes, 1);
    CHECK_EQ(info.skipped, 0);
}

TEST(rejects_malformed_headers)
{
    struct dmar_info info;
    build();
    CHECK_EQ(dmar_parse(buf, 40, &info), DMAR_E_SHORT);
    build();
    buf[0] = 'X';
    CHECK_EQ(dmar_parse(buf, len, &info), DMAR_E_SIG);
    build();
    put32(4, len + 100); /* claimed length beyond the buffer */
    CHECK_EQ(dmar_parse(buf, len, &info), DMAR_E_LENGTH);
    build();
    buf[9] ^= 0xFF; /* corrupt the checksum */
    CHECK_EQ(dmar_parse(buf, len, &info), DMAR_E_CHECKSUM);
}

TEST(no_unit_is_an_error)
{
    memset(buf, 0, sizeof buf);
    memcpy(buf, "DMAR", 4);
    put8(36, 47);
    len = 48;
    put32(4, len);
    fix_checksum();
    struct dmar_info info;
    CHECK_EQ(dmar_parse(buf, len, &info), DMAR_E_NOUNIT);
}

TEST(overlong_structure_is_skipped)
{
    build();
    /* corrupt the DRHD length so it runs past the table end */
    put16(48 + 2, 2000);
    fix_checksum();
    struct dmar_info info;
    int r = dmar_parse(buf, len, &info);
    /* Either no usable unit, or the structure counted as skipped; never a read
     * past the end (ASan would catch that). */
    CHECK(r == DMAR_E_NOUNIT || info.skipped >= 1);
}

TEST(other_segment_units_are_skipped)
{
    build();
    put16(48 + 6, 1); /* DRHD segment 1: unsupported */
    fix_checksum();
    struct dmar_info info;
    CHECK_EQ(dmar_parse(buf, len, &info), DMAR_E_NOUNIT);
    CHECK(info.skipped >= 1);
}

void run_tests(void)
{
    RUN(well_formed_table);
    RUN(rejects_malformed_headers);
    RUN(no_unit_is_an_error);
    RUN(overlong_structure_is_skipped);
    RUN(other_segment_units_are_skipped);
}
