/* Bluetooth host stack core (2.1a-e): adapter bring-up (MediaTek firmware
 * download, HCI initialisation), devices, LE and BR/EDR connections,
 * pairing policy, automatic reconnection, HID delivery, recovery from a
 * hung adapter. See host.h for the layering. */
#include "host.h"
#include "btcrypto.h"
#include <stdarg.h>
#include <stdio.h>

enum { R_NONE = 0, R_PAIR, R_AUTO, R_INCOMING };
enum { BR_IDLE = 0, BR_AUTH, BR_ENCRYPT, BR_SDP, BR_HIDC, BR_HIDI, BR_READY, BR_WAIT_DEVICE };

#define PSM_SDP 0x0001
#define PSM_HIDC 0x0011
#define PSM_HIDI 0x0013
#define CMD_TIMEOUT_MS 4000
#define CONNECT_TIMEOUT_MS 15000
/* 2.2: reconnecting bonded audio devices (D-2.2-6) */
#define AUDIO_RETRY_FAST_MS 5000    /* page every 5 s for the first minute after a loss */
#define AUDIO_RETRY_SLOW_MS 30000   /* then every 30 s */
#define AUDIO_FAST_WINDOW_MS 60000
#define AUDIO_INCOMING_WAIT_MS 1500 /* a device that connected to us gets this long to open AVDTP itself */
#define PAGE_TIMEOUT_MS 12000

static void audio_conn_gone(struct bt_host *h, struct bt_conn *c, uint8_t reason);
static void audio_tick(struct bt_host *h);

/* ---- helpers --------------------------------------------------------------------- */

void bt_log(struct bt_host *h, int level, const char *fmt, ...)
{
    char m[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(m, sizeof m, fmt, ap);
    va_end(ap);
    if (h->pf.log)
        h->pf.log(h->pf.ctx, level, m);
}

void bt_notify(struct bt_host *h, const char *fmt, ...)
{
    char m[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(m, sizeof m, fmt, ap);
    va_end(ap);
    if (h->pf.notify)
        h->pf.notify(h->pf.ctx, m);
}

uint64_t bt_now(struct bt_host *h) { return h->pf.now_ms(h->pf.ctx); }
void bt_rand(struct bt_host *h, uint8_t *b, size_t n) { h->pf.random(h->pf.ctx, b, n); }

static const char *kind_name(uint8_t k)
{
    return k == BT_KIND_KEYBOARD ? "keyboard" : k == BT_KIND_MOUSE ? "mouse" : k == BT_KIND_OTHER ? "other" : k == BT_KIND_AUDIO ? "audio" : "unknown";
}

struct bt_conn *host_conn(struct bt_host *h, uint16_t handle)
{
    for (int i = 0; i < BT_MAX_CONN; i++)
        if (h->conns[i].used && h->conns[i].handle == handle)
            return &h->conns[i];
    return NULL;
}

static struct bt_conn *conn_by_addr(struct bt_host *h, const bt_addr_t *a)
{
    for (int i = 0; i < BT_MAX_CONN; i++)
        if (h->conns[i].used && bt_addr_eq(&h->conns[i].peer, a))
            return &h->conns[i];
    return NULL;
}

struct bt_dev *host_dev_of(struct bt_host *h, struct bt_conn *c)
{
    return c && c->dev >= 0 && c->dev < BT_MAX_DEV && h->devs[c->dev].used ? &h->devs[c->dev] : NULL;
}

static int bond_find(struct bt_host *h, const bt_addr_t *a, bool br)
{
    for (int i = 0; i < BT_MAX_BONDS; i++)
        if (h->bonds[i].valid && h->bonds[i].br == br && bt_addr_eq(&h->bonds[i].addr, a))
            return i;
    return -1;
}

/* The bond record for a connection, created (not yet valid) if needed. */
int host_bond_of(struct bt_host *h, struct bt_conn *c)
{
    struct bt_dev *d = host_dev_of(h, c);
    if (d && d->bond >= 0)
        return d->bond;
    int free_ = -1;
    for (int i = 0; i < BT_MAX_BONDS && free_ < 0; i++)
        if (!h->bonds[i].valid)
            free_ = i;
    if (free_ < 0)
        return -1;
    struct bt_bond *b = &h->bonds[free_];
    memset(b, 0, sizeof *b);
    b->addr = d ? d->addr : c->peer;
    b->addr_type = d ? d->addr_type : c->peer_type;
    b->br = !c->le;
    if (d) {
        memcpy(b->name, d->name, sizeof b->name);
        b->kind = d->kind;
        d->bond = free_;
    }
    return free_;
}

void host_save_bonds(struct bt_host *h)
{
    if (h->pf.save_bonds && !h->pf.save_bonds(h->pf.ctx, h->bonds, BT_MAX_BONDS))
        bt_log(h, BT_LOG_ERROR, "bonds: could not be saved");
}

static struct bt_dev *dev_find(struct bt_host *h, const bt_addr_t *a, bool br)
{
    for (int i = 0; i < BT_MAX_DEV; i++) {
        struct bt_dev *d = &h->devs[i];
        if (d->used && d->br == br && (bt_addr_eq(&d->addr, a) || bt_addr_eq(&d->cur, a)))
            return d;
    }
    return NULL;
}

static struct bt_dev *dev_add(struct bt_host *h, const bt_addr_t *a, uint8_t type, bool br)
{
    struct bt_dev *d = dev_find(h, a, br);
    if (d)
        return d;
    int victim = -1;
    uint64_t oldest = UINT64_MAX;
    for (int i = 0; i < BT_MAX_DEV; i++) {
        if (!h->devs[i].used) {
            victim = i;
            break;
        }
        bool busy = h->devs[i].bond >= 0;
        for (int k = 0; k < BT_MAX_CONN; k++)
            busy |= h->conns[k].used && h->conns[k].dev == i;
        if (!busy && h->devs[i].seen_ms < oldest) {
            oldest = h->devs[i].seen_ms;
            victim = i;
        }
    }
    if (victim < 0)
        return NULL;
    d = &h->devs[victim];
    memset(d, 0, sizeof *d);
    d->used = true;
    d->br = br;
    d->addr = d->cur = *a;
    d->addr_type = d->cur_type = type;
    d->bond = -1;
    d->battery = 255;
    d->seen_ms = bt_now(h);
    return d;
}

static void dev_from_bond(struct bt_host *h, int bi)
{
    struct bt_bond *b = &h->bonds[bi];
    struct bt_dev *d = dev_add(h, &b->addr, b->addr_type, b->br);
    if (!d)
        return;
    d->bond = bi;
    d->kind = b->kind;
    memcpy(d->name, b->name, sizeof d->name);
}

/* ---- adapter bring-up ---------------------------------------------------------- */

void bt_host_init(struct bt_host *h, const struct bt_platform *pf, uint16_t vendor, uint16_t product)
{
    memset(h, 0, sizeof *h);
    h->pf = *pf;
    h->vendor = vendor;
    h->product = product;
    h->pair_dev = -1;
    h->credits = 1;
    for (int i = 0; i < BT_MAX_DEV; i++)
        h->devs[i].bond = -1;
}

void bt_host_set_bonds(struct bt_host *h, const struct bt_bond *b, int n)
{
    memset(h->bonds, 0, sizeof h->bonds);
    memset(h->autoc, 0, sizeof h->autoc);
    for (int i = 0; i < n && i < BT_MAX_BONDS; i++)
        if (b[i].valid) {
            h->bonds[i] = b[i];
            dev_from_bond(h, i);
            /* 2.2: bonded headphones are connected when the adapter comes up */
            h->autoc[i].want = b[i].br && b[i].kind == BT_KIND_AUDIO;
        }
}

/* MediaTek MT7921 family (D-2.1-3): vendor register reads, a subsystem
 * reset, the firmware download through WMT commands (HCI vendor command
 * 0xFC6F, answered by a vendor event read from the control endpoint), then
 * "function on". The protocol is the one the Linux btmtk driver uses; it is
 * not otherwise documented. */
#define MTK_WMT_PATCH 0x01
#define MTK_WMT_FUNC 0x06

static int mtk_reg_read(struct bt_host *h, uint32_t reg, uint32_t *val)
{
    uint8_t b[4];
    int got = 0;
    int r = h->pf.control(h->pf.ctx, 0xC0, 0x63, (uint16_t)(reg >> 16), (uint16_t)reg, b, 4, &got);
    if (r < 0 || got != 4)
        return -1;
    *val = bt_get32(b);
    return 0;
}

static int mtk_uhw(struct bt_host *h, bool write, uint32_t reg, uint32_t *val)
{
    uint8_t b[4];
    int got = 0;
    if (write)
        bt_put32(b, *val);
    int r = h->pf.control(h->pf.ctx, write ? 0x5E : 0xDE, write ? 0x02 : 0x01, (uint16_t)(reg >> 16), (uint16_t)reg,
                          b, 4, &got);
    if (r < 0)
        return -1;
    if (!write)
        *val = bt_get32(b);
    return 0;
}

/* One WMT command; returns the flag byte (and the 16-bit status for
 * FUNC_CTRL) of its event, or -1. */
static int mtk_wmt(struct bt_host *h, uint8_t op, uint8_t flag, const uint8_t *data, uint16_t dlen, uint16_t *status)
{
    uint8_t cmd[3 + 5 + 256];
    if (dlen > 250 + 4)
        return -1;
    bt_put16(cmd, 0xFC6F);
    cmd[2] = (uint8_t)(5 + dlen);
    cmd[3] = 1; /* direction: host to chip */
    cmd[4] = op;
    bt_put16(cmd + 5, (uint16_t)(dlen + 1));
    cmd[7] = flag;
    memcpy(cmd + 8, data, dlen);
    int got = 0;
    if (h->pf.control(h->pf.ctx, 0x20, 0, 0, 0, cmd, (uint16_t)(8 + dlen), &got) < 0)
        return -1;
    /* The event comes back on the control endpoint: poll until it is there. */
    for (int tries = 0; tries < 2000; tries++) {
        uint8_t ev[64];
        got = 0;
        if (h->pf.control(h->pf.ctx, 0xC0, 0x01, 0x30, 0, ev, sizeof ev, &got) < 0)
            return -1;
        if (got > 0) {
            if (got < 7 || ev[0] != 0xE4 || ev[1] + 2 > got || ev[3] != op)
                return -1;
            if (status)
                *status = got >= 9 ? (uint16_t)(ev[7] << 8 | ev[8]) : 0;
            return ev[6];
        }
        if (h->pf.sleep_ms)
            h->pf.sleep_ms(h->pf.ctx, 1);
    }
    return -1;
}

static bool mtk_setup(struct bt_host *h)
{
    uint32_t id = 0, ver = 0, flavor = 0;
    if (mtk_reg_read(h, 0x70010200, &id) || mtk_reg_read(h, 0x80021004, &ver) ||
        mtk_reg_read(h, 0x70010020, &flavor)) {
        snprintf(h->fw_status, sizeof h->fw_status, "cannot read the chip id");
        return false;
    }
    if (id != 0x7961) {
        snprintf(h->fw_status, sizeof h->fw_status, "unsupported MediaTek chip %#x", (unsigned)id);
        return false;
    }
    char name[64];
    snprintf(name, sizeof name, "mediatek/BT_RAM_CODE_MT%04x_1%s_%x_hdr.bin", (unsigned)(id & 0xFFFF),
             (flavor & 0x80) ? "a" : "", (unsigned)((ver & 0xFF) + 1));
    const uint8_t *fw = NULL;
    size_t len = 0;
    if (!h->pf.firmware || !h->pf.firmware(h->pf.ctx, name, &fw, &len)) {
        snprintf(h->fw_status, sizeof h->fw_status, "firmware %s missing", name);
        return false;
    }
    /* Subsystem reset, as the Linux driver does for MT7921 before a download. */
    uint32_t v = 0x00010001;
    mtk_uhw(h, true, 0x74011890, &v); /* endpoint reset option */
    mtk_uhw(h, false, 0x740003A0, &v);
    v = 1;
    mtk_uhw(h, true, 0x70002610, &v); /* BT subsystem reset */
    v = 0xFF;
    mtk_uhw(h, true, 0x74000024, &v);
    mtk_uhw(h, false, 0x74000024, &v);
    v = 0xFF;
    mtk_uhw(h, true, 0x74000308, &v);
    mtk_uhw(h, false, 0x74000308, &v);
    if (h->pf.sleep_ms)
        h->pf.sleep_ms(h->pf.ctx, 20);
    v = 0;
    mtk_uhw(h, true, 0x70002610, &v);
    bool done = false;
    for (int i = 0; i < 100 && !done; i++) {
        v = 0;
        if (!mtk_uhw(h, false, 0x70002510, &v) && (v & 0x100))
            done = true;
        else if (h->pf.sleep_ms)
            h->pf.sleep_ms(h->pf.ctx, 10);
    }
    if (!done) {
        snprintf(h->fw_status, sizeof h->fw_status, "subsystem reset did not complete");
        return false;
    }
    /* Firmware image: 32-byte header, 64-byte global descriptor, then a
     * 64-byte map per section; every offset and size is checked. */
    if (len < 96)
        goto bad;
    uint32_t nsec = bt_get32(fw + 32 + 12);
    if (nsec == 0 || nsec > 16 || 96 + 64 * (size_t)nsec > len)
        goto bad;
    size_t total = 0;
    unsigned sent = 0;
    for (uint32_t i = 0; i < nsec; i++) {
        const uint8_t *map = fw + 96 + 64 * i;
        uint32_t off = bt_get32(map + 4), dlsize = bt_get32(map + 16);
        if (!dlsize)
            continue;
        if (off > len || dlsize > len - off)
            goto bad;
        uint8_t q[54];
        q[0] = 0; /* legacy download mode */
        memcpy(q + 1, map + 12, 53);
        int st = -1;
        for (int retry = 0; retry < 20; retry++) {
            st = mtk_wmt(h, MTK_WMT_PATCH, 0, q, sizeof q, NULL);
            if (st != 1) /* 1 = in progress: wait and ask again */
                break;
            if (h->pf.sleep_ms)
                h->pf.sleep_ms(h->pf.ctx, 100);
        }
        if (st < 0) {
            snprintf(h->fw_status, sizeof h->fw_status, "section %u: no answer", (unsigned)i);
            return false;
        }
        if (st == 2) /* already there */
            continue;
        for (uint32_t done_ = 0; done_ < dlsize;) {
            uint32_t n = dlsize - done_ > 250 ? 250 : dlsize - done_;
            uint8_t flag = done_ == 0 ? 1 : (done_ + n >= dlsize ? 3 : 2);
            if (mtk_wmt(h, MTK_WMT_PATCH, flag, fw + off + done_, (uint16_t)n, NULL) < 0) {
                snprintf(h->fw_status, sizeof h->fw_status, "section %u: download failed", (unsigned)i);
                return false;
            }
            done_ += n;
        }
        total += dlsize;
        sent++;
    }
    if (h->pf.sleep_ms)
        h->pf.sleep_ms(h->pf.ctx, 100);
    v = 0x00010001;
    mtk_uhw(h, true, 0x74011890, &v);
    uint8_t on = 1;
    uint16_t status = 0;
    if (mtk_wmt(h, MTK_WMT_FUNC, 0, &on, 1, &status) < 0) {
        snprintf(h->fw_status, sizeof h->fw_status, "function on failed");
        return false;
    }
    snprintf(h->fw_status, sizeof h->fw_status, "%s, %u/%u sections, %zu bytes", name, sent, (unsigned)nsec, total);
    bt_log(h, BT_LOG_INFO, "mediatek: firmware %s loaded (%u of %u sections, %zu bytes)", name, sent, (unsigned)nsec, total);
    return true;
bad:
    snprintf(h->fw_status, sizeof h->fw_status, "firmware %s is malformed", name);
    return false;
}

static void init_sequence(struct bt_host *h)
{
    static const uint8_t evmask[8] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x1F, 0xFF, 0x3F };
    static const uint8_t le_evmask[8] = { 0x1F, 0, 0, 0, 0, 0, 0, 0 };
    static const uint8_t le_host[2] = { 1, 0 };
    static const uint8_t one = 1, two = 2;
    static const uint8_t cod[3] = { 0x0C, 0x01, 0x00 }; /* computer, laptop */
    uint8_t name[248] = { 0 };
    memcpy(name, "Aurora", 6);
    hci_reset_queues(h);
    h->state = BT_INIT;
    hci_cmd(h, 0x0C03, NULL, 0);           /* Reset */
    hci_cmd(h, 0x1001, NULL, 0);           /* Read Local Version Information */
    hci_cmd(h, 0x1009, NULL, 0);           /* Read BD_ADDR */
    hci_cmd(h, 0x1005, NULL, 0);           /* Read Buffer Size */
    hci_cmd(h, 0x2002, NULL, 0);           /* LE Read Buffer Size */
    hci_cmd(h, 0x0C01, evmask, 8);         /* Set Event Mask */
    hci_cmd(h, 0x2001, le_evmask, 8);      /* LE Set Event Mask */
    hci_cmd(h, 0x0C6D, le_host, 2);        /* Write LE Host Supported */
    hci_cmd(h, 0x0C56, &one, 1);           /* Write Simple Pairing Mode */
    hci_cmd(h, 0x0C45, &two, 1);           /* Write Inquiry Mode: extended */
    hci_cmd(h, 0x0C24, cod, 3);            /* Write Class of Device */
    hci_cmd(h, 0x0C13, name, 248);         /* Write Local Name */
    h->init_step = 1;
}

static void set_scan(struct bt_host *h, bool on, bool active)
{
    if (on == h->scanning && active == h->scan_active)
        return;
    uint8_t off[2] = { 0, 0 };
    if (h->scanning)
        hci_cmd(h, 0x200C, off, 2);
    h->scanning = on;
    h->scan_active = active;
    if (on) {
        uint8_t p[7] = { active ? 1 : 0, 0x60, 0x00, 0x30, 0x00, 0, 0 };
        hci_cmd(h, 0x200B, p, 7);
        uint8_t en[2] = { 1, 0 };
        hci_cmd(h, 0x200C, en, 2);
    }
}

static void update_page_scan(struct bt_host *h)
{
    bool any = false;
    for (int i = 0; i < BT_MAX_BONDS; i++)
        any |= h->bonds[i].valid && h->bonds[i].br;
    uint8_t v = any ? 0x02 : 0x00; /* page scan: bonded classic devices reconnect to us */
    hci_cmd(h, 0x0C1A, &v, 1);
}

/* Background work: keep scanning while a bonded LE device is away. */
static void reconsider(struct bt_host *h)
{
    if (h->state != BT_ON)
        return;
    bool want = h->discovering;
    for (int i = 0; i < BT_MAX_BONDS && !want; i++) {
        if (!h->bonds[i].valid || h->bonds[i].br)
            continue;
        bool connected = false;
        for (int k = 0; k < BT_MAX_CONN; k++)
            connected |= h->conns[k].used && h->conns[k].le && bt_addr_eq(&h->conns[k].peer, &h->bonds[i].addr);
        struct bt_dev *d = dev_find(h, &h->bonds[i].addr, false);
        for (int k = 0; d && k < BT_MAX_CONN; k++)
            connected |= h->conns[k].used && h->conns[k].dev == (int)(d - h->devs);
        want |= !connected;
    }
    if (h->pair_dev >= 0 && !h->devs[h->pair_dev].br) {
        bool conn = false;
        for (int k = 0; k < BT_MAX_CONN; k++)
            conn |= h->conns[k].used && h->conns[k].dev == h->pair_dev;
        want |= !conn;
    }
    set_scan(h, want && !h->connecting, h->discovering);
}

static void went_on(struct bt_host *h)
{
    h->state = BT_ON;
    char a[18];
    bt_addr_fmt(&h->addr, a);
    bt_log(h, BT_LOG_INFO, "adapter on: %s, %04x:%04x, HCI version %u, manufacturer %u, ACL %ux%u, LE %ux%u", a,
           h->vendor, h->product, h->hci_ver, h->manufacturer, h->acl_mtu, h->acl_total, h->le_mtu, h->le_total);
    bt_notify(h, "state on %s", a);
    update_page_scan(h);
    reconsider(h);
    uint64_t now = bt_now(h);
    for (int i = 0; i < BT_MAX_BONDS; i++)
        if (h->autoc[i].want) { /* 2.2: page bonded headphones shortly after power on */
            h->autoc[i].lost_ms = now;
            h->autoc[i].next_ms = now + 1000;
        }
    h->paging = false;
}

void bt_host_power(struct bt_host *h, bool on)
{
    h->want_on = on;
    if (!on) {
        for (int i = 0; i < BT_MAX_CONN; i++)
            if (h->conns[i].used)
                host_disconnect(h, &h->conns[i], 0x15);
        set_scan(h, false, false);
        uint8_t off = 0;
        hci_cmd(h, 0x0C1A, &off, 1);
        h->state = BT_OFF;
        bt_notify(h, "state off");
        return;
    }
    if (h->state == BT_ON || h->state == BT_INIT)
        return;
    h->fw_status[0] = 0;
    if (h->vendor == 0x0e8d && h->product == 0x0608) {
        bt_log(h, BT_LOG_INFO, "mediatek: RZ608 (MT7921 family): loading firmware");
        if (!mtk_setup(h)) {
            bt_log(h, BT_LOG_ERROR, "mediatek: %s", h->fw_status);
            bt_notify(h, "state failed %s", h->fw_status);
            h->state = BT_FAILED;
            return;
        }
    }
    init_sequence(h);
}

/* ---- connections ------------------------------------------------------------------ */

static struct bt_conn *conn_new(struct bt_host *h, uint16_t handle, bool le, const bt_addr_t *a, uint8_t type)
{
    for (int i = 0; i < BT_MAX_CONN; i++)
        if (!h->conns[i].used) {
            struct bt_conn *c = &h->conns[i];
            memset(c, 0, sizeof *c);
            c->used = true;
            c->handle = handle;
            c->le = le;
            c->peer = *a;
            c->peer_type = type;
            c->mtu = 23;
            c->since_ms = bt_now(h);
            c->next_cid = 0x0040;
            c->dev = -1;
            c->avrcp.want_vol = c->avrcp.dev_vol = -1; /* 2.2: no volume to send yet */
            smp_init(h, c);
            struct bt_dev *d = le ? dev_find(h, a, false) : dev_add(h, a, BT_ADDR_BREDR, true);
            if (!d && le)
                d = dev_add(h, a, type, false);
            if (d)
                c->dev = (int)(d - h->devs);
            return c;
        }
    return NULL;
}

void host_disconnect(struct bt_host *h, struct bt_conn *c, uint8_t reason)
{
    uint8_t p[3];
    bt_put16(p, c->handle);
    p[2] = reason;
    hci_cmd(h, 0x0406, p, 3);
}

static void conn_gone(struct bt_host *h, struct bt_conn *c, uint8_t reason)
{
    struct aurora_input_event ev[24];
    int k = hidmap_release_all(&c->hid, ev, 24);
    if (k)
        h->pf.input(h->pf.ctx, ev, k);
    char a[18];
    bt_addr_fmt(&c->peer, a);
    if (c->pairing && smp_active(c))
        host_pair_result(h, c, false, "disconnected during pairing");
    else if (c->pairing && !c->le && c->br_step < BR_READY && c->reason == R_PAIR)
        host_pair_result(h, c, false, "disconnected during pairing");
    if (c->audio)
        audio_conn_gone(h, c, reason);
    struct bt_dev *d = host_dev_of(h, c);
    bt_log(h, BT_LOG_INFO, "disconnected %s (%s, reason %#x)", a, d && d->name[0] ? d->name : "?", reason);
    bt_notify(h, "disconnected %s %#x", d ? (bt_addr_fmt(&d->addr, a), a) : a, reason);
    /* Buffers the controller held for this link are free again. */
    uint16_t back = c->acl_outstanding;
    c->acl_outstanding = 0;
    if (c->le && !h->le_shared)
        h->le_free = (uint16_t)(h->le_free + back > h->le_total ? h->le_total : h->le_free + back);
    else
        h->acl_free = (uint16_t)(h->acl_free + back > h->acl_total ? h->acl_total : h->acl_free + back);
    c->used = false;
    reconsider(h);
}

static void le_connect(struct bt_host *h, const bt_addr_t *a, uint8_t type)
{
    if (h->connecting)
        return;
    set_scan(h, false, false);
    uint8_t p[25] = { 0 };
    bt_put16(p, 0x0060);
    bt_put16(p + 2, 0x0030);
    p[4] = 0;          /* initiator filter policy: the given peer */
    p[5] = type;
    memcpy(p + 6, a->b, 6);
    p[12] = 0;         /* own address: public */
    bt_put16(p + 13, 0x0006);
    bt_put16(p + 15, 0x000C);
    bt_put16(p + 17, 0);
    bt_put16(p + 19, 0x00C8);
    hci_cmd(h, 0x200D, p, 25);
    h->connecting = true;
    h->connect_addr = *a;
    h->connect_type = type;
    h->connect_ms = bt_now(h);
}

void host_pair_result(struct bt_host *h, struct bt_conn *c, bool ok, const char *why)
{
    char a[18];
    struct bt_dev *d = host_dev_of(h, c);
    bt_addr_fmt(d ? &d->addr : &c->peer, a);
    c->pairing = false;
    if (ok) {
        h->pairings_ok++;
        int bi = host_bond_of(h, c);
        if (bi >= 0 && d) {
            h->bonds[bi].valid = true;
            h->bonds[bi].kind = d->kind;
            memcpy(h->bonds[bi].name, d->name, sizeof d->name);
            d->bond = bi;
            if (!bt_addr_eq(&h->bonds[bi].addr, &d->addr)) {
                d->addr = h->bonds[bi].addr; /* identity address learned */
                d->addr_type = h->bonds[bi].addr_type;
            }
        }
        host_save_bonds(h);
        bt_log(h, BT_LOG_INFO, "paired with %s (%s): %s", a, d ? d->name : "?", why);
        bt_notify(h, "paired %s %s", a, why);
        if (h->pair_dev >= 0 && d && h->pair_dev == (int)(d - h->devs))
            h->pair_dev = -1;
        if (!c->le)
            update_page_scan(h);
        else if (c->encrypted && !c->gatt_done)
            gatt_start(h, c); /* HID over GATT needs the encrypted link */
        return;
    }
    h->pairings_failed++;
    bt_log(h, BT_LOG_WARN, "pairing with %s failed: %s", a, why);
    bt_notify(h, "pair-failed %s %s", a, why);
    if (d && d->bond >= 0 && !h->bonds[d->bond].valid)
        d->bond = -1;
    if (h->pair_dev >= 0 && d && h->pair_dev == (int)(d - h->devs))
        h->pair_dev = -1;
    host_disconnect(h, c, 0x05);
}

void host_hid_ready(struct bt_host *h, struct bt_conn *c)
{
    struct bt_dev *d = host_dev_of(h, c);
    char a[18];
    bt_addr_fmt(d ? &d->addr : &c->peer, a);
    if (hidmap_init(&c->hid, c->hid.rmap, c->hid.rmap_len) != 0) {
        bt_log(h, BT_LOG_WARN, "hid: %s: report descriptor (%u bytes) not usable", a, c->hid.rmap_len);
        bt_notify(h, "hid-failed %s", a);
        return;
    }
    const struct hid_layout *L = &c->hid.lay;
    uint8_t kind = L->keys.present ? BT_KIND_KEYBOARD : BT_KIND_MOUSE;
    if (d) {
        d->kind = kind;
        if (d->bond >= 0 && h->bonds[d->bond].kind != kind) {
            h->bonds[d->bond].kind = kind;
            host_save_bonds(h);
        }
    }
    if (c->reason == R_AUTO || c->reason == R_INCOMING)
        h->reconnects++;
    bt_log(h, BT_LOG_INFO, "hid: %s (%s) ready: %s, report map %u bytes, %d reports%s", a, d ? d->name : "?",
           kind_name(kind), c->hid.rmap_len, c->le ? c->nreports : 1, c->reason == R_PAIR ? "" : " (reconnected)");
    bt_notify(h, "connected %s %s %s", a, kind_name(kind), c->le ? "le" : "br");
}

void host_battery(struct bt_host *h, struct bt_conn *c, uint8_t level)
{
    struct bt_dev *d = host_dev_of(h, c);
    if (!d || level > 100)
        return;
    d->battery = level;
    char a[18];
    bt_addr_fmt(&d->addr, a);
    bt_notify(h, "battery %s %u", a, level);
}

static void start_le_encryption(struct bt_host *h, struct bt_conn *c, const struct bt_bond *b)
{
    uint8_t p[28];
    bt_put16(p, c->handle);
    memcpy(p + 2, b->rand, 8);
    bt_put16(p + 10, b->ediv);
    memcpy(p + 12, b->ltk, 16);
    hci_cmd(h, 0x2019, p, 28);
}

void host_security_request(struct bt_host *h, struct bt_conn *c, uint8_t auth)
{
    (void)auth;
    struct bt_dev *d = host_dev_of(h, c);
    if (c->encrypted)
        return;
    if (d && d->bond >= 0 && h->bonds[d->bond].valid)
        start_le_encryption(h, c, &h->bonds[d->bond]);
    else if (c->reason == R_PAIR && !smp_active(c))
        smp_start(h, c);
}

/* ---- classic HID channels ---------------------------------------------------------- */

bool host_accept_psm(struct bt_host *h, struct bt_conn *c, uint16_t psm)
{
    struct bt_dev *d = host_dev_of(h, c);
    if (c->le)
        return false;
    if (psm == PSM_SDP)
        return true; /* 2.2: our SDP server (public records, no security needed) */
    if (psm == PSM_AVDTP || psm == PSM_AVCTP) /* 2.2: a bonded audio device on an authenticated link */
        return c->audio && d && d->bond >= 0 && h->bonds[d->bond].valid &&
               (c->encrypted || c->authenticated || c->reason == R_INCOMING);
    if (psm != PSM_HIDC && psm != PSM_HIDI)
        return false;
    if (c->audio)
        return false;
    /* Only bonded devices (HID 1.1: security mode 4). The device may open
     * its channels before our Encryption Change event is processed (they
     * travel on different USB endpoints), so a bonded device that is
     * authenticating with its link key is accepted too; no HID data is
     * used before the link is encrypted (host_chan_data, br_try_ready). */
    return d && d->bond >= 0 && h->bonds[d->bond].valid && (c->encrypted || c->reason == R_INCOMING);
}

static void br_try_ready(struct bt_host *h, struct bt_conn *c)
{
    struct bt_chan *ctl = l2cap_chan_psm(c, PSM_HIDC), *intr = l2cap_chan_psm(c, PSM_HIDI);
    if (!ctl || !intr || ctl->state != 3 || intr->state != 3 || c->br_step == BR_READY || !c->encrypted)
        return;
    c->br_step = BR_READY;
    c->gatt_done = true;
    if (c->reason == R_PAIR)
        host_pair_result(h, c, true, "Secure Simple Pairing, authenticated");
    host_hid_ready(h, c);
}

void host_chan_open(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch)
{
    if (ch->le_coc) {
        bt_notify(h, "l2cap-open %#x", ch->psm);
        return;
    }
    if (ch->psm == PSM_SDP && ch->incoming)
        return; /* our server: requests arrive as data */
    if (ch->psm == PSM_AVDTP) {
        a2dp_chan_open(h, c, ch);
        return;
    }
    if (ch->psm == PSM_AVCTP) {
        avrcp_chan_open(h, c, ch);
        return;
    }
    if (ch->psm == PSM_SDP && c->br_step == BR_SDP) {
        sdp_start(h, c, ch);
    } else if (ch->psm == PSM_HIDC && c->br_step == BR_HIDC) {
        c->br_step = BR_HIDI;
        l2cap_connect(h, c, PSM_HIDI);
    } else {
        br_try_ready(h, c);
    }
}

void host_chan_closed(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch)
{
    if (ch->psm == PSM_AVDTP) {
        a2dp_chan_closed(h, c, ch);
        return;
    }
    if (ch->psm == PSM_AVCTP) {
        avrcp_chan_closed(h, c, ch);
        return;
    }
    if (ch->psm == PSM_SDP && ch->incoming)
        return;
    if (!c->le && (ch->psm == PSM_HIDC || ch->psm == PSM_HIDI) && c->br_step == BR_READY) {
        struct aurora_input_event ev[24];
        int k = hidmap_release_all(&c->hid, ev, 24);
        if (k)
            h->pf.input(h->pf.ctx, ev, k);
        c->br_step = BR_WAIT_DEVICE;
        c->hid.ready = false;
    }
    if (c->br_step == BR_SDP && ch->psm == PSM_SDP && c->reason == R_PAIR)
        host_pair_result(h, c, false, "SDP channel refused");
}

void host_sdp_done(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch, bool ok)
{
    if (c->sdp_what == SDP_WANT_AUDIO) { /* 2.2 */
        int r = ok ? sdp_audio_info(c->sdp_buf, c->sdp_len, &c->sdpa) : -1;
        c->br_step = BR_IDLE;
        l2cap_close(h, c, ch);
        if (r != 0 || !c->sdpa.a2dp_sink || (c->sdpa.avdtp_psm && c->sdpa.avdtp_psm != PSM_AVDTP)) {
            bt_log(h, BT_LOG_WARN, "sdp: no usable A2DP sink record (%d, PSM %#x)", r, c->sdpa.avdtp_psm);
            if (c->reason == R_PAIR)
                host_pair_result(h, c, false, "no audio sink service");
            return;
        }
        bt_log(h, BT_LOG_INFO, "sdp: A2DP sink (A2DP %x.%x, AVDTP %x.%x); AVRCP target %s (version %x.%x, features %#x)",
               c->sdpa.a2dp_ver >> 8, c->sdpa.a2dp_ver & 0xFF, c->sdpa.avdtp_ver >> 8, c->sdpa.avdtp_ver & 0xFF,
               c->sdpa.avrcp_tg ? "present" : "absent", c->sdpa.avrcp_ver >> 8, c->sdpa.avrcp_ver & 0xFF,
               c->sdpa.tg_features);
        if (c->reason == R_PAIR) {
            int bi = host_bond_of(h, c);
            host_pair_result(h, c, true, bi >= 0 && h->bonds[bi].auth
                                             ? "Secure Simple Pairing, authenticated"
                                             : "Secure Simple Pairing, Just Works (unauthenticated)");
        }
        c->br_step = BR_READY;
        a2dp_connect(h, c);
        return;
    }
    uint16_t pc = PSM_HIDC, pi = PSM_HIDI;
    int n = ok ? sdp_find_hid_descriptor(c->sdp_buf, c->sdp_len, c->hid.rmap, sizeof c->hid.rmap, &pc, &pi) : -1;
    c->br_step = BR_IDLE; /* closing the SDP channel is not a refusal (host_chan_closed) */
    l2cap_close(h, c, ch);
    if (n <= 0 || pc != PSM_HIDC || pi != PSM_HIDI) {
        bt_log(h, BT_LOG_WARN, "sdp: no usable HID record (%d, PSMs %#x/%#x)", n, pc, pi);
        if (c->reason == R_PAIR)
            host_pair_result(h, c, false, "no HID service record");
        return;
    }
    c->hid.rmap_len = (uint16_t)n;
    int bi = host_bond_of(h, c);
    if (bi >= 0) {
        memcpy(h->bonds[bi].rmap, c->hid.rmap, (size_t)n);
        h->bonds[bi].rmap_len = (uint16_t)n;
    }
    bt_log(h, BT_LOG_INFO, "sdp: HID descriptor %d bytes, control PSM %#x, interrupt PSM %#x", n, pc, pi);
    c->br_step = BR_HIDC;
    l2cap_connect(h, c, PSM_HIDC);
}

void host_chan_data(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch, const uint8_t *d, size_t n)
{
    if (ch->le_coc) {
        /* l2test: the simulator's echo service returns the SDU reversed. */
        bool ok = true;
        for (size_t i = 0; i < n; i++)
            ok &= d[i] == (uint8_t)((n - 1 - i) * 7 + 3);
        bt_notify(h, "l2test-echo %zu %s", n, ok ? "ok" : "bad");
        return;
    }
    if (ch->psm == PSM_SDP) {
        if (ch->incoming)
            sdp_server(h, c, ch, d, n);
        else
            sdp_data(h, c, ch, d, n);
        return;
    }
    if (ch->psm == PSM_AVDTP) {
        if (ch->lcid == c->a2dp.sig_lcid)
            a2dp_sig(h, c, d, n); /* data on the media channel (from a sink) is ignored */
        return;
    }
    if (ch->psm == PSM_AVCTP) {
        avrcp_data(h, c, ch, d, n);
        return;
    }
    if (ch->psm == PSM_HIDI && n >= 1 && d[0] == 0xA1 && c->hid.ready && c->encrypted) { /* DATA | Input */
        const uint8_t *body = d + 1;
        size_t bl = n - 1;
        uint8_t id = 0;
        if (c->hid.lay.uses_report_ids) {
            if (!bl)
                return;
            id = body[0];
            body++;
            bl--;
        }
        struct aurora_input_event ev[24];
        int k = hidmap_report(&c->hid, id, body, bl, ev, 24);
        if (k > 0)
            h->pf.input(h->pf.ctx, ev, k);
    }
}

/* ---- events --------------------------------------------------------------------------- */

static void cmd_complete(struct bt_host *h, uint16_t op, const uint8_t *r, size_t n)
{
    uint8_t st = n ? r[0] : 0xFF;
    if (st && op != 0x0C6D)
        bt_log(h, BT_LOG_WARN, "hci: command %04x failed (status %#x)", op, st);
    switch (op) {
    case 0x1001:
        if (n >= 9 && !st) {
            h->hci_ver = r[1];
            h->manufacturer = bt_get16(r + 5);
        }
        break;
    case 0x1009:
        if (n >= 7 && !st)
            memcpy(h->addr.b, r + 1, 6);
        break;
    case 0x1005:
        if (n >= 8 && !st) {
            h->acl_mtu = bt_get16(r + 1);
            h->acl_total = h->acl_free = bt_get16(r + 4);
            if (h->acl_mtu < 27)
                h->acl_mtu = 27;
            if (!h->acl_total)
                h->acl_total = h->acl_free = 1;
        }
        break;
    case 0x2002:
        if (n >= 4 && !st) {
            h->le_mtu = bt_get16(r + 1);
            h->le_total = h->le_free = r[3];
            h->le_shared = !h->le_mtu || !h->le_total;
        }
        break;
    case 0x0C13: /* the last command of the init sequence */
        if (h->state == BT_INIT)
            went_on(h);
        break;
    case 0x200E:
        break;
    case 0x0402:
        h->inquiring = false;
        break;
    default:
        break;
    }
}

static void cmd_status(struct bt_host *h, uint16_t op, uint8_t st)
{
    if (!st)
        return;
    bt_log(h, BT_LOG_WARN, "hci: command %04x refused (status %#x)", op, st);
    if (op == 0x200D) {
        h->connecting = false;
        reconsider(h);
    } else if (op == 0x0405 && h->paging) {
        h->paging = false; /* 2.2: the page was refused (e.g. already connected); the next tick retries */
    } else if (op == 0x0405 && h->pair_dev >= 0) {
        char a[18];
        bt_addr_fmt(&h->devs[h->pair_dev].addr, a);
        bt_notify(h, "pair-failed %s cannot connect", a);
        h->pair_dev = -1;
    } else if (op == 0x0401) {
        h->inquiring = false;
    }
}

static uint8_t kind_from_appearance(uint16_t ap)
{
    if (ap == 0x03C1)
        return BT_KIND_KEYBOARD;
    if (ap == 0x03C2)
        return BT_KIND_MOUSE;
    return (ap >> 6) == 0x0F ? BT_KIND_OTHER : BT_KIND_UNKNOWN;
}

static void adv_report(struct bt_host *h, const uint8_t *p, size_t n)
{
    if (n < 1)
        return;
    size_t off = 1;
    for (int r = 0; r < p[0] && r < 8; r++) {
        if (off + 9 > n)
            return;
        uint8_t evt = p[off], type = p[off + 1];
        bt_addr_t a;
        memcpy(a.b, p + off + 2, 6);
        uint8_t dl = p[off + 8];
        if (off + 9 + dl + 1 > n || dl > 31)
            return;
        const uint8_t *ad = p + off + 9;
        int8_t rssi = (int8_t)p[off + 9 + dl];
        off += 10 + dl;
        /* Resolve private addresses against the bonds' IRKs. */
        struct bt_dev *d = dev_find(h, &a, false);
        if (!d && type == 1 && (a.b[5] & 0xC0) == 0x40)
            for (int i = 0; i < BT_MAX_BONDS && !d; i++)
                if (h->bonds[i].valid && !h->bonds[i].br && h->bonds[i].has_irk && bt_rpa_matches(&a, h->bonds[i].irk)) {
                    d = dev_find(h, &h->bonds[i].addr, false);
                    if (d) {
                        d->cur = a;
                        d->cur_type = type;
                    }
                }
        bool hid = false, isnew = !d;
        char name[BT_NAME_MAX] = { 0 };
        uint16_t appearance = 0;
        uint8_t flags = 0;
        for (size_t i = 0; i + 1 < dl;) {
            uint8_t l = ad[i];
            if (!l || i + 1 + l > dl)
                break;
            uint8_t t = ad[i + 1];
            const uint8_t *v = ad + i + 2;
            size_t vl = (size_t)l - 1;
            if (t == 0x01 && vl >= 1)
                flags = v[0];
            else if ((t == 0x08 || t == 0x09) && vl) {
                size_t m = vl < sizeof name - 1 ? vl : sizeof name - 1;
                for (size_t k = 0; k < m; k++)
                    name[k] = (v[k] >= 0x20 && v[k] < 0x7F) ? (char)v[k] : '?';
                name[m] = 0;
            } else if (t == 0x19 && vl >= 2)
                appearance = bt_get16(v);
            else if ((t == 0x02 || t == 0x03) && vl >= 2)
                for (size_t k = 0; k + 1 < vl; k += 2)
                    hid |= bt_get16(v + k) == 0x1812;
            i += 1 + (size_t)l;
        }
        if (!d) {
            /* Only keep what the user may want: discoverable HID devices. */
            if (!h->discovering || evt > 1 || !((flags & 0x03) || hid || name[0]))
                continue;
            d = dev_add(h, &a, type, false);
            if (!d)
                continue;
        }
        d->seen_ms = bt_now(h);
        d->rssi = rssi;
        d->connectable = evt == 0 || evt == 1;
        if (evt != 4) /* a scan response carries no flags */
            d->discoverable = (flags & 0x03) != 0;
        bool renamed = name[0] && strcmp(name, d->name);
        if (renamed)
            memcpy(d->name, name, sizeof name);
        if (appearance)
            d->kind = kind_from_appearance(appearance);
        if (h->discovering && (isnew || renamed || d->disc_gen != h->disc_gen)) {
            d->disc_gen = h->disc_gen; /* every device once per discovery, even if known */
            char as[18];
            bt_addr_fmt(&d->addr, as);
            bt_notify(h, "device %s le %s %d %s", as, kind_name(d->kind), rssi, d->name[0] ? d->name : "-");
        }
        /* A bonded device (or the one being paired) is advertising: connect. */
        if (!d->connectable || h->connecting || conn_by_addr(h, &d->cur) || conn_by_addr(h, &d->addr))
            continue;
        bool bonded = d->bond >= 0 && h->bonds[d->bond].valid;
        bool pairing = h->pair_dev == (int)(d - h->devs);
        if (bonded || pairing)
            le_connect(h, &a, type);
    }
}

static void le_conn_complete(struct bt_host *h, const uint8_t *p, size_t n, bool enhanced)
{
    if (n < (enhanced ? 30u : 18u))
        return;
    uint8_t st = p[0];
    uint16_t handle = bt_get16(p + 1) & 0x0FFF;
    uint8_t role = p[3], type = p[4];
    bt_addr_t a;
    memcpy(a.b, p + 5, 6);
    h->connecting = false;
    if (st) {
        if (st != 0x02) /* 0x02: cancelled by us */
            bt_log(h, BT_LOG_WARN, "le: connection failed (status %#x)", st);
        reconsider(h);
        return;
    }
    if (role != 0) { /* we never advertise; refuse peripheral role */
        uint8_t q[3];
        bt_put16(q, handle);
        q[2] = 0x13;
        hci_cmd(h, 0x0406, q, 3);
        return;
    }
    struct bt_conn *c = conn_new(h, handle, true, &a, type);
    if (!c) {
        uint8_t q[3];
        bt_put16(q, handle);
        q[2] = 0x0D; /* limited resources */
        hci_cmd(h, 0x0406, q, 3);
        return;
    }
    c->central = true;
    struct bt_dev *d = host_dev_of(h, c);
    char as[18];
    bt_addr_fmt(d ? &d->addr : &a, as);
    bool bonded = d && d->bond >= 0 && h->bonds[d->bond].valid;
    bt_log(h, BT_LOG_INFO, "le: connected to %s (%s, handle %#x)%s", as, d && d->name[0] ? d->name : "?", handle,
           bonded ? ", bonded: encrypting" : "");
    gatt_exchange_mtu(h, c);
    if (bonded) {
        c->reason = R_AUTO;
        start_le_encryption(h, c, &h->bonds[d->bond]);
    } else if (h->pair_dev >= 0 && d && h->pair_dev == (int)(d - h->devs)) {
        c->reason = R_PAIR;
        smp_start(h, c);
    } else {
        host_disconnect(h, c, 0x13);
    }
    reconsider(h);
}

static void encryption_change(struct bt_host *h, const uint8_t *p, size_t n)
{
    if (n < 4)
        return;
    struct bt_conn *c = host_conn(h, bt_get16(p + 1) & 0x0FFF);
    if (!c)
        return;
    bool ok = p[0] == 0 && p[3] != 0;
    c->encrypted = ok;
    char as[18];
    struct bt_dev *d = host_dev_of(h, c);
    bt_addr_fmt(d ? &d->addr : &c->peer, as);
    if (c->le) {
        if (smp_active(c)) {
            smp_encrypted(h, c, ok); /* pairing ends with the key distribution (host_pair_result) */
            return;
        }
        if (!ok) {
            bt_log(h, BT_LOG_WARN, "le: %s: encryption failed (status %#x); the device may have lost the bond", as,
                   p[0]);
            bt_notify(h, "bond-lost %s", as);
            host_disconnect(h, c, 0x05);
            return;
        }
        if (!c->gatt_done && c->gatt_step == 0)
            gatt_start(h, c);
        return;
    }
    if (!ok) {
        bt_log(h, BT_LOG_WARN, "br: %s: encryption failed (status %#x)", as, p[0]);
        host_disconnect(h, c, 0x05);
        return;
    }
    if (c->audio) { /* 2.2 */
        if (c->reason == R_PAIR && c->br_step == BR_ENCRYPT) {
            c->br_step = BR_SDP;
            c->sdp_what = SDP_WANT_AUDIO;
            l2cap_connect(h, c, PSM_SDP);
        } else if (c->reason == R_AUTO) {
            c->br_step = BR_READY;
            a2dp_connect(h, c);
        } else if (c->reason == R_INCOMING) {
            c->br_step = BR_READY;
            c->audio_wait_ms = bt_now(h) + AUDIO_INCOMING_WAIT_MS; /* the device may set up the stream itself */
        }
        return;
    }
    if (c->reason == R_PAIR && c->br_step == BR_ENCRYPT) {
        c->br_step = BR_SDP;
        l2cap_connect(h, c, PSM_SDP);
    } else if (c->reason == R_INCOMING) {
        c->br_step = BR_WAIT_DEVICE; /* the device opens HID control and interrupt */
        int bi = d ? d->bond : -1;
        if (bi >= 0 && h->bonds[bi].rmap_len) {
            memcpy(c->hid.rmap, h->bonds[bi].rmap, h->bonds[bi].rmap_len);
            c->hid.rmap_len = h->bonds[bi].rmap_len;
        }
        br_try_ready(h, c);
    }
}

static void br_conn_complete(struct bt_host *h, const uint8_t *p, size_t n)
{
    if (n < 11)
        return;
    bt_addr_t a;
    memcpy(a.b, p + 3, 6);
    struct bt_dev *pd = h->pair_dev >= 0 ? &h->devs[h->pair_dev] : NULL;
    bool pairing = pd && pd->br && bt_addr_eq(&pd->addr, &a);
    bool paged = h->paging && bt_addr_eq(&h->page_addr, &a); /* 2.2: our reconnection attempt */
    if (paged)
        h->paging = false;
    if (p[0]) {
        char as[18];
        bt_addr_fmt(&a, as);
        if (paged)
            bt_log(h, BT_LOG_INFO, "br: %s did not answer the page (status %#x)", as, p[0]);
        else
            bt_log(h, BT_LOG_WARN, "br: connection to %s failed (status %#x)", as, p[0]);
        if (pairing) {
            bt_notify(h, "pair-failed %s cannot connect (%#x)", as, p[0]);
            h->pair_dev = -1;
        }
        return;
    }
    if (p[9] != 1) /* not ACL */
        return;
    uint16_t handle = bt_get16(p + 1) & 0x0FFF;
    struct bt_conn *c = conn_new(h, handle, false, &a, BT_ADDR_BREDR);
    if (!c) {
        uint8_t q[3];
        bt_put16(q, handle);
        q[2] = 0x0D;
        hci_cmd(h, 0x0406, q, 3);
        return;
    }
    struct bt_dev *d = host_dev_of(h, c);
    bool bonded = d && d->bond >= 0 && h->bonds[d->bond].valid;
    c->reason = pairing ? R_PAIR : bonded ? (paged ? R_AUTO : R_INCOMING) : R_NONE;
    c->audio = d && d->kind == BT_KIND_AUDIO;
    char as[18];
    bt_addr_fmt(&a, as);
    bt_log(h, BT_LOG_INFO, "br: connected to %s (handle %#x, %s)", as, handle,
           pairing ? "pairing" : paged && bonded ? "reconnecting to it" : bonded ? "bonded device reconnecting" : "unknown");
    if (pairing || (bonded && c->audio)) {
        /* we authenticate pairing devices and (2.2) bonded audio devices,
         * whichever side paged: the link key from the bond answers the
         * controller's Link Key Request */
        c->pairing = pairing;
        c->br_step = BR_AUTH;
        uint8_t q[2];
        bt_put16(q, handle);
        hci_cmd(h, 0x0411, q, 2); /* Authentication Requested */
    } else if (!bonded) {
        host_disconnect(h, c, 0x13);
    }
}

static struct bt_conn *br_conn_for(struct bt_host *h, const uint8_t *addr)
{
    bt_addr_t a;
    memcpy(a.b, addr, 6);
    struct bt_conn *c = conn_by_addr(h, &a);
    return c && !c->le ? c : NULL;
}

static void classic_event(struct bt_host *h, uint8_t code, const uint8_t *p, size_t n)
{
    char as[18];
    switch (code) {
    case 0x2F:   /* Extended Inquiry Result */
    case 0x22: { /* Inquiry Result with RSSI */
        if (n < 15 || !p[0])
            return;
        bt_addr_t a;
        memcpy(a.b, p + 1, 6);
        struct bt_dev *d = dev_add(h, &a, BT_ADDR_BREDR, true);
        if (!d)
            return;
        const uint8_t *cod = p + 9;
        d->rssi = (int8_t)p[14];
        d->seen_ms = bt_now(h);
        d->connectable = d->discoverable = true;
        if ((cod[1] & 0x1F) == 0x05) /* major class peripheral */
            d->kind = (cod[0] & 0x40) ? BT_KIND_KEYBOARD : (cod[0] & 0x80) ? BT_KIND_MOUSE : BT_KIND_OTHER;
        else if ((cod[1] & 0x1F) == 0x04) /* 2.2: major class audio/video (headphones, loudspeakers) */
            d->kind = BT_KIND_AUDIO;
        if (code == 0x2F && n >= 15 + 240) {
            const uint8_t *eir = p + 15;
            for (size_t i = 0; i + 1 < 240;) {
                uint8_t l = eir[i];
                if (!l || i + 1 + l > 240)
                    break;
                if ((eir[i + 1] == 0x08 || eir[i + 1] == 0x09) && l > 1) {
                    size_t m = (size_t)l - 1 < sizeof d->name - 1 ? (size_t)l - 1 : sizeof d->name - 1;
                    for (size_t k = 0; k < m; k++)
                        d->name[k] = (eir[i + 2 + k] >= 0x20 && eir[i + 2 + k] < 0x7F) ? (char)eir[i + 2 + k] : '?';
                    d->name[m] = 0;
                }
                i += 1 + (size_t)l;
            }
        }
        bt_addr_fmt(&a, as);
        bt_notify(h, "device %s br %s %d %s", as, kind_name(d->kind), d->rssi, d->name[0] ? d->name : "-");
        return;
    }
    case 0x01: /* Inquiry Complete */
        h->inquiring = false;
        return;
    case 0x03:
        br_conn_complete(h, p, n);
        return;
    case 0x04: { /* Connection Request */
        if (n < 10)
            return;
        bt_addr_t a;
        memcpy(a.b, p, 6);
        int bi = bond_find(h, &a, true);
        uint8_t q[7];
        memcpy(q, p, 6);
        bt_addr_fmt(&a, as);
        if (bi >= 0 && p[9] == 1) {
            q[6] = 0x01; /* stay peripheral: the HID device keeps the central role it paged with */
            hci_cmd(h, 0x0409, q, 7);
            bt_log(h, BT_LOG_INFO, "br: bonded device %s is reconnecting", as);
        } else {
            q[6] = 0x0F; /* unacceptable BD_ADDR */
            hci_cmd(h, 0x040A, q, 7);
            bt_log(h, BT_LOG_INFO, "br: refused a connection from unknown %s", as);
        }
        return;
    }
    case 0x17: { /* Link Key Request */
        if (n < 6)
            return;
        bt_addr_t a;
        memcpy(a.b, p, 6);
        int bi = bond_find(h, &a, true);
        if (bi >= 0) {
            uint8_t q[22];
            memcpy(q, p, 6);
            memcpy(q + 6, h->bonds[bi].linkkey, 16);
            hci_cmd(h, 0x040B, q, 22);
        } else {
            hci_cmd(h, 0x040C, p, 6);
        }
        return;
    }
    case 0x31: { /* IO Capability Request */
        if (n < 6)
            return;
        struct bt_conn *c = br_conn_for(h, p);
        if (!c || c->reason != R_PAIR) {
            uint8_t q[7];
            memcpy(q, p, 6);
            q[6] = 0x18; /* pairing not allowed */
            hci_cmd(h, 0x0434, q, 7);
            return;
        }
        uint8_t q[9];
        memcpy(q, p, 6);
        q[6] = 0x01; /* DisplayYesNo */
        q[7] = 0x00; /* no OOB */
        q[8] = c->audio ? 0x04 : 0x05; /* general bonding; MITM for keyboards (2.2: headphones have no IO, D-2.2-7) */
        hci_cmd(h, 0x042B, q, 9);
        return;
    }
    case 0x32: /* IO Capability Response */
        return;
    case 0x3B: { /* User Passkey Notification */
        if (n < 10)
            return;
        bt_addr_t a;
        memcpy(a.b, p, 6);
        bt_addr_fmt(&a, as);
        bt_notify(h, "passkey %s %06u", as, (unsigned)(bt_get32(p + 6) % 1000000u));
        return;
    }
    case 0x33: { /* User Confirmation Request */
        if (n < 10)
            return;
        struct bt_conn *c = br_conn_for(h, p);
        /* Our IO capability is DisplayYesNo: with a NoInputNoOutput or
         * KeyboardOnly device this is Just Works (accepted while the user
         * is pairing); a display device would need the agent. */
        hci_cmd(h, c && c->reason == R_PAIR ? 0x042C : 0x042D, p, 6);
        return;
    }
    case 0x34: /* User Passkey Request: we do not type passkeys for classic devices */
        hci_cmd(h, 0x042F, p, 6);
        return;
    case 0x36: { /* Simple Pairing Complete */
        if (n < 7)
            return;
        struct bt_conn *c = br_conn_for(h, p + 1);
        if (c && p[0])
            bt_log(h, BT_LOG_WARN, "br: Secure Simple Pairing failed (status %#x)", p[0]);
        return;
    }
    case 0x18: { /* Link Key Notification */
        if (n < 23)
            return;
        struct bt_conn *c = br_conn_for(h, p);
        if (!c || c->reason != R_PAIR)
            return;
        uint8_t type = p[22];
        if (type == 0x03) {
            bt_log(h, BT_LOG_WARN, "br: combination (legacy) link key; not stored");
            return;
        }
        if ((type == 0x04 || type == 0x07) && !c->audio) {
            /* unauthenticated keys are refused for keyboards (MITM required) */
            bt_log(h, BT_LOG_WARN, "br: link key type %u is not authenticated; not stored", type);
            return;
        }
        int bi = host_bond_of(h, c);
        if (bi < 0)
            return;
        memcpy(h->bonds[bi].linkkey, p + 6, 16);
        h->bonds[bi].keytype = type;
        h->bonds[bi].br = true;
        h->bonds[bi].auth = type == 0x05 || type == 0x08;
        h->bonds[bi].sc = type == 0x07 || type == 0x08;
        c->link_key_used = true;
        return;
    }
    case 0x06: { /* Authentication Complete */
        if (n < 3)
            return;
        struct bt_conn *c = host_conn(h, bt_get16(p + 1) & 0x0FFF);
        if (!c || c->le)
            return;
        if (p[0]) {
            char m[48];
            snprintf(m, sizeof m, "authentication failed (status %#x)", p[0]);
            if (c->reason == R_PAIR)
                host_pair_result(h, c, false, m);
            else if (c->audio) {
                bt_log(h, BT_LOG_WARN, "br: %s", m); /* the device may have lost the bond */
                host_disconnect(h, c, 0x05);
            }
            return;
        }
        c->authenticated = true;
        if (c->audio && c->reason != R_PAIR) { /* 2.2: reconnection with the stored key: encrypt */
            c->br_step = BR_ENCRYPT;
            uint8_t q[3];
            bt_put16(q, c->handle);
            q[2] = 1;
            hci_cmd(h, 0x0413, q, 3);
            return;
        }
        if (c->reason == R_PAIR) {
            if (!c->link_key_used) {
                host_pair_result(h, c, false, "no authenticated link key");
                return;
            }
            c->br_step = BR_ENCRYPT;
            uint8_t q[3];
            bt_put16(q, c->handle);
            q[2] = 1;
            hci_cmd(h, 0x0413, q, 3);
        }
        return;
    }
    default:
        return;
    }
}

void host_event(struct bt_host *h, const uint8_t *ev, size_t n)
{
    if (n < 2)
        return;
    uint8_t code = ev[0];
    const uint8_t *p = ev + 2;
    size_t pl = ev[1];
    if (pl + 2 != n)
        return;
    switch (code) {
    case 0x0E: /* Command Complete */
        if (pl < 3)
            return;
        h->credits = p[0] > 4 ? 4 : p[0];
        if (bt_get16(p + 1) == h->pending_op)
            h->pending_op = 0;
        if (bt_get16(p + 1))
            cmd_complete(h, bt_get16(p + 1), p + 3, pl - 3);
        hci_pump(h);
        return;
    case 0x0F: /* Command Status */
        if (pl < 4)
            return;
        h->credits = p[1] > 4 ? 4 : p[1];
        if (bt_get16(p + 2) == h->pending_op)
            h->pending_op = 0;
        if (bt_get16(p + 2))
            cmd_status(h, bt_get16(p + 2), p[0]);
        hci_pump(h);
        return;
    case 0x13: /* Number Of Completed Packets */
        if (pl < 1 || pl < 1 + 4u * p[0])
            return;
        for (int i = 0; i < p[0]; i++)
            hci_completed(h, bt_get16(p + 1 + 4 * i) & 0x0FFF, bt_get16(p + 3 + 4 * i));
        hci_pump(h);
        return;
    case 0x05: { /* Disconnection Complete */
        if (pl < 4 || p[0])
            return;
        struct bt_conn *c = host_conn(h, bt_get16(p + 1) & 0x0FFF);
        if (c)
            conn_gone(h, c, p[3]);
        return;
    }
    case 0x08:
        encryption_change(h, p, pl);
        return;
    case 0x30: /* Encryption Key Refresh Complete */
        return;
    case 0x10: /* Hardware Error */
        bt_log(h, BT_LOG_ERROR, "hci: hardware error %#x; restarting the adapter", pl ? p[0] : 0);
        h->state = BT_OFF;
        for (int i = 0; i < BT_MAX_CONN; i++)
            if (h->conns[i].used)
                conn_gone(h, &h->conns[i], 0x08);
        if (h->want_on)
            init_sequence(h);
        return;
    case 0x3E: /* LE Meta */
        if (pl < 1)
            return;
        switch (p[0]) {
        case 0x01:
            le_conn_complete(h, p + 1, pl - 1, false);
            break;
        case 0x0A:
            le_conn_complete(h, p + 1, pl - 1, true);
            break;
        case 0x02:
            adv_report(h, p + 1, pl - 1);
            break;
        default:
            break;
        }
        return;
    default:
        classic_event(h, code, p, pl);
        return;
    }
}

void host_acl(struct bt_host *h, uint16_t handle, const uint8_t *frame, size_t n)
{
    struct bt_conn *c = host_conn(h, handle);
    if (c)
        l2cap_frame(h, c, frame, n);
}

void bt_host_usb_in(struct bt_host *h, int kind, const uint8_t *data, size_t len)
{
    hci_transport_in(h, kind, data, len);
}

/* ---- timers and recovery ------------------------------------------------------------- */

static void recover(struct bt_host *h, const char *why)
{
    bt_log(h, BT_LOG_ERROR, "adapter: %s; resetting its USB port", why);
    bt_notify(h, "state recovering");
    for (int i = 0; i < BT_MAX_CONN; i++)
        if (h->conns[i].used)
            conn_gone(h, &h->conns[i], 0x08);
    h->state = BT_OFF;
    h->connecting = false;
    h->scanning = false;
    h->cmd_timeouts++;
    hci_reset_queues(h);
    if (h->pf.reset_port && h->pf.reset_port(h->pf.ctx) < 0) {
        bt_log(h, BT_LOG_ERROR, "adapter: port reset failed");
        h->state = BT_FAILED;
        bt_notify(h, "state failed port reset failed");
        return;
    }
    if (h->want_on)
        bt_host_power(h, true);
}

void bt_host_tick(struct bt_host *h)
{
    uint64_t now = bt_now(h);
    h->last_tick = now;
    if (h->pending_op && now - h->pending_ms > CMD_TIMEOUT_MS) {
        char m[48];
        snprintf(m, sizeof m, "command %04x timed out", h->pending_op);
        h->pending_op = 0;
        recover(h, m);
        return;
    }
    if (h->state != BT_ON)
        return;
    if (h->connecting && now - h->connect_ms > CONNECT_TIMEOUT_MS) {
        hci_cmd(h, 0x200E, NULL, 0); /* Create Connection Cancel; completes with status 0x02 */
        h->connect_ms = now;
    }
    if (h->discovering && now > h->discover_until) {
        h->discovering = false;
        bt_notify(h, "discovery off");
        reconsider(h);
    }
    if (h->pair_dev >= 0 && now > h->pair_deadline) {
        char a[18];
        bt_addr_fmt(&h->devs[h->pair_dev].addr, a);
        bt_notify(h, "pair-failed %s timed out", a);
        bt_log(h, BT_LOG_WARN, "pairing with %s timed out", a);
        h->pair_dev = -1;
        reconsider(h);
    }
    for (int i = 0; i < BT_MAX_CONN; i++)
        if (h->conns[i].used) {
            smp_tick(h, &h->conns[i]);
            if (h->conns[i].used && h->conns[i].le)
                gatt_tick(h, &h->conns[i]);
        }
    audio_tick(h);
}

/* ---- user requests --------------------------------------------------------------------- */

int bt_host_discover(struct bt_host *h, bool on)
{
    if (h->state != BT_ON)
        return -1;
    h->discovering = on;
    if (on) {
        h->disc_gen++;
        h->discover_until = bt_now(h) + 20000;
        static const uint8_t inq[5] = { 0x33, 0x8B, 0x9E, 0x08, 0x00 }; /* GIAC, 10.24 s */
        if (!h->inquiring) {
            hci_cmd(h, 0x0401, inq, 5);
            h->inquiring = true;
        }
        bt_notify(h, "discovery on");
    } else {
        if (h->inquiring)
            hci_cmd(h, 0x0402, NULL, 0);
        bt_notify(h, "discovery off");
    }
    reconsider(h);
    return 0;
}

static struct bt_dev *dev_by_text(struct bt_host *h, const bt_addr_t *a)
{
    struct bt_dev *d = dev_find(h, a, false);
    return d ? d : dev_find(h, a, true);
}

int bt_host_pair(struct bt_host *h, const bt_addr_t *a, const char **why)
{
    *why = "";
    if (h->state != BT_ON) {
        *why = "adapter is off";
        return -1;
    }
    struct bt_dev *d = dev_by_text(h, a);
    if (!d) {
        *why = "unknown device (scan first)";
        return -1;
    }
    if (d->bond >= 0 && h->bonds[d->bond].valid) {
        *why = "already paired (forget it first)";
        return -1;
    }
    if (h->pair_dev >= 0) {
        *why = "another pairing is in progress";
        return -1;
    }
    h->pair_dev = (int)(d - h->devs);
    h->pair_deadline = bt_now(h) + 60000;
    char as[18];
    bt_addr_fmt(&d->addr, as);
    bt_log(h, BT_LOG_INFO, "pairing with %s (%s, %s)", as, d->name[0] ? d->name : "?", d->br ? "classic" : "LE");
    bt_notify(h, "pairing %s", as);
    if (d->br) {
        uint8_t p[13] = { 0 };
        memcpy(p, d->addr.b, 6);
        bt_put16(p + 6, 0xCC18);
        p[8] = 0x01;
        p[12] = 0x01;
        if (h->inquiring) {
            hci_cmd(h, 0x0402, NULL, 0);
            h->inquiring = false;
        }
        hci_cmd(h, 0x0405, p, 13);
    } else {
        reconsider(h); /* scan until it advertises, then connect (adv_report) */
    }
    return 0;
}

int bt_host_forget(struct bt_host *h, const bt_addr_t *a)
{
    struct bt_dev *d = dev_by_text(h, a);
    int bi = d && d->bond >= 0 ? d->bond : bond_find(h, a, false);
    if (bi < 0)
        bi = bond_find(h, a, true);
    if (bi < 0)
        return -1;
    struct bt_conn *c = conn_by_addr(h, &h->bonds[bi].addr);
    if (!c && d)
        c = conn_by_addr(h, &d->cur);
    if (c)
        host_disconnect(h, c, 0x13);
    /* Overwrite the keys before releasing the record. */
    memset(&h->bonds[bi], 0, sizeof h->bonds[bi]);
    memset(&h->autoc[bi], 0, sizeof h->autoc[bi]);
    for (int i = 0; i < BT_MAX_DEV; i++)
        if (h->devs[i].used && h->devs[i].bond == bi)
            h->devs[i].bond = -1;
    host_save_bonds(h);
    update_page_scan(h);
    char as[18];
    bt_addr_fmt(a, as);
    bt_log(h, BT_LOG_INFO, "forgot %s", as);
    bt_notify(h, "forgotten %s", as);
    reconsider(h);
    return 0;
}

int bt_host_disconnect(struct bt_host *h, const bt_addr_t *a)
{
    struct bt_dev *d = dev_by_text(h, a);
    struct bt_conn *c = conn_by_addr(h, a);
    if (!c && d)
        c = conn_by_addr(h, &d->cur);
    for (int i = 0; !c && d && i < BT_MAX_CONN; i++)
        if (h->conns[i].used && h->conns[i].dev == (int)(d - h->devs))
            c = &h->conns[i];
    if (!c)
        return -1;
    int bi = d && d->bond >= 0 ? d->bond : -1;
    if (bi >= 0)
        h->autoc[bi].want = false; /* 2.2: the user disconnected it: do not page it back */
    host_disconnect(h, c, 0x13);
    return 0;
}

static struct bt_conn *conn_for_text(struct bt_host *h, const bt_addr_t *a)
{
    struct bt_dev *d = dev_by_text(h, a);
    for (int i = 0; i < BT_MAX_CONN; i++)
        if (h->conns[i].used && (bt_addr_eq(&h->conns[i].peer, a) || (d && h->conns[i].dev == (int)(d - h->devs))))
            return &h->conns[i];
    return NULL;
}

int bt_host_passkey_reply(struct bt_host *h, const bt_addr_t *a, uint32_t pk)
{
    struct bt_conn *c = conn_for_text(h, a);
    return c && c->le ? smp_passkey_reply(h, c, pk) : -1;
}

int bt_host_confirm_reply(struct bt_host *h, const bt_addr_t *a, bool yes)
{
    struct bt_conn *c = conn_for_text(h, a);
    return c && c->le ? smp_confirm_reply(h, c, yes) : -1;
}

int bt_host_l2test(struct bt_host *h, const bt_addr_t *a, uint16_t psm, uint16_t sdu_len, int count)
{
    struct bt_conn *c = conn_for_text(h, a);
    if (!c || !c->le || !c->encrypted || sdu_len > 1000)
        return -1;
    struct bt_chan *ch = l2cap_chan_psm(c, psm);
    if (!ch) {
        ch = l2cap_le_coc_connect(h, c, psm);
        return ch ? 1 : -1; /* opening; call again to send */
    }
    if (ch->state != 3)
        return 1;
    (void)count; /* one SDU per call: the caller repeats while the channel is busy */
    uint8_t sdu[1000];
    for (uint16_t i = 0; i < sdu_len; i++)
        sdu[i] = (uint8_t)(i * 7 + 3);
    int r = l2cap_le_coc_send(h, c, ch, sdu, sdu_len);
    return r == 0 ? 0 : r == -2 ? 1 : -1; /* 1: still sending the previous SDU */
}

void bt_host_set_leds(struct bt_host *h, uint8_t bits)
{
    uint8_t hid = (uint8_t)(((bits & 2) ? 1 : 0) | ((bits & 4) ? 2 : 0) | ((bits & 1) ? 4 : 0));
    for (int i = 0; i < BT_MAX_CONN; i++) {
        struct bt_conn *c = &h->conns[i];
        if (!c->used || !c->hid.ready || !c->hid.lay.leds.present)
            continue;
        if (c->le) {
            gatt_write_leds(h, c, hid);
        } else {
            struct bt_chan *ch = l2cap_chan_psm(c, PSM_HIDI);
            if (ch && ch->state == 3) {
                uint8_t p[3] = { 0xA2 }; /* DATA | Output */
                size_t n = 1;
                if (c->hid.lay.uses_report_ids)
                    p[n++] = c->hid.lay.leds.report_id;
                p[n++] = hid;
                l2cap_send(h, c, ch->rcid, p, n);
            }
        }
        c->leds = hid;
    }
}

size_t bt_host_status(struct bt_host *h, char *out, size_t cap)
{
    static const char *const st[] = { "off", "starting", "on", "failed" };
    char a[18];
    bt_addr_fmt(&h->addr, a);
    size_t n = (size_t)snprintf(out, cap,
                                "adapter state=%s addr=%s usb=%04x:%04x hci=%u manufacturer=%u discovering=%d "
                                "scanning=%d pairings=%u/%u reconnects=%u timeouts=%u firmware=%s\n",
                                st[h->state & 3], a, h->vendor, h->product, h->hci_ver, h->manufacturer,
                                h->discovering, h->scanning, (unsigned)h->pairings_ok, (unsigned)h->pairings_failed,
                                (unsigned)h->reconnects, (unsigned)h->cmd_timeouts,
                                h->fw_status[0] ? "loaded" : "none");
    for (int i = 0; i < BT_MAX_DEV && n < cap; i++) {
        struct bt_dev *d = &h->devs[i];
        if (!d->used)
            continue;
        struct bt_conn *c = NULL;
        for (int k = 0; k < BT_MAX_CONN; k++)
            if (h->conns[k].used && h->conns[k].dev == i)
                c = &h->conns[k];
        bt_addr_fmt(&d->addr, a);
        int r = snprintf(out + n, cap - n,
                         "device addr=%s link=%s kind=%s bonded=%d connected=%d encrypted=%d ready=%d battery=%d "
                         "rssi=%d name=%s\n",
                         a, d->br ? "br" : "le", kind_name(d->kind), d->bond >= 0 && h->bonds[d->bond].valid,
                         c != NULL, c && c->encrypted, c && (c->audio ? a2dp_is_open(c) : c->hid.ready),
                         d->battery == 255 ? -1 : d->battery, d->rssi,
                         d->name[0] ? d->name : "-");
        if (r < 0)
            break;
        n += (size_t)r;
    }
    return n < cap ? n : cap - 1;
}

/* ---- 2.2: audio sinks (A2DP source, AVRCP) ------------------------------------------------
 * One stream at a time: the first audio device whose stream opens is the
 * output (D-2.2-1). The service (btd) is told through pf.audio and drives
 * the stream with bt_host_audio_*. Bonded audio devices are reconnected by
 * paging them (D-2.2-6): shortly after the adapter comes up, and after the
 * link is lost (every 5 s for a minute, then every 30 s), unless the user
 * disconnected or forgot them. */

static int bond_of_conn(struct bt_host *h, struct bt_conn *c)
{
    struct bt_dev *d = host_dev_of(h, c);
    return d && d->bond >= 0 && h->bonds[d->bond].valid ? d->bond : -1;
}

static void audio_platform(struct bt_host *h, struct bt_conn *c, int ev, int arg)
{
    if (!h->pf.audio)
        return;
    char a[18];
    struct bt_dev *d = host_dev_of(h, c);
    bt_addr_fmt(d ? &d->addr : &c->peer, a);
    h->pf.audio(h->pf.ctx, ev, arg, a, d && d->name[0] ? d->name : "Bluetooth audio");
}

static void conn_addr(struct bt_host *h, struct bt_conn *c, char a[18])
{
    struct bt_dev *d = host_dev_of(h, c);
    bt_addr_fmt(d ? &d->addr : &c->peer, a);
}

void host_audio_ready(struct bt_host *h, struct bt_conn *c)
{
    char a[18];
    conn_addr(h, c, a);
    struct bt_dev *d = host_dev_of(h, c);
    const struct sbc_cfg *g = &c->a2dp.cfg;
    int fl = sbc_frame_length(g);
    bt_log(h, BT_LOG_INFO,
           "a2dp: stream to %s (%s) open: SBC 48000 Hz %s, %u blocks, 8 subbands, %s, bitpool %u: %d-byte frames, "
           "%d per packet (media MTU %u)%s",
           a, d && d->name[0] ? d->name : "?", g->mode == SBC_MODE_JOINT ? "joint stereo" : "stereo", g->blocks,
           g->alloc == SBC_ALLOC_LOUDNESS ? "loudness" : "SNR", g->bitpool, fl, bt_host_audio_frames_per_packet(h),
           c->a2dp.media_mtu, c->reason == R_PAIR ? "" : " (reconnected)");
    int bi = bond_of_conn(h, c);
    if (bi >= 0) {
        h->autoc[bi].want = true;
        h->autoc[bi].attempts = 0;
    }
    if (c->reason == R_AUTO || c->reason == R_INCOMING) {
        h->reconnects++;
        h->audio_reconnects++;
    }
    bt_notify(h, "connected %s audio br", a);
    audio_platform(h, c, BT_AUDIO_READY, c->avrcp.abs_vol);
    if (!c->avrcp.lcid)
        avrcp_connect(h, c); /* a sink without AVRCP refuses it: harmless */
}

void host_audio_event(struct bt_host *h, struct bt_conn *c, int ev, int arg)
{
    char a[18];
    conn_addr(h, c, a);
    static const char *const keys[16] = { [1] = "volume-up", [2] = "volume-down", [3] = "mute", [4] = "play",
                                         [5] = "stop", [6] = "pause", [11] = "next", [12] = "previous" };
    switch (ev) {
    case BT_AUDIO_STARTED:
        bt_notify(h, "audio-started %s", a);
        break;
    case BT_AUDIO_SUSPENDED:
        bt_notify(h, "audio-suspended %s", a);
        break;
    case BT_AUDIO_GONE:
        bt_notify(h, "audio-gone %s", a);
        break;
    case BT_AUDIO_VOLUME:
        bt_notify(h, "volume %s %d", a, arg);
        break;
    case BT_AUDIO_KEY:
        bt_notify(h, "key %s %s", a, arg >= 0x40 && arg < 0x50 && keys[arg - 0x40] ? keys[arg - 0x40] : "other");
        break;
    case BT_AUDIO_ABSVOL:
        bt_notify(h, "absvol %s %d", a, arg);
        break;
    default:
        break;
    }
    audio_platform(h, c, ev, arg);
}

void host_audio_failed(struct bt_host *h, struct bt_conn *c, const char *why)
{
    char a[18];
    conn_addr(h, c, a);
    bt_notify(h, "audio-failed %s %s", a, why);
    int bi = bond_of_conn(h, c);
    if (bi >= 0 && h->autoc[bi].want && c->reason != R_PAIR && !a2dp_is_open(c)) {
        /* a stream that cannot be set up will not work on the next page either */
        h->autoc[bi].attempts++;
    }
    host_disconnect(h, c, 0x13);
}

static void audio_conn_gone(struct bt_host *h, struct bt_conn *c, uint8_t reason)
{
    if (a2dp_is_open(c)) {
        char a[18];
        conn_addr(h, c, a);
        bt_notify(h, "audio-gone %s", a);
        audio_platform(h, c, BT_AUDIO_GONE, reason);
    }
    c->a2dp.state = 0;
    int bi = bond_of_conn(h, c);
    if (bi >= 0 && h->autoc[bi].want && reason != 0x16) {
        uint64_t now = bt_now(h);
        h->autoc[bi].lost_ms = now;
        h->autoc[bi].next_ms = now + 1000;
        char a[18];
        conn_addr(h, c, a);
        bt_log(h, BT_LOG_INFO, "audio: link to %s lost (reason %#x); paging it to reconnect", a, reason);
    }
}

static void page(struct bt_host *h, const bt_addr_t *a)
{
    uint8_t p[13] = { 0 };
    memcpy(p, a->b, 6);
    bt_put16(p + 6, 0xCC18); /* DM1..DH5 */
    p[8] = 0x01;              /* page scan repetition mode R1 */
    p[12] = 0x01;             /* allow role switch */
    hci_cmd(h, 0x0405, p, 13);
    h->paging = true;
    h->page_addr = *a;
    h->page_ms = bt_now(h);
}

static void audio_tick(struct bt_host *h)
{
    uint64_t now = bt_now(h);
    for (int i = 0; i < BT_MAX_CONN; i++) {
        struct bt_conn *c = &h->conns[i];
        if (!c->used || !c->audio)
            continue;
        a2dp_tick(h, c);
        if (c->used && c->audio_wait_ms && now >= c->audio_wait_ms) {
            c->audio_wait_ms = 0;
            if (!a2dp_is_open(c))
                a2dp_connect(h, c);
        }
    }
    if (h->paging && now - h->page_ms > PAGE_TIMEOUT_MS) {
        h->paging = false;
        hci_cmd(h, 0x0408, h->page_addr.b, 6); /* Create Connection Cancel */
    }
    if (h->state != BT_ON || h->paging || h->pair_dev >= 0 || h->inquiring)
        return;
    for (int i = 0; i < BT_MAX_BONDS; i++) {
        struct bt_bond *b = &h->bonds[i];
        if (!b->valid || !b->br || b->kind != BT_KIND_AUDIO || !h->autoc[i].want || now < h->autoc[i].next_ms)
            continue;
        if (conn_by_addr(h, &b->addr))
            continue;
        h->autoc[i].attempts++;
        h->autoc[i].next_ms =
            now + (now - h->autoc[i].lost_ms < AUDIO_FAST_WINDOW_MS ? AUDIO_RETRY_FAST_MS : AUDIO_RETRY_SLOW_MS);
        page(h, &b->addr);
        return; /* one page at a time */
    }
}

int bt_host_connect(struct bt_host *h, const bt_addr_t *a)
{
    int bi = bond_find(h, a, true);
    if (bi < 0 || h->bonds[bi].kind != BT_KIND_AUDIO)
        return -1;
    h->autoc[bi].want = true;
    h->autoc[bi].lost_ms = bt_now(h);
    h->autoc[bi].next_ms = 0;
    return 0;
}

struct bt_conn *bt_host_audio_conn(struct bt_host *h)
{
    for (int i = 0; i < BT_MAX_CONN; i++)
        if (h->conns[i].used && h->conns[i].audio && a2dp_is_open(&h->conns[i]))
            return &h->conns[i];
    return NULL;
}

int bt_host_audio_start(struct bt_host *h)
{
    struct bt_conn *c = bt_host_audio_conn(h);
    return c ? a2dp_start(h, c) : -1;
}

int bt_host_audio_suspend(struct bt_host *h)
{
    struct bt_conn *c = bt_host_audio_conn(h);
    return c ? a2dp_suspend(h, c) : -1;
}

bool bt_host_audio_streaming(struct bt_host *h)
{
    struct bt_conn *c = bt_host_audio_conn(h);
    return c && a2dp_is_streaming(c);
}

int bt_host_audio_room(struct bt_host *h)
{
    int used = h->aclq_w - h->aclq_r;
    int room = 32 - 4 - used; /* four entries stay free for signalling */
    return room < 0 ? 0 : room;
}

int bt_host_audio_frames_per_packet(struct bt_host *h)
{
    struct bt_conn *c = bt_host_audio_conn(h);
    if (!c)
        return 0;
    int fl = sbc_frame_length(&c->a2dp.cfg);
    int mtu = c->a2dp.media_mtu > 1000 ? 1000 : c->a2dp.media_mtu;
    int n = fl > 0 ? (mtu - 13) / fl : 0;
    return n < 1 ? 1 : n > 15 ? 15 : n;
}

int bt_host_audio_send(struct bt_host *h, const uint8_t *frames, int n, int frame_len, int samples)
{
    struct bt_conn *c = bt_host_audio_conn(h);
    if (!c || !a2dp_is_streaming(c) || n < 1 || n > 15 || frame_len <= 0)
        return -1;
    struct bt_chan *m = l2cap_chan_lcid(c, c->a2dp.media_lcid);
    size_t len = 13 + (size_t)n * (size_t)frame_len;
    if (!m || m->state != 3 || len > c->a2dp.media_mtu || len > 1000)
        return -1;
    if (bt_host_audio_room(h) < 1) {
        c->a2dp.dropped++;
        return -2;
    }
    uint8_t pkt[1000];
    struct bt_a2dp *a = &c->a2dp;
    pkt[0] = 0x80; /* RTP version 2 */
    pkt[1] = 0x60; /* payload type 96 (dynamic) */
    pkt[2] = (uint8_t)(a->seq >> 8);
    pkt[3] = (uint8_t)a->seq;
    for (int i = 0; i < 4; i++)
        pkt[4 + i] = (uint8_t)(a->ts >> (24 - 8 * i));
    pkt[8] = pkt[9] = pkt[10] = 0;
    pkt[11] = 1; /* SSRC */
    pkt[12] = (uint8_t)(n & 0x0F); /* SBC media payload header: not fragmented, n frames */
    memcpy(pkt + 13, frames, (size_t)n * (size_t)frame_len);
    l2cap_send(h, c, m->rcid, pkt, len);
    a->seq++;
    a->ts += (uint32_t)(n * samples);
    a->packets++;
    a->bytes += len;
    return 0;
}

int bt_host_audio_volume(struct bt_host *h, int vol)
{
    struct bt_conn *c = bt_host_audio_conn(h);
    return c ? avrcp_set_volume(h, c, vol) : -1;
}

size_t bt_host_audio_status(struct bt_host *h, char *out, size_t cap)
{
    struct bt_conn *c = NULL;
    for (int i = 0; i < BT_MAX_CONN && !c; i++)
        if (h->conns[i].used && h->conns[i].audio)
            c = &h->conns[i];
    if (!c) {
        int n = snprintf(out, cap, "audio state=none reconnects=%u\n", (unsigned)h->audio_reconnects);
        return n < 0 ? 0 : (size_t)n < cap ? (size_t)n : cap - 1;
    }
    char a[18];
    conn_addr(h, c, a);
    struct bt_dev *d = host_dev_of(h, c);
    const struct bt_a2dp *s = &c->a2dp;
    int n = snprintf(out, cap,
                     "audio state=%s addr=%s codec=SBC rate=48000 mode=%s blocks=%u subbands=8 alloc=%s bitpool=%u "
                     "frame=%d mtu=%u fpp=%d absvol=%d devvol=%d packets=%u dropped=%u starts=%u suspends=%u "
                     "delay_ms=%u reconnects=%u keys=%u error=%s name=%s\n",
                     a2dp_state_name(c), a, s->cfg.mode == SBC_MODE_JOINT ? "joint" : "stereo", s->cfg.blocks,
                     s->cfg.alloc == SBC_ALLOC_LOUDNESS ? "loudness" : "snr", s->cfg.bitpool,
                     sbc_frame_length(&s->cfg), s->media_mtu, a2dp_is_open(c) ? bt_host_audio_frames_per_packet(h) : 0,
                     c->avrcp.abs_vol, c->avrcp.dev_vol < 0 ? -1 : avrcp_to_vol(c->avrcp.dev_vol),
                     (unsigned)s->packets, (unsigned)s->dropped, (unsigned)s->starts, (unsigned)s->suspends,
                     (unsigned)(s->delay_tenths_ms / 10), (unsigned)h->audio_reconnects, (unsigned)c->avrcp.keys,
                     s->error[0] ? "yes" : "-", d && d->name[0] ? d->name : "-");
    return n < 0 ? 0 : (size_t)n < cap ? (size_t)n : cap - 1;
}
