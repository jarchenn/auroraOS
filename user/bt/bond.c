/* Bond records (2.1c) and small text helpers.
 *
 * One bond per line, "key=value" fields separated by spaces, binary values
 * in hex (the name too, so it can hold spaces), e.g.
 *   bond v=1 br=0 addr=C4:11:22:33:44:01 type=1 kind=1 name=4175... ltk=... ediv=0 rand=0000000000000000
 *        sc=1 auth=1 ks=16 irk=- linkkey=- keytype=0 rmap=-
 * Unknown fields are ignored (newer files stay readable); a line missing a
 * required field or with a malformed value is rejected as a whole. Where
 * the file lives and who may read it is the service's business (btd.c,
 * D-2.1-5): the system store is root-only. */
#include "host.h"
#include <stdio.h>
#include <stdlib.h>

void bt_addr_fmt(const bt_addr_t *a, char out[18])
{
    static const char hx[] = "0123456789ABCDEF";
    for (int i = 0; i < 6; i++) {
        uint8_t b = a->b[5 - i];
        out[i * 3] = hx[b >> 4];
        out[i * 3 + 1] = hx[b & 15];
        out[i * 3 + 2] = i == 5 ? 0 : ':';
    }
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

bool bt_addr_parse(const char *s, bt_addr_t *out)
{
    if (!s || strlen(s) != 17)
        return false;
    for (int i = 0; i < 6; i++) {
        int hi = hexval(s[i * 3]), lo = hexval(s[i * 3 + 1]);
        if (hi < 0 || lo < 0 || (i < 5 && s[i * 3 + 2] != ':'))
            return false;
        out->b[5 - i] = (uint8_t)(hi << 4 | lo);
    }
    return true;
}

void bt_hex(const uint8_t *b, size_t n, char *out)
{
    static const char hx[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = hx[b[i] >> 4];
        out[2 * i + 1] = hx[b[i] & 15];
    }
    out[2 * n] = 0;
}

bool bt_unhex(const char *s, uint8_t *out, size_t n)
{
    if (strlen(s) != 2 * n)
        return false;
    for (size_t i = 0; i < n; i++) {
        int hi = hexval(s[2 * i]), lo = hexval(s[2 * i + 1]);
        if (hi < 0 || lo < 0)
            return false;
        out[i] = (uint8_t)(hi << 4 | lo);
    }
    return true;
}

size_t bt_bond_format(const struct bt_bond *b, char *out, size_t cap)
{
    char a[18], name[2 * BT_NAME_MAX + 1], ltk[33], rnd[17], irk[33], lk[33];
    static char rmap[2 * BT_RMAP_MAX + 1];
    bt_addr_fmt(&b->addr, a);
    size_t nl = strnlen(b->name, BT_NAME_MAX - 1);
    bt_hex((const uint8_t *)b->name, nl, name);
    bt_hex(b->ltk, 16, ltk);
    bt_hex(b->rand, 8, rnd);
    if (b->has_irk)
        bt_hex(b->irk, 16, irk);
    else
        strcpy(irk, "-");
    if (b->br)
        bt_hex(b->linkkey, 16, lk);
    else
        strcpy(lk, "-");
    if (b->rmap_len && b->rmap_len <= BT_RMAP_MAX)
        bt_hex(b->rmap, b->rmap_len, rmap);
    else
        strcpy(rmap, "-");
    int n = snprintf(out, cap,
                     "bond v=1 br=%d addr=%s type=%u kind=%u name=%s ltk=%s ediv=%u rand=%s sc=%d auth=%d ks=%u "
                     "irk=%s linkkey=%s keytype=%u rmap=%s\n",
                     b->br, a, b->addr_type, b->kind, nl ? name : "-", ltk, b->ediv, rnd, b->sc, b->auth,
                     b->key_size, irk, lk, b->keytype, rmap);
    return n < 0 || (size_t)n >= cap ? 0 : (size_t)n;
}

static const char *field(const char *line, const char *key, char *buf, size_t cap)
{
    size_t kl = strlen(key);
    for (const char *p = line; (p = strstr(p, key)); p += kl) {
        if ((p == line || p[-1] == ' ') && p[kl] == '=') {
            const char *v = p + kl + 1;
            size_t n = strcspn(v, " \r\n");
            if (n >= cap)
                return NULL;
            memcpy(buf, v, n);
            buf[n] = 0;
            return buf;
        }
    }
    return NULL;
}

static bool num(const char *line, const char *key, unsigned long max, unsigned long *out)
{
    char b[16];
    if (!field(line, key, b, sizeof b) || !b[0])
        return false;
    char *end;
    unsigned long v = strtoul(b, &end, 10);
    if (*end || v > max)
        return false;
    *out = v;
    return true;
}

bool bt_bond_parse_line(const char *line, struct bt_bond *b)
{
    memset(b, 0, sizeof *b);
    if (strncmp(line, "bond ", 5))
        return false;
    static char v[2 * BT_RMAP_MAX + 2];
    unsigned long x;
    if (!num(line, "v", 1, &x) || x != 1)
        return false;
    if (!num(line, "br", 1, &x))
        return false;
    b->br = x;
    if (!field(line, "addr", v, sizeof v) || !bt_addr_parse(v, &b->addr))
        return false;
    if (!num(line, "type", 0x10, &x) || (x > 1 && x != BT_ADDR_BREDR))
        return false;
    b->addr_type = (uint8_t)x;
    if (!num(line, "kind", 4, &x)) /* 4 = audio (2.2) */
        return false;
    b->kind = (uint8_t)x;
    if (field(line, "name", v, sizeof v) && strcmp(v, "-")) {
        size_t n = strlen(v) / 2;
        if (n >= BT_NAME_MAX || !bt_unhex(v, (uint8_t *)b->name, n))
            return false;
        b->name[n] = 0;
        for (size_t i = 0; i < n; i++)
            if ((unsigned char)b->name[i] < 0x20)
                b->name[i] = '?';
    }
    if (!field(line, "ltk", v, sizeof v) || !bt_unhex(v, b->ltk, 16))
        return false;
    if (!num(line, "ediv", 65535, &x))
        return false;
    b->ediv = (uint16_t)x;
    if (!field(line, "rand", v, sizeof v) || !bt_unhex(v, b->rand, 8))
        return false;
    if (!num(line, "sc", 1, &x))
        return false;
    b->sc = x;
    if (!num(line, "auth", 1, &x))
        return false;
    b->auth = x;
    if (!num(line, "ks", 16, &x))
        return false;
    b->key_size = (uint8_t)x;
    if (!field(line, "irk", v, sizeof v))
        return false;
    if (strcmp(v, "-")) {
        if (!bt_unhex(v, b->irk, 16))
            return false;
        b->has_irk = true;
    }
    if (!field(line, "linkkey", v, sizeof v))
        return false;
    if (strcmp(v, "-") && !bt_unhex(v, b->linkkey, 16))
        return false;
    if (b->br && !strcmp(v, "-"))
        return false;
    if (!num(line, "keytype", 255, &x))
        return false;
    b->keytype = (uint8_t)x;
    if (field(line, "rmap", v, sizeof v) && strcmp(v, "-")) {
        size_t n = strlen(v) / 2;
        if (n > BT_RMAP_MAX || !bt_unhex(v, b->rmap, n))
            return false;
        b->rmap_len = (uint16_t)n;
    }
    b->valid = true;
    return true;
}
