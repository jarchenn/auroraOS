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

/* ---- 2.2: the audio records of a sink -------------------------------------------------- */

/* Calls back for every UUID16 (and UUID32 < 0x10000) found below e. */
static bool has_uuid(const struct de *e, uint16_t uuid, int depth)
{
    if (depth > 6)
        return false;
    if (e->type == 3)
        return (e->len == 2 || e->len == 4) && de_uint(e) == uuid;
    if (e->type != 6 && e->type != 7)
        return false;
    for (size_t off = 0; off < e->len;) {
        struct de x;
        size_t m = de_parse(e->val + off, e->len - off, &x);
        if (!m)
            return false;
        if (has_uuid(&x, uuid, depth + 1))
            return true;
        off += m;
    }
    return false;
}

/* BluetoothProfileDescriptorList: seq { seq { uuid, uint16 version } }: the version for uuid. */
static uint16_t profile_version(const struct de *e, uint16_t uuid)
{
    if (e->type != 6)
        return 0;
    for (size_t off = 0; off < e->len;) {
        struct de pair, u, v;
        size_t m = de_parse(e->val + off, e->len - off, &pair);
        if (!m)
            return 0;
        off += m;
        if (pair.type != 6)
            continue;
        size_t k = de_parse(pair.val, pair.len, &u);
        if (!k || u.type != 3 || de_uint(&u) != uuid)
            continue;
        if (de_parse(pair.val + k, pair.len - k, &v) && v.type == 1 && v.len == 2)
            return (uint16_t)de_uint(&v);
    }
    return 0;
}

int sdp_audio_info(const uint8_t *d, size_t n, struct bt_sdp_audio *out)
{
    memset(out, 0, sizeof *out);
    struct de top;
    if (!de_parse(d, n, &top) || top.type != 6)
        return -1;
    for (size_t ro = 0; ro < top.len;) {
        struct de rec;
        size_t rl = de_parse(top.val + ro, top.len - ro, &rec);
        if (!rl || rec.type != 6)
            return -1;
        ro += rl;
        bool sink = false, tg = false, ct = false;
        int psm = -1;
        uint16_t a2dp_ver = 0, avrcp_ver = 0, feat = 0, avdtp_ver = 0;
        for (size_t ao = 0; ao < rec.len;) {
            struct de id, val;
            size_t il = de_parse(rec.val + ao, rec.len - ao, &id);
            if (!il || id.type != 1 || id.len != 2)
                return -1;
            size_t vl = de_parse(rec.val + ao + il, rec.len - ao - il, &val);
            if (!vl)
                return -1;
            ao += il + vl;
            uint32_t aid = de_uint(&id);
            if (aid == 0x0001) { /* ServiceClassIDList */
                sink |= has_uuid(&val, 0x110B, 0);
                tg |= has_uuid(&val, 0x110C, 0);
                ct |= has_uuid(&val, 0x110E, 0) || has_uuid(&val, 0x110F, 0);
            } else if (aid == 0x0004) { /* ProtocolDescriptorList: L2CAP PSM, AVDTP version */
                psm = find_l2cap_psm(&val, 0);
                if (val.type == 6) {
                    for (size_t off = 0; off < val.len;) {
                        struct de pd, u, v;
                        size_t m = de_parse(val.val + off, val.len - off, &pd);
                        if (!m)
                            break;
                        off += m;
                        if (pd.type != 6)
                            continue;
                        size_t k = de_parse(pd.val, pd.len, &u);
                        if (k && u.type == 3 && de_uint(&u) == 0x0019 && de_parse(pd.val + k, pd.len - k, &v) &&
                            v.type == 1)
                            avdtp_ver = (uint16_t)de_uint(&v);
                    }
                }
            } else if (aid == 0x0009) { /* BluetoothProfileDescriptorList */
                a2dp_ver = profile_version(&val, 0x110D);
                avrcp_ver = profile_version(&val, 0x110E);
            } else if (aid == 0x0311 && val.type == 1 && val.len == 2) { /* SupportedFeatures */
                feat = (uint16_t)de_uint(&val);
            }
        }
        if (sink) {
            out->a2dp_sink = true;
            out->avdtp_psm = psm > 0 ? (uint16_t)psm : 0;
            out->avdtp_ver = avdtp_ver;
            out->a2dp_ver = a2dp_ver;
        }
        if (tg) {
            out->avrcp_tg = true;
            out->avrcp_ver = avrcp_ver;
            out->tg_features = feat;
        }
        if (ct)
            out->avrcp_ct = true;
    }
    return 0;
}

/* ---- 2.2: the SDP server ------------------------------------------------------------------
 * Three records: A2DP source, AVRCP controller (category 2: absolute
 * volume) and AVRCP target (category 1: the device's buttons). Requests:
 * ServiceSearch, ServiceAttribute, ServiceSearchAttribute, with
 * continuation states (a 2-byte offset into the full response). */

#define REC_A2DP 0x00010001u
#define REC_AVRCP_CT 0x00010002u
#define REC_AVRCP_TG 0x00010003u

struct sdp_attr {
    uint16_t id;
    uint8_t len;
    const uint8_t *val;
};

#define U16(v) 0x09, (uint8_t)((v) >> 8), (uint8_t)(v)
#define UUID(v) 0x19, (uint8_t)((v) >> 8), (uint8_t)(v)
#define ATTR(i, arr) { i, (uint8_t)sizeof(arr), arr }

static const uint8_t a_h1[] = { 0x0A, 0x00, 0x01, 0x00, 0x01 };
static const uint8_t a_cls1[] = { 0x35, 0x03, UUID(0x110A) };
static const uint8_t a_proto1[] = { 0x35, 0x10, 0x35, 0x06, UUID(0x0100), U16(0x0019), 0x35, 0x06, UUID(0x0019),
                                    U16(0x0103) };
static const uint8_t a_browse[] = { 0x35, 0x03, UUID(0x1002) };
static const uint8_t a_prof1[] = { 0x35, 0x08, 0x35, 0x06, UUID(0x110D), U16(0x0103) };
static const uint8_t a_name1[] = { 0x25, 0x0C, 'A', 'u', 'd', 'i', 'o', ' ', 'S', 'o', 'u', 'r', 'c', 'e' };
static const uint8_t a_feat1[] = { U16(0x0001) }; /* player */

static const uint8_t a_h2[] = { 0x0A, 0x00, 0x01, 0x00, 0x02 };
static const uint8_t a_cls2[] = { 0x35, 0x06, UUID(0x110E), UUID(0x110F) };
static const uint8_t a_proto23[] = { 0x35, 0x10, 0x35, 0x06, UUID(0x0100), U16(0x0017), 0x35, 0x06, UUID(0x0017),
                                     U16(0x0104) };
static const uint8_t a_prof23[] = { 0x35, 0x08, 0x35, 0x06, UUID(0x110E), U16(0x0106) };
static const uint8_t a_name2[] = { 0x25, 0x0E, 'R', 'e', 'm', 'o', 't', 'e', ' ', 'C', 'o', 'n', 't', 'r', 'o', 'l' };
static const uint8_t a_feat2[] = { U16(0x0002) }; /* category 2: monitor/amplifier (absolute volume) */

static const uint8_t a_h3[] = { 0x0A, 0x00, 0x01, 0x00, 0x03 };
static const uint8_t a_cls3[] = { 0x35, 0x03, UUID(0x110C) };
static const uint8_t a_name3[] = { 0x25, 0x0D, 'R', 'e', 'm', 'o', 't', 'e', ' ', 'T', 'a', 'r', 'g', 'e', 't' };
static const uint8_t a_feat3[] = { U16(0x0001) }; /* category 1: player/recorder (the device's buttons) */

static const struct sdp_attr rec1[] = { ATTR(0x0000, a_h1), ATTR(0x0001, a_cls1), ATTR(0x0004, a_proto1),
                                        ATTR(0x0005, a_browse), ATTR(0x0009, a_prof1), ATTR(0x0100, a_name1),
                                        ATTR(0x0311, a_feat1) };
static const struct sdp_attr rec2[] = { ATTR(0x0000, a_h2), ATTR(0x0001, a_cls2), ATTR(0x0004, a_proto23),
                                        ATTR(0x0005, a_browse), ATTR(0x0009, a_prof23), ATTR(0x0100, a_name2),
                                        ATTR(0x0311, a_feat2) };
static const struct sdp_attr rec3[] = { ATTR(0x0000, a_h3), ATTR(0x0001, a_cls3), ATTR(0x0004, a_proto23),
                                        ATTR(0x0005, a_browse), ATTR(0x0009, a_prof23), ATTR(0x0100, a_name3),
                                        ATTR(0x0311, a_feat3) };
static const struct {
    uint32_t handle;
    const struct sdp_attr *a;
    int n;
} records[] = { { REC_A2DP, rec1, 7 }, { REC_AVRCP_CT, rec2, 7 }, { REC_AVRCP_TG, rec3, 7 } };
#define NREC 3

/* A UUID data element (16, 32 or 128 bit) as a 16-bit Bluetooth base UUID; -1 otherwise. */
static int32_t uuid16_of(const struct de *e)
{
    static const uint8_t base[12] = { 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB };
    if (e->type != 3)
        return -1;
    if (e->len == 2)
        return (int32_t)de_uint(e);
    if (e->len == 4)
        return de_uint(e) <= 0xFFFF ? (int32_t)de_uint(e) : -1;
    if (e->len == 16 && !e->val[0] && !e->val[1] && !memcmp(e->val + 4, base, 12))
        return (int32_t)(e->val[2] << 8 | e->val[3]);
    return -1;
}

static bool rec_has_uuid(int r, uint16_t uuid)
{
    for (int i = 0; i < records[r].n; i++) {
        struct de v;
        if (de_parse(records[r].a[i].val, records[r].a[i].len, &v) && has_uuid(&v, uuid, 0))
            return true;
    }
    return false;
}

/* Does record r match every UUID of the pattern (a sequence of UUIDs)? */
static int rec_matches(int r, const struct de *pat)
{
    int count = 0;
    for (size_t off = 0; off < pat->len;) {
        struct de u;
        size_t m = de_parse(pat->val + off, pat->len - off, &u);
        if (!m)
            return -1;
        off += m;
        int32_t v = uuid16_of(&u);
        if (u.type != 3)
            return -1;
        if (++count > 12)
            return -1; /* the specification allows 12 UUIDs */
        if (v < 0 || !rec_has_uuid(r, (uint16_t)v))
            return 0;
    }
    return count ? 1 : -1;
}

/* Is attribute id in the list (a sequence of uint16 ids and uint32 ranges)? */
static int attr_wanted(const struct de *list, uint16_t id)
{
    for (size_t off = 0; off < list->len;) {
        struct de a;
        size_t m = de_parse(list->val + off, list->len - off, &a);
        if (!m || a.type != 1 || (a.len != 2 && a.len != 4))
            return -1;
        off += m;
        uint32_t v = de_uint(&a);
        if (a.len == 2 ? v == id : (id >= (v >> 16) && id <= (v & 0xFFFF)))
            return 1;
    }
    return 0;
}

static size_t put_seq_hdr(uint8_t *o, size_t len)
{
    if (len < 256) {
        o[0] = 0x35;
        o[1] = (uint8_t)len;
        return 2;
    }
    o[0] = 0x36;
    o[1] = (uint8_t)(len >> 8);
    o[2] = (uint8_t)len;
    return 3;
}

/* Record r's wanted attributes as a data element sequence; returns length or 0 on a bad list. */
static size_t rec_attrs(int r, const struct de *list, uint8_t *o, size_t cap)
{
    uint8_t body[512];
    size_t n = 0;
    for (int i = 0; i < records[r].n; i++) {
        int w = attr_wanted(list, records[r].a[i].id);
        if (w < 0)
            return 0;
        if (!w)
            continue;
        if (n + 3 + records[r].a[i].len > sizeof body)
            return 0;
        body[n++] = 0x09;
        body[n++] = (uint8_t)(records[r].a[i].id >> 8);
        body[n++] = (uint8_t)records[r].a[i].id;
        memcpy(body + n, records[r].a[i].val, records[r].a[i].len);
        n += records[r].a[i].len;
    }
    if (n + 3 > cap)
        return 0;
    size_t k = put_seq_hdr(o, n);
    memcpy(o + k, body, n);
    return k + n;
}

static size_t sdp_error(uint8_t *out, const uint8_t *req, uint16_t code)
{
    out[0] = 0x01;
    out[1] = req[1];
    out[2] = req[2];
    out[3] = 0;
    out[4] = 2;
    out[5] = (uint8_t)(code >> 8);
    out[6] = (uint8_t)code;
    return 7;
}

size_t sdp_server_respond(const uint8_t *req, size_t n, uint16_t max, uint8_t *out, size_t cap)
{
    if (n < 5 || cap < 64)
        return 0;
    uint16_t plen = (uint16_t)(req[3] << 8 | req[4]);
    if (5u + plen != n)
        return sdp_error(out, req, 0x0004); /* invalid PDU size */
    const uint8_t *p = req + 5;
    size_t pl = plen, off = 0;
    uint8_t pdu = req[0];
    struct de pat, list;
    uint32_t handle = 0;
    if (pdu == 0x02 || pdu == 0x06) {
        size_t m = de_parse(p, pl, &pat);
        if (!m || pat.type != 6)
            return sdp_error(out, req, 0x0003);
        off = m;
    } else if (pdu == 0x04) {
        if (pl < 4)
            return sdp_error(out, req, 0x0003);
        handle = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
        off = 4;
    } else {
        return sdp_error(out, req, 0x0003); /* invalid request syntax */
    }
    if (off + 2 > pl)
        return sdp_error(out, req, 0x0003);
    uint16_t limit = (uint16_t)(p[off] << 8 | p[off + 1]);
    off += 2;
    if (pdu != 0x02) {
        size_t m = de_parse(p + off, pl - off, &list);
        if (!m || list.type != 6)
            return sdp_error(out, req, 0x0003);
        off += m;
    }
    if (off + 1 > pl)
        return sdp_error(out, req, 0x0003);
    uint8_t clen = p[off];
    if (off + 1 + clen != pl || (clen != 0 && clen != 2))
        return sdp_error(out, req, 0x0005); /* invalid continuation state */
    size_t from = clen ? (size_t)(p[off + 1] << 8 | p[off + 2]) : 0;

    if (pdu == 0x02) { /* ServiceSearch: handles */
        uint8_t r[5 + 4 + 4 * NREC + 1];
        size_t k = 9, cnt = 0;
        for (int i = 0; i < NREC && cnt < limit; i++) {
            int mt = rec_matches(i, &pat);
            if (mt < 0)
                return sdp_error(out, req, 0x0003);
            if (mt) {
                r[k] = (uint8_t)(records[i].handle >> 24);
                r[k + 1] = (uint8_t)(records[i].handle >> 16);
                r[k + 2] = (uint8_t)(records[i].handle >> 8);
                r[k + 3] = (uint8_t)records[i].handle;
                k += 4;
                cnt++;
            }
        }
        r[0] = 0x03;
        r[1] = req[1];
        r[2] = req[2];
        r[5] = r[7] = 0;
        r[6] = r[8] = (uint8_t)cnt;
        r[k++] = 0;
        r[3] = (uint8_t)((k - 5) >> 8);
        r[4] = (uint8_t)(k - 5);
        memcpy(out, r, k);
        return k;
    }
    /* the full attribute data, then the part from `from` on */
    uint8_t full[1024];
    size_t fn = 0;
    if (pdu == 0x04) {
        int r = -1;
        for (int i = 0; i < NREC; i++)
            if (records[i].handle == handle)
                r = i;
        if (r < 0)
            return sdp_error(out, req, 0x0002); /* invalid record handle */
        fn = rec_attrs(r, &list, full, sizeof full);
        if (!fn)
            return sdp_error(out, req, 0x0003);
    } else {
        uint8_t body[1000];
        size_t bn = 0;
        for (int i = 0; i < NREC; i++) {
            int mt = rec_matches(i, &pat);
            if (mt < 0)
                return sdp_error(out, req, 0x0003);
            if (!mt)
                continue;
            size_t k = rec_attrs(i, &list, body + bn, sizeof body - bn);
            if (!k)
                return sdp_error(out, req, 0x0003);
            bn += k;
        }
        fn = put_seq_hdr(full, bn);
        memcpy(full + fn, body, bn);
        fn += bn;
    }
    if (from > fn)
        return sdp_error(out, req, 0x0005);
    if (limit < 7)
        limit = 7;
    size_t room = cap - 5 - 2 - 3;
    size_t part = fn - from;
    if (part > limit)
        part = limit;
    if (part > room)
        part = room;
    size_t k = 0;
    out[k++] = pdu == 0x04 ? 0x05 : 0x07;
    out[k++] = req[1];
    out[k++] = req[2];
    k += 2;
    out[k++] = (uint8_t)(part >> 8);
    out[k++] = (uint8_t)part;
    memcpy(out + k, full + from, part);
    k += part;
    if (from + part < fn) {
        out[k++] = 2;
        out[k++] = (uint8_t)((from + part) >> 8);
        out[k++] = (uint8_t)(from + part);
    } else {
        out[k++] = 0;
    }
    out[3] = (uint8_t)((k - 5) >> 8);
    out[4] = (uint8_t)(k - 5);
    return k;
}

void sdp_server(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch, const uint8_t *d, size_t n)
{
    uint8_t out[700];
    size_t cap = ch->rmtu < sizeof out ? ch->rmtu : sizeof out;
    size_t k = sdp_server_respond(d, n, (uint16_t)(cap > 64 ? cap - 16 : 48), out, cap);
    if (k)
        l2cap_send(h, c, ch->rcid, out, k);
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
    /* HID: seq { UUID 0x1124 }; audio (2.2): seq { UUID 0x0100 (L2CAP) }, i.e.
     * every record, to see the A2DP sink and AVRCP records in one search */
    uint8_t pattern[] = { 0x35, 0x03, 0x19, 0x11, 0x24 };
    if (c->sdp_what == SDP_WANT_AUDIO) {
        pattern[3] = 0x01;
        pattern[4] = 0x00;
    }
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
