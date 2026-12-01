/* Aurora Bluetooth library (2.1): common definitions.
 *
 * The protocol code in user/bt (HCI, L2CAP, ATT/GATT, SMP, SDP, HID over
 * GATT, classic HID, pairing crypto, bond records) is portable C11: no
 * system calls, no allocation outside the caller's structures, all input
 * treated as untrusted. It is linked into the host-stack service (btd) and
 * into the host unit tests and fuzz targets (tests/host/test_bt*.c,
 * tools/fuzz/harness/fuzz_bt*.c). Everything platform-specific (the USB
 * transport, time, randomness, files, input injection) reaches it through
 * struct bt_platform (host.h). */
#ifndef AURORA_BT_H
#define AURORA_BT_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* A device address in HCI (little-endian) byte order plus its type. */
typedef struct {
    uint8_t b[6];
} bt_addr_t;

enum { BT_ADDR_PUBLIC = 0, BT_ADDR_RANDOM = 1, BT_ADDR_BREDR = 0x10 };

static inline uint16_t bt_get16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline uint32_t bt_get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static inline void bt_put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static inline void bt_put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}
static inline bool bt_addr_eq(const bt_addr_t *a, const bt_addr_t *b) { return !memcmp(a->b, b->b, 6); }
/* Reverses n bytes (little-endian PDU field <-> MSB-first crypto value). */
static inline void bt_rev(uint8_t *dst, const uint8_t *src, size_t n)
{
    for (size_t i = 0; i < n; i++)
        dst[i] = src[n - 1 - i];
}

/* "AA:BB:CC:DD:EE:FF" (18 bytes with NUL). */
void bt_addr_fmt(const bt_addr_t *a, char out[18]);
bool bt_addr_parse(const char *s, bt_addr_t *out);
/* Lower-case hex of n bytes into out (2n+1 bytes); parse returns false on
 * a malformed or wrongly sized string. */
void bt_hex(const uint8_t *b, size_t n, char *out);
bool bt_unhex(const char *s, uint8_t *out, size_t n);

#endif
