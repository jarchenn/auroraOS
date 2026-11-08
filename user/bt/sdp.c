/* SDP client (Core spec Vol 3 Part B, 2.1e): one ServiceSearchAttribute
 * request for the HID service (UUID 0x1124), following continuation
 * states, and a data-element walker that finds the HID report descriptor
 * (attribute 0x0206, HIDDescriptorList) and the control/interrupt PSMs.
 *
 * The response is untrusted: every data element's size is checked against
 * its container, nesting is bounded, the reassembled response is bounded
 * by its buffer, and a continuation state longer than 16 bytes ends it. */
#include "host.h"

#define SDP_ERROR_RSP 0x01
#define SDP_SSA_REQ 0x06
#define SDP_SSA_RSP 0x07

struct de {
    uint8_t type;
    const uint8_t *val; /* content (after the header) */
    uint32_t len;       /* content length */
};

/* Parses one data element at d[0..n); returns its total size or 0. */
static size_t de_parse(const uint8_t *d, size_t n, struct de *out)
{
    if (!n)
        return 0;
    uint8_t type = d[0] >> 3, sz = d[0] & 7;
    size_t hdr = 1, len;
    if (type == 0) {
        len = 0;
    } else if (sz <= 4) {
        if ((type == 4 || type == 6 || type == 7 || type == 8))
            return 0; /* these need an explicit length */
        len = (size_t)1 << sz;
    } else {
        size_t lb = (size_t)1 << (sz - 5); /* 1, 2 or 4 length bytes */
        if (n < 1 + lb)
            return 0;
        len = 0;
        for (size_t i = 0; i < lb; i++)
            len = len << 8 | d[1 + i];
        hdr += lb;
    }
    if (len > n - hdr)
        return 0;
    out->type = type;
    out->val = d + hdr;
    out->len = (uint32_t)len;
    return hdr + len;
}

static uint32_t de_uint(const struct de *e)
{
    uint32_t v = 0;
    for (uint32_t i = 0; i < e->len && i < 4; i++)
        v = v << 8 | e->val[i];
    return v;
}

/* Finds a sequence (uuid16 0x0100 L2CAP, uint16 psm) anywhere below e. */
static int find_l2cap_psm(const struct de *e, int depth)
{
    if (depth > 6 || (e->type != 6 && e->type != 7))
        return -1;
    struct de a, b;
    size_t k = de_parse(e->val, e->len, &a);
    if (k && a.type == 3 && a.len == 2 && de_uint(&a) == 0x0100) {
        size_t k2 = de_parse(e->val + k, e->len - k, &b);
        if (k2 && b.type == 1 && b.len == 2)
            return (int)de_uint(&b);
    }
    for (size_t off = 0; off < e->len;) {
        struct de x;
        size_t m = de_parse(e->val + off, e->len - off, &x);
        if (!m)
            return -1;
        int r = find_l2cap_psm(&x, depth + 1);
        if (r >= 0)
            return r;
        off += m;
    }
    return -1;
}

int sdp_find_hid_descriptor(const uint8_t *d, size_t n, uint8_t *out, size_t cap, uint16_t *psm_ctrl,
                            uint16_t *psm_intr)
{
    struct de top;
    if (!de_parse(d, n, &top) || top.type != 6)
        return -1;
    int found = -1;
    for (size_t ro = 0; ro < top.len;) {          /* records */
        struct de rec;
        size_t rl = de_parse(top.val + ro, top.len - ro, &rec);
        if (!rl || rec.type != 6)
            return -1;
        ro += rl;
        for (size_t ao = 0; ao < rec.len;) {      /* attribute id, value pairs */
            struct de id, val;
            size_t il = de_parse(rec.val + ao, rec.len - ao, &id);
            if (!il || id.type != 1 || id.len != 2)
                return -1;
            size_t vl = de_parse(rec.val + ao + il, rec.len - ao - il, &val);
            if (!vl)
                return -1;
            ao += il + vl;
            uint32_t aid = de_uint(&id);
            if (aid == 0x0004 && psm_ctrl) {
                int p = find_l2cap_psm(&val, 0);
                if (p > 0)
                    *psm_ctrl = (uint16_t)p;
            } else if (aid == 0x000D && psm_intr) {
                int p = find_l2cap_psm(&val, 0);
                if (p > 0)
                    *psm_intr = (uint16_t)p;
            } else if (aid == 0x0206 && val.type == 6 && found < 0) {
                /* HIDDescriptorList: sequence of (uint8 type, text descriptor) */
                for (size_t so = 0; so < val.len;) {
                    struct de pair, t, s;
                    size_t pl = de_parse(val.val + so, val.len - so, &pair);
                    if (!pl || pair.type != 6)
                        return -1;
                    so += pl;
                    size_t tl = de_parse(pair.val, pair.len, &t);
                    if (!tl || t.type != 1)
                        continue;
                    size_t sl = de_parse(pair.val + tl, pair.len - tl, &s);
                    if (!sl || s.type != 4 || de_uint(&t) != 0x22)
                        continue;
                    if (s.len > cap)
                        return -2;
                    memcpy(out, s.val, s.len);
                    found = (int)s.len;
                    break;
                }
            }
        }
    }
    return found;
}

static void send_req(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch, const uint8_t *cont, uint8_t clen)
{
    uint8_t p[48];
    size_t n = 0;
    p[n++] = SDP_SSA_REQ;
    c->sdp_tid++;
    p[n++] = (uint8_t)(c->sdp_tid >> 8);
    p[n++] = (uint8_t)c->sdp_tid;
    size_t lenpos = n;
    n += 2;
    static const uint8_t pattern[] = { 0x35, 0x03, 0x19, 0x11, 0x24 };   /* seq { UUID 0x1124 } */
    static const uint8_t attrs[] = { 0x35, 0x05, 0x0A, 0x00, 0x00, 0xFF, 0xFF }; /* all attributes */
    memcpy(p + n, pattern, sizeof pattern);
    n += sizeof pattern;
    p[n++] = 0x02; /* MaximumAttributeByteCount 512 */
    p[n++] = 0x00;
    memcpy(p + n, attrs, sizeof attrs);
    n += sizeof attrs;
    p[n++] = clen;
    memcpy(p + n, cont, clen);
    n += clen;
    p[lenpos] = (uint8_t)((n - 5) >> 8);
    p[lenpos + 1] = (uint8_t)(n - 5);
    l2cap_send(h, c, ch->rcid, p, n);
}

void sdp_start(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch)
{
    c->sdp_len = 0;
    send_req(h, c, ch, NULL, 0);
}

void sdp_data(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch, const uint8_t *d, size_t n)
{
    if (n < 5)
        return;
    uint16_t tid = (uint16_t)(d[1] << 8 | d[2]), plen = (uint16_t)(d[3] << 8 | d[4]);
    if (tid != c->sdp_tid || plen + 5u > n)
        return;
    if (d[0] == SDP_ERROR_RSP || d[0] != SDP_SSA_RSP || plen < 3) {
        bt_log(h, BT_LOG_WARN, "sdp: error response");
        host_sdp_done(h, c, ch, false);
        return;
    }
    const uint8_t *p = d + 5;
    uint16_t cnt = (uint16_t)(p[0] << 8 | p[1]);
    if (cnt + 3u > plen)
        return host_sdp_done(h, c, ch, false);
    uint8_t clen = p[2 + cnt];
    if (clen > 16 || 3u + cnt + clen > plen || c->sdp_len + cnt > sizeof c->sdp_buf) {
        bt_log(h, BT_LOG_WARN, "sdp: malformed or oversized response");
        return host_sdp_done(h, c, ch, false);
    }
    memcpy(c->sdp_buf + c->sdp_len, p + 2, cnt);
    c->sdp_len = (uint16_t)(c->sdp_len + cnt);
    if (clen) {
        send_req(h, c, ch, p + 3 + cnt, clen);
        return;
    }
    host_sdp_done(h, c, ch, true);
}
