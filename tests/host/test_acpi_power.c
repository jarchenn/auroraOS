/* 1.4: decoders for battery, backlight and P-state objects
 * (drivers/acpi_power.c), on objects built with uACPI's object API. */
#include "harness.h"
#include <uacpi/types.h>
#include "drivers/acpi_power.h"

const char *t_suite = "acpi_power";

static uacpi_object *I(uint64_t v) { return uacpi_object_create_integer(v); }
static uacpi_object *S(const char *s) { return uacpi_object_create_cstring(s); }

/* Takes ownership of the element references. */
static uacpi_object *P(int n, uacpi_object **e)
{
    uacpi_object_array a = { e, (uacpi_size)n };
    uacpi_object *p = uacpi_object_create_package(a);
    for (int i = 0; i < n; i++)
        uacpi_object_unref(e[i]);
    return p;
}

static uacpi_object *bix(uint32_t unit, uint32_t full, int count)
{
    uacpi_object *e[21] = {
        I(1), I(unit), I(5000), I(full), I(1), I(11100), I(480), I(160), I(42), I(95000),
        I(0xFFFFFFFF), I(0xFFFFFFFF), I(0xFFFFFFFF), I(0xFFFFFFFF), I(10), I(10),
        S("AURORA-BAT"), S("0001"), S("LION"), S("Aurora"), I(0),
    };
    for (int i = count; i < 21; i++)
        uacpi_object_unref(e[i]);
    return P(count, e);
}

TEST(battery_bix)
{
    struct acpi_battery_info bi;
    uacpi_object *o = bix(1, 4800, 21);
    CHECK_EQ(acpi_decode_bix(o, &bi), 0);
    CHECK(bi.valid && bi.bix);
    CHECK_EQ(bi.power_unit, 1);
    CHECK_EQ(bi.design_capacity, 5000);
    CHECK_EQ(bi.last_full_capacity, 4800);
    CHECK_EQ(bi.cycle_count, 42);
    CHECK_STR(bi.model, "AURORA-BAT");
    CHECK_STR(bi.oem, "Aurora");
    uacpi_object_unref(o);
    o = bix(1, 4800, 19); /* too short */
    CHECK_EQ(acpi_decode_bix(o, &bi), -2);
    CHECK(!bi.valid);
    uacpi_object_unref(o);
    o = bix(7, 4800, 21); /* power unit out of range */
    CHECK_EQ(acpi_decode_bix(o, &bi), -2);
    uacpi_object_unref(o);
    o = I(5); /* not a package */
    CHECK_EQ(acpi_decode_bix(o, &bi), -1);
    uacpi_object_unref(o);
    CHECK_EQ(acpi_decode_bix(NULL, &bi), -1);
}

TEST(battery_bif_bst_percent)
{
    uacpi_object *e[13] = { I(0), I(50000), I(40000), I(1), I(14800), I(4000), I(1000), I(10), I(10),
                            S("M"), S("S"), S("T"), S("O") };
    uacpi_object *o = P(13, e);
    struct acpi_battery_info bi;
    CHECK_EQ(acpi_decode_bif(o, &bi), 0);
    CHECK(bi.valid && !bi.bix);
    CHECK_EQ(bi.last_full_capacity, 40000);
    CHECK_EQ(bi.cycle_count, ACPI_BATT_UNKNOWN);
    uacpi_object_unref(o);
    /* a string where an integer belongs */
    uacpi_object *e2[13] = { I(0), S("x"), I(40000), I(1), I(14800), I(4000), I(1000), I(10), I(10),
                             S("M"), S("S"), S("T"), S("O") };
    o = P(13, e2);
    CHECK_EQ(acpi_decode_bif(o, &bi), -1);
    uacpi_object_unref(o);

    uacpi_object *b[4] = { I(ACPI_BST_DISCHARGING), I(1200), I(30000), I(14000) };
    o = P(4, b);
    struct acpi_battery_status bs;
    CHECK_EQ(acpi_decode_bst(o, &bs), 0);
    CHECK_EQ(bs.state, ACPI_BST_DISCHARGING);
    uacpi_object_unref(o);
    struct acpi_battery_info full = { .valid = true, .last_full_capacity = 40000, .design_capacity = 50000 };
    CHECK_EQ(acpi_battery_percent(&full, &bs), 75);
    bs.remaining = 90000; /* more than full: clamped */
    CHECK_EQ(acpi_battery_percent(&full, &bs), 100);
    bs.remaining = ACPI_BATT_UNKNOWN;
    CHECK_EQ(acpi_battery_percent(&full, &bs), -1);
    bs.remaining = 100;
    full.last_full_capacity = ACPI_BATT_UNKNOWN; /* falls back to design */
    CHECK_EQ(acpi_battery_percent(&full, &bs), 0);
    full.design_capacity = 0;
    CHECK_EQ(acpi_battery_percent(&full, &bs), -1);
    uacpi_object *bad[4] = { I(9), I(1), I(1), I(1) }; /* state bits beyond 0-2 */
    o = P(4, bad);
    CHECK_EQ(acpi_decode_bst(o, &bs), -2);
    uacpi_object_unref(o);
    uacpi_object *big[4] = { I(0), I(1ull << 40), I(1), I(1) }; /* > 32 bits: unknown */
    o = P(4, big);
    CHECK_EQ(acpi_decode_bst(o, &bs), 0);
    CHECK_EQ(bs.rate, ACPI_BATT_UNKNOWN);
    uacpi_object_unref(o);
}

TEST(backlight_bcl)
{
    uacpi_object *e[9] = { I(100), I(40), I(60), I(10), I(100), I(40), I(10), I(80), I(20) };
    uacpi_object *o = P(9, e);
    struct acpi_backlight_levels bl;
    CHECK_EQ(acpi_decode_bcl(o, &bl), 0);
    CHECK_EQ(bl.count, 6); /* 60 10 100 40 10 80 20: sorted, duplicates removed */
    CHECK_EQ(bl.level[0], 10);
    CHECK_EQ(bl.level[1], 20);
    CHECK_EQ(bl.level[5], 100);
    CHECK_EQ(bl.full_power, 100);
    CHECK_EQ(bl.on_battery, 40);
    uacpi_object_unref(o);
    uacpi_object *e2[3] = { I(100), I(40), I(101) }; /* level above 100 */
    o = P(3, e2);
    CHECK_EQ(acpi_decode_bcl(o, &bl), -2);
    uacpi_object_unref(o);
    uacpi_object *e3[2] = { I(100), I(40) }; /* no levels */
    o = P(2, e3);
    CHECK_EQ(acpi_decode_bcl(o, &bl), -2);
    uacpi_object_unref(o);
}

static uacpi_object *pstate(uint32_t mhz, uint32_t ctl)
{
    uacpi_object *e[6] = { I(mhz), I(mhz * 10), I(10), I(10), I(ctl), I(ctl) };
    return P(6, e);
}

TEST(pstates_pss_pct)
{
    uacpi_object *e[3] = { pstate(2400, 0x18), pstate(1800, 0x12), pstate(1200, 0x0C) };
    uacpi_object *o = P(3, e);
    struct acpi_pstate ps[ACPI_MAX_PSTATES];
    CHECK_EQ(acpi_decode_pss(o, ps, ACPI_MAX_PSTATES), 3);
    CHECK_EQ(ps[1].mhz, 1800);
    CHECK_EQ(ps[2].control, 0x0C);
    CHECK_EQ(acpi_decode_pss(o, ps, 2), -2); /* more states than room */
    uacpi_object_unref(o);
    uacpi_object *up[2] = { pstate(1200, 1), pstate(2400, 2) }; /* not descending */
    o = P(2, up);
    CHECK_EQ(acpi_decode_pss(o, ps, ACPI_MAX_PSTATES), -2);
    uacpi_object_unref(o);
    uacpi_object *zero[1] = { pstate(0, 1) };
    o = P(1, zero);
    CHECK_EQ(acpi_decode_pss(o, ps, ACPI_MAX_PSTATES), -2);
    uacpi_object_unref(o);

    /* _PCT: two Generic Register Descriptors */
    uint8_t gas[17] = { 0x82, 12, 0, 1, 8, 0, 1, 0xE3, 0, 0, 0, 0, 0, 0, 0, 0x79, 0 };
    uacpi_data_view v = { .const_bytes = gas, .length = sizeof gas };
    uacpi_object *g[2] = { uacpi_object_create_buffer(v), uacpi_object_create_buffer(v) };
    o = P(2, g);
    struct acpi_perf_reg ctl, sts;
    CHECK_EQ(acpi_decode_pct(o, &ctl, &sts), 0);
    CHECK_EQ(ctl.space, 1);
    CHECK_EQ(ctl.bit_width, 8);
    CHECK_EQ(ctl.address, 0xE3);
    uacpi_object_unref(o);
    struct acpi_perf_reg r;
    CHECK_EQ(acpi_decode_gas_buffer(gas, 14, &r), -2); /* truncated */
    gas[1] = 40;                                        /* length beyond the buffer */
    CHECK_EQ(acpi_decode_gas_buffer(gas, sizeof gas, &r), -2);
    gas[1] = 12;
    gas[3] = 7; /* unsupported address space */
    CHECK_EQ(acpi_decode_gas_buffer(gas, sizeof gas, &r), -2);
    gas[3] = 0x7F;
    gas[4] = 0; /* zero width */
    CHECK_EQ(acpi_decode_gas_buffer(gas, sizeof gas, &r), -2);
    gas[4] = 64;
    CHECK_EQ(acpi_decode_gas_buffer(gas, sizeof gas, &r), 0);
    CHECK_EQ(r.space, 0x7F);
    uacpi_object *i1[2] = { I(1), I(2) }; /* integers, not buffers */
    o = P(2, i1);
    CHECK_EQ(acpi_decode_pct(o, &ctl, &sts), -1);
    uacpi_object_unref(o);
}

TEST(strings_are_sanitised)
{
    uacpi_object *e[13] = { I(0), I(1), I(1), I(1), I(1), I(1), I(1), I(1), I(1),
                            S("bad\x01name\x7f"), S("0123456789012345678901234567890123456789"), I(3), S("") };
    uacpi_object *o = P(13, e);
    struct acpi_battery_info bi;
    CHECK_EQ(acpi_decode_bif(o, &bi), 0);
    CHECK_STR(bi.model, "bad?name?");
    CHECK_EQ(strlen(bi.serial), sizeof bi.serial - 1); /* truncated */
    CHECK_STR(bi.type, "");                            /* an integer where a string belongs */
    uacpi_object_unref(o);
}

void run_tests(void)
{
    RUN(battery_bix);
    RUN(battery_bif_bst_percent);
    RUN(backlight_bcl);
    RUN(pstates_pss_pct);
    RUN(strings_are_sanitised);
}
