/* USB descriptor parsing (kernel/drivers/usb_desc.c): the configuration
 * walk the xHCI core and the HID / mass-storage drivers use, string and
 * hub descriptors, and malformed input from a hostile device. */
#include "harness.h"
#include "drivers/usb_desc.h"

const char *t_suite = "usbdesc";

/* QEMU usb-kbd: config, interface (HID boot keyboard), HID, endpoint 0x81. */
static const uint8_t kbd_cfg[] = {
    9, 2, 34, 0, 1, 1, 0, 0xA0, 50,
    9, 4, 0, 0, 1, 3, 1, 1, 0,
    9, 0x21, 0x11, 0x01, 0, 1, 0x22, 63, 0,
    7, 5, 0x81, 3, 8, 0, 7,
};

/* QEMU usb-storage: bulk-only, two bulk endpoints. */
static const uint8_t msc_cfg[] = {
    9, 2, 32, 0, 1, 1, 0, 0xC0, 50,
    9, 4, 0, 0, 2, 8, 6, 0x50, 0,
    7, 5, 0x81, 2, 0, 2, 0,
    7, 5, 0x02, 2, 0, 2, 0,
};

TEST(keyboard_config)
{
    struct usb_desc_config c;
    CHECK_EQ(usb_desc_parse_config(kbd_cfg, sizeof kbd_cfg, &c), USB_DESC_OK);
    CHECK_EQ(c.value, 1);
    CHECK_EQ(c.niface, 1);
    CHECK_EQ(c.iface[0].cls, 3);
    CHECK_EQ(c.iface[0].proto, 1);
    CHECK_EQ(c.iface[0].hid_report_len, 63);
    CHECK_EQ(c.iface[0].nep, 1);
    CHECK_EQ(c.iface[0].ep[0].addr, 0x81);
    CHECK_EQ(c.iface[0].ep[0].attr & 3, 3);
    CHECK_EQ(c.iface[0].ep[0].mps, 8);
    CHECK_EQ(c.iface[0].ep[0].interval, 7);
}

TEST(mass_storage_config)
{
    struct usb_desc_config c;
    CHECK_EQ(usb_desc_parse_config(msc_cfg, sizeof msc_cfg, &c), USB_DESC_OK);
    CHECK_EQ(c.niface, 1);
    CHECK_EQ(c.iface[0].cls, 8);
    CHECK_EQ(c.iface[0].sub, 6);
    CHECK_EQ(c.iface[0].proto, 0x50);
    CHECK_EQ(c.iface[0].nep, 2);
    CHECK_EQ(c.iface[0].ep[0].mps, 512);
    CHECK_EQ(c.iface[0].ep[1].addr, 0x02);
}

TEST(hostile_configs)
{
    struct usb_desc_config c;
    uint8_t b[64];
    /* Not a configuration descriptor / too short. */
    CHECK_EQ(usb_desc_parse_config(kbd_cfg, 8, &c), USB_DESC_E_BAD);
    memcpy(b, kbd_cfg, sizeof kbd_cfg);
    b[1] = 4;
    CHECK_EQ(usb_desc_parse_config(b, sizeof kbd_cfg, &c), USB_DESC_E_BAD);
    /* An endpoint descriptor whose length runs past the buffer is ignored
     * (the old walk read up to bLength bytes regardless). */
    memcpy(b, kbd_cfg, sizeof kbd_cfg);
    CHECK_EQ(usb_desc_parse_config(b, sizeof kbd_cfg - 1, &c), USB_DESC_OK);
    CHECK_EQ(c.iface[0].nep, 0);
    /* A zero-length descriptor ends the walk instead of looping. */
    memcpy(b, kbd_cfg, sizeof kbd_cfg);
    b[18] = 0;
    CHECK_EQ(usb_desc_parse_config(b, sizeof kbd_cfg, &c), USB_DESC_OK);
    CHECK_EQ(c.iface[0].hid_report_len, 0);
    CHECK_EQ(c.iface[0].nep, 0);
    /* Endpoint number 0 (would alias the control endpoint's context),
     * reserved address bits, and a zero packet size are all left out. */
    memcpy(b, kbd_cfg, sizeof kbd_cfg);
    b[29] = 0x80;
    CHECK_EQ(usb_desc_parse_config(b, sizeof kbd_cfg, &c), USB_DESC_OK);
    CHECK_EQ(c.iface[0].nep, 0);
    b[29] = 0x91;
    CHECK_EQ(usb_desc_parse_config(b, sizeof kbd_cfg, &c), USB_DESC_OK);
    CHECK_EQ(c.iface[0].nep, 0);
    b[29] = 0x81;
    b[31] = 0;
    CHECK_EQ(usb_desc_parse_config(b, sizeof kbd_cfg, &c), USB_DESC_OK);
    CHECK_EQ(c.iface[0].nep, 0);
    /* Endpoints of an alternate setting != 0 are not attributed to alt 0. */
    memcpy(b, kbd_cfg, sizeof kbd_cfg);
    b[12] = 1;
    CHECK_EQ(usb_desc_parse_config(b, sizeof kbd_cfg, &c), USB_DESC_OK);
    CHECK_EQ(c.niface, 0);
    /* More interfaces / endpoints than the tables hold are dropped. */
    uint8_t many[9 + 10 * 9 + 6 * 7];
    memcpy(many, kbd_cfg, 9);
    size_t n = 9;
    for (int i = 0; i < 10; i++) {
        uint8_t ifc[9] = { 9, 4, (uint8_t)i, 0, 6, 3, 0, 2, 0 };
        memcpy(many + n, ifc, 9);
        n += 9;
        if (i == USB_DESC_MAX_IFACES - 1) /* six endpoints on the last kept interface */
            for (int k = 0; k < 6; k++) {
                uint8_t ep[7] = { 7, 5, (uint8_t)(0x81 + k), 3, 4, 0, 10 };
                memcpy(many + n, ep, 7);
                n += 7;
            }
    }
    CHECK_EQ(usb_desc_parse_config(many, n, &c), USB_DESC_OK);
    CHECK_EQ(c.niface, USB_DESC_MAX_IFACES);
    CHECK_EQ(c.iface[USB_DESC_MAX_IFACES - 1].nep, USB_DESC_MAX_EPS);
}

TEST(strings_and_hubs)
{
    char s[8];
    const uint8_t sd[] = { 12, 3, 'Q', 0, 'E', 0, 'M', 0, 0xE9, 0, 'U', 0 };
    CHECK_EQ(usb_desc_string(sd, sizeof sd, s, sizeof s), 5u);
    CHECK(!strcmp(s, "QEM?U"));
    /* bLength larger than what arrived, odd length, wrong type, tiny cap. */
    const uint8_t lie[] = { 200, 3, 'A', 0, 'B' };
    CHECK_EQ(usb_desc_string(lie, sizeof lie, s, sizeof s), 1u);
    const uint8_t notstr[] = { 4, 2, 'A', 0 };
    CHECK_EQ(usb_desc_string(notstr, sizeof notstr, s, sizeof s), 0u);
    CHECK_EQ(s[0], 0);
    CHECK_EQ(usb_desc_string(sd, sizeof sd, s, 3), 2u);
    CHECK(!strcmp(s, "QE"));
    int ports;
    uint32_t ms;
    const uint8_t hub[] = { 9, 0x29, 8, 0, 0, 50, 0, 0, 0xFF };
    CHECK_EQ(usb_desc_hub(hub, sizeof hub, &ports, &ms), USB_DESC_OK);
    CHECK_EQ(ports, 8);
    CHECK_EQ(ms, 100u);
    const uint8_t big[] = { 9, 0x29, 200, 0, 0, 1, 0, 0, 0 };
    CHECK_EQ(usb_desc_hub(big, sizeof big, &ports, &ms), USB_DESC_OK);
    CHECK_EQ(ports, 15);
    CHECK_EQ(usb_desc_hub(hub, 6, &ports, &ms), USB_DESC_E_BAD);
}

void run_tests(void)
{
    RUN(keyboard_config);
    RUN(mass_storage_config);
    RUN(hostile_configs);
    RUN(strings_and_hubs);
}
