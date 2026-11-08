/* ATT client and GATT procedures (Core spec Vol 3 Parts F and G, 2.1b),
 * driving HID over GATT discovery (HOGP 1.0, 2.1d): Exchange MTU, primary
 * service discovery, characteristic and descriptor discovery inside the HID
 * and Battery services, Report Reference reads, the Report Map (with Read
 * Blob), Protocol Mode, notification subscriptions, and the battery level.
 * One request is outstanding at a time (the ATT rule); a 30 s transaction
 * timeout ends the connection (Vol 3 Part F 3.3.3).
 *
 * Every response is untrusted: lengths, handles and handle ranges are
 * checked, a handle that does not increase ends the walk, and the walk is
 * bounded by the characteristic table size. */
#include "host.h"

#define ATT_ERROR 0x01
#define ATT_MTU_REQ 0x02
#define ATT_MTU_RSP 0x03
#define ATT_FIND_INFO_REQ 0x04
#define ATT_FIND_INFO_RSP 0x05
#define ATT_READ_TYPE_REQ 0x08
#define ATT_READ_TYPE_RSP 0x09
#define ATT_READ_REQ 0x0A
#define ATT_READ_RSP 0x0B
#define ATT_BLOB_REQ 0x0C
#define ATT_BLOB_RSP 0x0D
#define ATT_GROUP_REQ 0x10
#define ATT_GROUP_RSP 0x11
#define ATT_WRITE_REQ 0x12
#define ATT_WRITE_RSP 0x13
#define ATT_NOTIFY 0x1B
#define ATT_INDICATE 0x1D
#define ATT_CONFIRM 0x1E
#define ATT_WRITE_CMD 0x52

#define OUR_MTU 247

enum {
    G_IDLE = 0, G_MTU, G_SVC, G_CHARS_HID, G_CHARS_BATT, G_DESC, G_RR, G_MAP, G_PROTO, G_CCCD, G_BATT, G_DONE,
    G_FAILED
};

static void att_send(struct bt_host *h, struct bt_conn *c, const uint8_t *p, size_t n)
{
    if (n > c->mtu)
        n = c->mtu;
    if (p[0] != ATT_WRITE_CMD && p[0] != ATT_CONFIRM && p[0] != ATT_ERROR && (p[0] & 1) == 0 &&
        p[0] != ATT_MTU_RSP) {
        c->att_wait = p[0];
        c->att_sent_ms = bt_now(h);
    }
    l2cap_send(h, c, 0x0004, p, n);
}

static void req_range(struct bt_host *h, struct bt_conn *c, uint8_t op, uint16_t s, uint16_t e, uint16_t uuid)
{
    uint8_t p[7] = { op };
    bt_put16(p + 1, s);
    bt_put16(p + 3, e);
    bt_put16(p + 5, uuid);
    att_send(h, c, p, op == ATT_FIND_INFO_REQ ? 5 : 7);
}

static void req_read(struct bt_host *h, struct bt_conn *c, uint16_t handle, uint16_t off)
{
    uint8_t p[5] = { off ? ATT_BLOB_REQ : ATT_READ_REQ };
    bt_put16(p + 1, handle);
    bt_put16(p + 3, off);
    att_send(h, c, p, off ? 5 : 3);
}

static void req_write(struct bt_host *h, struct bt_conn *c, uint8_t op, uint16_t handle, const uint8_t *v, size_t n)
{
    uint8_t p[32] = { op };
    if (n > sizeof p - 3)
        return;
    bt_put16(p + 1, handle);
    memcpy(p + 3, v, n);
    att_send(h, c, p, n + 3);
}

static void fail(struct bt_host *h, struct bt_conn *c, const char *why)
{
    bt_log(h, BT_LOG_WARN, "gatt: HID discovery failed: %s", why);
    c->gatt_step = G_FAILED;
}

/* The end of characteristic i's attributes (its descriptors). */
static uint16_t char_end(struct bt_conn *c, int i)
{
    uint16_t v = c->char_handles[i];
    uint16_t e = v >= c->hid_start && v <= c->hid_end ? c->hid_end : c->batt_end;
    if (i + 1 < c->nchars && c->char_handles[i + 1] >= 2 && c->char_handles[i + 1] - 2 < e)
        e = (uint16_t)(c->char_handles[i + 1] - 2); /* the next declaration is its value handle - 1 */
    return e;
}

static void next_step(struct bt_host *h, struct bt_conn *c);
static void rr_next(struct bt_host *h, struct bt_conn *c);

static void gatt_begin(struct bt_host *h, struct bt_conn *c);

void gatt_start(struct bt_host *h, struct bt_conn *c)
{
    if (c->att_wait) { /* e.g. the MTU exchange is still outstanding */
        c->gatt_step = G_MTU;
        return;
    }
    gatt_begin(h, c);
}

static void gatt_begin(struct bt_host *h, struct bt_conn *c)
{
    c->gatt_step = G_SVC;
    c->hid_start = c->hid_end = c->batt_start = c->batt_end = 0;
    c->batt_val = c->batt_cccd = c->rmap_handle = c->proto_handle = 0;
    c->nreports = c->nchars = 0;
    c->hid.ready = false;
    c->hid.rmap_len = 0;
    c->gatt_done = false;
    c->gflags = 0;
    c->g_cur = 1;
    req_range(h, c, ATT_GROUP_REQ, 1, 0xFFFF, 0x2800);
}

static void discover_chars(struct bt_host *h, struct bt_conn *c, uint16_t from, uint16_t to)
{
    if (from > to || from == 0) {
        next_step(h, c);
        return;
    }
    c->g_cur = from;
    c->g_end = to;
    req_range(h, c, ATT_READ_TYPE_REQ, from, to, 0x2803);
}

static struct bt_report *report_at_val(struct bt_conn *c, uint16_t val)
{
    for (int i = 0; i < c->nreports; i++)
        if (c->reports[i].val == val)
            return &c->reports[i];
    return NULL;
}

/* Advances to the next stage of discovery (or the next item in a stage). */
static void next_step(struct bt_host *h, struct bt_conn *c)
{
    switch (c->gatt_step) {
    case G_SVC:
        if (!c->hid_start)
            return fail(h, c, "no HID service");
        c->gatt_step = G_CHARS_HID;
        discover_chars(h, c, c->hid_start, c->hid_end);
        return;
    case G_CHARS_HID:
        c->gatt_step = G_CHARS_BATT;
        if (c->batt_start) {
            discover_chars(h, c, c->batt_start, c->batt_end);
            return;
        }
        /* fall through */
    case G_CHARS_BATT:
        c->gatt_step = G_DESC;
        c->rep_cur = -1;
        /* fall through */
    case G_DESC:
        /* Descriptors of each Report and of the Battery Level. */
        for (int i = c->rep_cur + 1; i < c->nchars; i++) {
            if (c->char_uuids[i] == 0x2A4D || c->char_uuids[i] == 0x2A19) {
                c->rep_cur = i;
                uint16_t s = (uint16_t)(c->char_handles[i] + 1), e = char_end(c, i);
                if (s <= e) {
                    c->g_cur = s;
                    c->g_end = e;
                    req_range(h, c, ATT_FIND_INFO_REQ, s, e, 0);
                    return;
                }
            }
        }
        c->gatt_step = G_RR;
        c->rep_cur = -1;
        /* fall through */
    case G_RR:
        rr_next(h, c);
        return;
    case G_MAP:
        c->gatt_step = G_PROTO;
        if (c->proto_handle) {
            uint8_t report_mode = 1;
            req_write(h, c, ATT_WRITE_CMD, c->proto_handle, &report_mode, 1);
        }
        c->rep_cur = -1;
        /* fall through */
    case G_PROTO:
        c->gatt_step = G_CCCD;
        /* fall through */
    case G_CCCD:
        for (int i = c->rep_cur + 1; i < c->nreports; i++)
            if (c->reports[i].type == 1 && c->reports[i].cccd) {
                c->rep_cur = i;
                uint8_t on[2] = { 1, 0 };
                req_write(h, c, ATT_WRITE_REQ, c->reports[i].cccd, on, 2);
                return;
            }
        c->gatt_step = G_BATT;
        if (c->batt_cccd && !(c->gflags & 1)) {
            c->gflags |= 1;
            uint8_t on[2] = { 1, 0 };
            req_write(h, c, ATT_WRITE_REQ, c->batt_cccd, on, 2);
            return;
        }
        /* fall through */
    case G_BATT:
        if (c->batt_val && !(c->gflags & 2)) {
            c->gflags |= 2;
            req_read(h, c, c->batt_val, 0);
            return;
        }
        c->gatt_step = G_DONE;
        c->gatt_done = true;
        host_hid_ready(h, c);
        return;
    default:
        return;
    }
}

/* Report Reference descriptors are read one by one. */
static void rr_next(struct bt_host *h, struct bt_conn *c)
{
    for (int i = c->rep_cur + 1; i < c->nreports; i++)
        if (c->reports[i].rr) {
            c->rep_cur = i;
            req_read(h, c, c->reports[i].rr, 0);
            return;
        }
    c->gatt_step = G_MAP;
    if (!c->rmap_handle)
        return fail(h, c, "no Report Map");
    c->hid.rmap_len = 0;
    req_read(h, c, c->rmap_handle, 0);
}

static void on_error(struct bt_host *h, struct bt_conn *c, const uint8_t *d, size_t n)
{
    if (n < 4)
        return;
    uint8_t req = d[0], code = d[3];
    if (code == 0x0A && (req == ATT_GROUP_REQ || req == ATT_READ_TYPE_REQ || req == ATT_FIND_INFO_REQ)) {
        /* Attribute Not Found ends a discovery walk. */
        if (c->gatt_step == G_DESC || c->gatt_step == G_SVC || c->gatt_step == G_CHARS_HID ||
            c->gatt_step == G_CHARS_BATT)
            next_step(h, c);
        return;
    }
    if (code == 0x05 || code == 0x0F || code == 0x08 || code == 0x0C) {
        bt_log(h, BT_LOG_WARN, "gatt: request %#x refused for lack of security (error %#x)", req, code);
        fail(h, c, "insufficient security");
        return;
    }
    if (c->gatt_step == G_RR) { /* an unreadable Report Reference: skip that report */
        rr_next(h, c);
        return;
    }
    if (c->gatt_step == G_CCCD || c->gatt_step == G_BATT) {
        next_step(h, c);
        return;
    }
    char why[48];
    snprintf(why, sizeof why, "error %#x for request %#x", code, req);
    fail(h, c, why);
}

static void on_group(struct bt_host *h, struct bt_conn *c, const uint8_t *d, size_t n)
{
    if (n < 2 || d[1] < 6)
        return fail(h, c, "bad Read By Group Type response");
    size_t ln = d[1];
    uint16_t last = 0;
    for (size_t off = 2; off + ln <= n; off += ln) {
        uint16_t s = bt_get16(d + off), e = bt_get16(d + off + 2);
        if (s < c->g_cur || e < s)
            return fail(h, c, "bad service range");
        if (ln == 6) {
            uint16_t uuid = bt_get16(d + off + 4);
            if (uuid == 0x1812 && !c->hid_start) {
                c->hid_start = s;
                c->hid_end = e;
            } else if (uuid == 0x180F && !c->batt_start) {
                c->batt_start = s;
                c->batt_end = e;
            }
        }
        last = e;
    }
    if (!last || last == 0xFFFF) {
        next_step(h, c);
        return;
    }
    c->g_cur = (uint16_t)(last + 1);
    req_range(h, c, ATT_GROUP_REQ, c->g_cur, 0xFFFF, 0x2800);
}

static void on_read_type(struct bt_host *h, struct bt_conn *c, const uint8_t *d, size_t n)
{
    if (n < 2 || (d[1] != 7 && d[1] != 21))
        return fail(h, c, "bad Read By Type response");
    size_t ln = d[1];
    uint16_t last = 0;
    for (size_t off = 2; off + ln <= n; off += ln) {
        uint16_t decl = bt_get16(d + off), val = bt_get16(d + off + 3);
        if (decl < c->g_cur || decl > c->g_end || val != decl + 1)
            return fail(h, c, "bad characteristic declaration");
        last = decl;
        if (ln != 7 || c->nchars >= (int)(sizeof c->char_handles / sizeof c->char_handles[0]))
            continue; /* 128-bit UUIDs are not ours */
        uint16_t uuid = bt_get16(d + off + 5);
        c->char_handles[c->nchars] = val;
        c->char_uuids[c->nchars] = uuid;
        c->char_props[c->nchars] = d[off + 2];
        c->nchars++;
        if (uuid == 0x2A4B)
            c->rmap_handle = val;
        else if (uuid == 0x2A4E)
            c->proto_handle = val;
        else if (uuid == 0x2A19)
            c->batt_val = val;
        else if (uuid == 0x2A4D && c->nreports < BT_MAX_REPORTS) {
            struct bt_report *r = &c->reports[c->nreports++];
            memset(r, 0, sizeof *r);
            r->val = val;
        }
    }
    if (!last || last >= c->g_end) {
        next_step(h, c);
        return;
    }
    c->g_cur = (uint16_t)(last + 1);
    req_range(h, c, ATT_READ_TYPE_REQ, c->g_cur, c->g_end, 0x2803);
}

static void on_find_info(struct bt_host *h, struct bt_conn *c, const uint8_t *d, size_t n)
{
    if (n < 2 || (d[1] != 1 && d[1] != 2))
        return fail(h, c, "bad Find Information response");
    size_t ln = d[1] == 1 ? 4 : 18;
    uint16_t last = 0;
    uint16_t owner = c->char_handles[c->rep_cur];
    struct bt_report *r = report_at_val(c, owner);
    for (size_t off = 2; off + ln <= n; off += ln) {
        uint16_t hnd = bt_get16(d + off);
        if (hnd < c->g_cur || hnd > c->g_end)
            return fail(h, c, "bad descriptor handle");
        last = hnd;
        if (ln != 4)
            continue;
        uint16_t uuid = bt_get16(d + off + 2);
        if (uuid == 0x2902) {
            if (r)
                r->cccd = hnd;
            else if (owner == c->batt_val)
                c->batt_cccd = hnd;
        } else if (uuid == 0x2908 && r) {
            r->rr = hnd;
        }
    }
    if (last && last < c->g_end) {
        c->g_cur = (uint16_t)(last + 1);
        req_range(h, c, ATT_FIND_INFO_REQ, c->g_cur, c->g_end, 0);
        return;
    }
    next_step(h, c);
}

static void on_read(struct bt_host *h, struct bt_conn *c, uint8_t op, const uint8_t *v, size_t n)
{
    switch (c->gatt_step) {
    case G_RR:
        if (c->rep_cur >= 0 && c->rep_cur < c->nreports && n >= 2) {
            c->reports[c->rep_cur].id = v[0];
            c->reports[c->rep_cur].type = v[1];
        }
        rr_next(h, c);
        return;
    case G_MAP: {
        size_t room = sizeof c->hid.rmap - c->hid.rmap_len;
        if (n > room)
            return fail(h, c, "Report Map too large");
        memcpy(c->hid.rmap + c->hid.rmap_len, v, n);
        c->hid.rmap_len = (uint16_t)(c->hid.rmap_len + n);
        if (n == (size_t)c->mtu - 1 && (op == ATT_READ_RSP || op == ATT_BLOB_RSP)) {
            req_read(h, c, c->rmap_handle, c->hid.rmap_len); /* maybe more: Read Blob */
            return;
        }
        next_step(h, c);
        return;
    }
    case G_BATT:
        if (n >= 1)
            host_battery(h, c, v[0]);
        next_step(h, c);
        return;
    default:
        return;
    }
}

void att_pdu(struct bt_host *h, struct bt_conn *c, const uint8_t *d, size_t n)
{
    if (!n)
        return;
    uint8_t op = d[0];
    bool response = op == ATT_ERROR || op == ATT_MTU_RSP || op == ATT_FIND_INFO_RSP || op == ATT_READ_TYPE_RSP ||
                    op == ATT_READ_RSP || op == ATT_BLOB_RSP || op == ATT_GROUP_RSP || op == ATT_WRITE_RSP;
    if (response) {
        if (!c->att_wait)
            return; /* unsolicited */
        uint8_t req = c->att_wait;
        if (op == ATT_ERROR && (n < 2 || d[1] != req))
            return;
        c->att_wait = 0;
        switch (op) {
        case ATT_ERROR:
            if (c->gatt_step == G_MTU)
                gatt_begin(h, c);
            else
                on_error(h, c, d + 1, n - 1);
            break;
        case ATT_MTU_RSP:
            if (n >= 3) {
                uint16_t m = bt_get16(d + 1);
                c->mtu = (uint16_t)(m < 23 ? 23 : m > OUR_MTU ? OUR_MTU : m);
            }
            if (c->gatt_step == G_MTU)
                gatt_begin(h, c);
            break;
        case ATT_GROUP_RSP:
            if (c->gatt_step == G_SVC)
                on_group(h, c, d, n);
            break;
        case ATT_READ_TYPE_RSP:
            if (c->gatt_step == G_CHARS_HID || c->gatt_step == G_CHARS_BATT)
                on_read_type(h, c, d, n);
            break;
        case ATT_FIND_INFO_RSP:
            if (c->gatt_step == G_DESC)
                on_find_info(h, c, d, n);
            break;
        case ATT_READ_RSP:
        case ATT_BLOB_RSP:
            on_read(h, c, op, d + 1, n - 1);
            break;
        case ATT_WRITE_RSP:
            if (c->gatt_step == G_CCCD || c->gatt_step == G_BATT)
                next_step(h, c);
            break;
        }
        return;
    }
    if (op == ATT_NOTIFY || op == ATT_INDICATE) {
        if (n < 3)
            return;
        uint16_t hnd = bt_get16(d + 1);
        if (op == ATT_INDICATE) {
            uint8_t cf = ATT_CONFIRM;
            l2cap_send(h, c, 0x0004, &cf, 1);
        }
        if (!c->encrypted)
            return; /* HID data only over an encrypted link */
        struct bt_report *r = report_at_val(c, hnd);
        if (r && r->type == 1 && c->hid.ready) {
            struct aurora_input_event ev[24];
            int k = hidmap_report(&c->hid, r->id, d + 3, n - 3, ev, 24);
            if (k > 0)
                h->pf.input(h->pf.ctx, ev, k);
        } else if (hnd && hnd == c->batt_val && n >= 4) {
            host_battery(h, c, d[3]);
        }
        return;
    }
    /* Requests from the device to our (empty) GATT server. */
    if (op == ATT_MTU_REQ) {
        uint8_t r[3] = { ATT_MTU_RSP };
        bt_put16(r + 1, OUR_MTU);
        l2cap_send(h, c, 0x0004, r, 3);
        if (n >= 3) {
            uint16_t m = bt_get16(d + 1);
            c->mtu = (uint16_t)(m < 23 ? 23 : m > OUR_MTU ? OUR_MTU : m);
        }
        return;
    }
    if (op & 0x40)
        return; /* commands get no response */
    if (op == ATT_CONFIRM || (op & 1))
        return;
    uint8_t e[5] = { ATT_ERROR, op, 0, 0,
                     (uint8_t)(op == ATT_GROUP_REQ || op == ATT_READ_TYPE_REQ || op == ATT_FIND_INFO_REQ ||
                                       op == 0x06 ? 0x0A : 0x06) };
    if (n >= 3)
        memcpy(e + 2, d + 1, 2);
    l2cap_send(h, c, 0x0004, e, 5);
}

void gatt_tick(struct bt_host *h, struct bt_conn *c)
{
    if (c->att_wait && bt_now(h) - c->att_sent_ms > 30000) {
        bt_log(h, BT_LOG_WARN, "gatt: ATT transaction %#x timed out; disconnecting", c->att_wait);
        c->att_wait = 0;
        host_disconnect(h, c, 0x13);
    }
}

void gatt_exchange_mtu(struct bt_host *h, struct bt_conn *c)
{
    uint8_t p[3] = { ATT_MTU_REQ };
    bt_put16(p + 1, OUR_MTU);
    att_send(h, c, p, 3);
}

void gatt_write_leds(struct bt_host *h, struct bt_conn *c, uint8_t hid_leds)
{
    if (!c->gatt_done || c->att_wait)
        return;
    for (int i = 0; i < c->nreports; i++)
        if (c->reports[i].type == 2 && c->reports[i].id == c->hid.lay.leds.report_id) {
            req_write(h, c, ATT_WRITE_CMD, c->reports[i].val, &hid_leds, 1);
            return;
        }
}
