/* HID report-descriptor parser and usage translation
 * (kernel/drivers/hid_parse.c). */
#include "harness.h"
#include "drivers/hid.h"

const char *t_suite = "hid";

static const uint8_t boot_kbd[] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x95, 0x01, 0x75, 0x08, 0x81, 0x01, 0x95, 0x05, 0x75, 0x01,
    0x05, 0x08, 0x19, 0x01, 0x29, 0x05, 0x91, 0x02, 0x95, 0x01, 0x75, 0x03, 0x91, 0x01, 0x95, 0x06,
    0x75, 0x08, 0x15, 0x00, 0x25, 0x65, 0x05, 0x07, 0x19, 0x00, 0x29, 0x65, 0x81, 0x00, 0xC0,
};

static const uint8_t wheel_mouse[] = {
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x09, 0x01, 0xA1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x03,
    0x15, 0x00, 0x25, 0x01, 0x95, 0x03, 0x75, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x05, 0x81, 0x01,
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x38, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x03,
    0x81, 0x06, 0xC0, 0xC0,
};

/* Report IDs, 12-bit X/Y, 16-bit wheel, a constant pad, a vendor field first. */
static const uint8_t id_mouse[] = {
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x85, 0x02, 0x06, 0x00, 0xFF, 0x09, 0x01, 0x75, 0x08, 0x95,
    0x01, 0x81, 0x02, 0x05, 0x09, 0x19, 0x01, 0x29, 0x05, 0x15, 0x00, 0x25, 0x01, 0x95, 0x05, 0x75,
    0x01, 0x81, 0x02, 0x95, 0x03, 0x81, 0x01, 0x05, 0x01, 0x16, 0x01, 0xF8, 0x26, 0xFF, 0x07, 0x75,
    0x0C, 0x95, 0x02, 0x09, 0x30, 0x09, 0x31, 0x81, 0x06, 0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x75,
    0x10, 0x95, 0x01, 0x09, 0x38, 0x81, 0x06, 0xC0,
};

TEST(boot_keyboard_descriptor)
{
    struct hid_layout L;
    CHECK_EQ(hid_parse(boot_kbd, sizeof boot_kbd, &L), HID_OK);
    CHECK(L.modifiers.present);
    CHECK_EQ(L.modifiers.bit_offset, 0);
    CHECK_EQ(L.modifiers.count, 8);
    CHECK(L.keys.present);
    CHECK_EQ(L.keys.bit_offset, 16);
    CHECK_EQ(L.keys.bit_size, 8);
    CHECK_EQ(L.keys.count, 6);
    CHECK(L.leds.present);
    CHECK_EQ(L.leds.count, 5);
    CHECK_EQ(L.input_bytes[0], 8);
    CHECK(!L.x.present && !L.uses_report_ids);
    uint8_t rep[8] = { 0x02, 0, 0x04, 0x05, 0, 0, 0, 0 };
    CHECK_EQ(hid_get(&L.modifiers, rep, 8, 1), 1); /* left shift */
    CHECK_EQ(hid_get(&L.keys, rep, 8, 0), 0x04);
    CHECK_EQ(hid_get(&L.keys, rep, 8, 1), 0x05);
}

TEST(wheel_mouse_descriptor)
{
    struct hid_layout L;
    CHECK_EQ(hid_parse(wheel_mouse, sizeof wheel_mouse, &L), HID_OK);
    CHECK_EQ(L.buttons.count, 3);
    CHECK_EQ(L.x.bit_offset, 8);
    CHECK_EQ(L.y.bit_offset, 16);
    CHECK_EQ(L.wheel.bit_offset, 24);
    CHECK(L.x.is_signed && L.x.relative);
    uint8_t rep[4] = { 0x05, 0xF6, 0x0A, 0xFF };
    CHECK_EQ(hid_get(&L.buttons, rep, 4, 0), 1);
    CHECK_EQ(hid_get(&L.buttons, rep, 4, 1), 0);
    CHECK_EQ(hid_get(&L.buttons, rep, 4, 2), 1);
    CHECK_EQ(hid_get(&L.x, rep, 4, 0), -10);
    CHECK_EQ(hid_get(&L.y, rep, 4, 0), 10);
    CHECK_EQ(hid_get(&L.wheel, rep, 4, 0), -1);
    CHECK_EQ(hid_get(&L.x, rep, 1, 0), 0); /* short report */
}

TEST(report_ids_and_wide_fields)
{
    struct hid_layout L;
    CHECK_EQ(hid_parse(id_mouse, sizeof id_mouse, &L), HID_OK);
    CHECK(L.uses_report_ids);
    CHECK_EQ(L.x.report_id, 2);
    CHECK_EQ(L.buttons.bit_offset, 8); /* after the vendor byte */
    CHECK_EQ(L.buttons.count, 5);
    CHECK_EQ(L.x.bit_offset, 16);
    CHECK_EQ(L.x.bit_size, 12);
    CHECK_EQ(L.y.bit_offset, 28);
    CHECK_EQ(L.wheel.bit_offset, 40);
    CHECK_EQ(L.wheel.bit_size, 16);
    /* body (after the ID byte): vendor, buttons, x=-3 (12 bit), y=+300, wheel=-2 */
    uint8_t b[7] = { 0xAA, 0x01, 0, 0, 0, 0, 0 };
    uint32_t x = 0xFFD, y = 300;
    b[2] = (uint8_t)x;
    b[3] = (uint8_t)((x >> 8) | (y << 4));
    b[4] = (uint8_t)(y >> 4);
    b[5] = 0xFE;
    b[6] = 0xFF;
    CHECK_EQ(hid_get(&L.x, b, 7, 0), -3);
    CHECK_EQ(hid_get(&L.y, b, 7, 0), 300);
    CHECK_EQ(hid_get(&L.wheel, b, 7, 0), -2);
    CHECK_EQ(hid_get(&L.buttons, b, 7, 0), 1);
}

TEST(malformed_descriptors)
{
    struct hid_layout L;
    uint8_t trunc[] = { 0x05, 0x01, 0x09 };
    CHECK_EQ(hid_parse(trunc, sizeof trunc, &L), HID_E_BAD);
    uint8_t unbalanced[] = { 0xA1, 0x01, 0xA1, 0x00, 0xC0 };
    CHECK_EQ(hid_parse(unbalanced, sizeof unbalanced, &L), HID_E_BAD);
    uint8_t bad_id[] = { 0x85, 0x00 };
    CHECK_EQ(hid_parse(bad_id, sizeof bad_id, &L), HID_E_UNSUPPORTED);
    uint8_t huge[] = { 0x75, 0x40, 0x95, 0x01, 0x81, 0x02 };
    CHECK_EQ(hid_parse(huge, sizeof huge, &L), HID_E_UNSUPPORTED);
    /* every truncation of a valid descriptor is handled without a crash */
    for (size_t n = 0; n < sizeof id_mouse; n++)
        hid_parse(id_mouse, n, &L);
    CHECK(1);
}

TEST(usage_translation)
{
    CHECK_EQ(hid_usage_to_set1(0x04), 0x1E); /* a */
    CHECK_EQ(hid_usage_to_set1(0x1D), 0x2C); /* z */
    CHECK_EQ(hid_usage_to_set1(0x27), 0x0B); /* 0 */
    CHECK_EQ(hid_usage_to_set1(0x28), 0x1C); /* enter */
    CHECK_EQ(hid_usage_to_set1(0x52), 0x148); /* up: E0 48 */
    CHECK_EQ(hid_usage_to_set1(0x4C), 0x153); /* delete */
    CHECK_EQ(hid_usage_to_set1(0x39), 0x3A); /* caps lock */
    CHECK_EQ(hid_usage_to_set1(0xFF), 0);
    CHECK_EQ(hid_modifier_to_set1(1), 0x2A);  /* left shift */
    CHECK_EQ(hid_modifier_to_set1(4), 0x11D); /* right ctrl */
    CHECK_EQ(hid_modifier_to_set1(8), 0);
    int mapped = 0;
    for (int u = 4; u <= 0x65; u++)
        mapped += hid_usage_to_set1((uint8_t)u) != 0;
    CHECK(mapped >= 95);
}

void run_tests(void)
{
    RUN(boot_keyboard_descriptor);
    RUN(wheel_mouse_descriptor);
    RUN(report_ids_and_wide_fields);
    RUN(malformed_descriptors);
    RUN(usage_translation);
}
