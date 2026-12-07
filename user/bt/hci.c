/* HCI over USB (Core spec Vol 4 Part B, 2.1a/b): command flow control,
 * ACL buffer accounting and fragmentation, and reassembly of events and ACL
 * packets from the transport's transfer records.
 *
 * Events arrive on the interrupt endpoint in packets of at most its max
 * packet size, ACL data on the bulk endpoint in packets of at most its
 * max packet size; neither boundary is trusted. Both streams are
 * reassembled by their headers (event: code + length; ACL: handle + length);
 * a header announcing more than the largest legal packet resynchronises the
 * stream (counted in bad_packets). */
#include "host.h"

#define OP_RESET 0x0C03

void hci_reset_queues(struct bt_host *h)
{
    h->cmdq_r = h->cmdq_w = 0;
    h->credits = 1;
    h->pending_op = 0;
    h->aclq_r = h->aclq_w = 0;
    h->evlen = h->acllen = 0;
    h->acl_free = h->acl_total;
    h->le_free = h->le_total;
}

void hci_cmd(struct bt_host *h, uint16_t op, const void *params, uint8_t plen)
{
    if (h->cmdq_w - h->cmdq_r >= BT_CMDQ) {
        bt_log(h, BT_LOG_ERROR, "hci: command queue full, dropping %04x", op);
        return;
    }
    int i = h->cmdq_w++ % BT_CMDQ;
    bt_put16(h->cmdq[i].buf, op);
    h->cmdq[i].buf[2] = plen;
    if (plen)
        memcpy(h->cmdq[i].buf + 3, params, plen);
    h->cmdq[i].len = (uint16_t)(3 + plen);
    hci_pump(h);
}

bool hci_conn_is_le(struct bt_host *h, uint16_t handle)
{
    struct bt_conn *c = host_conn(h, handle);
    return c ? c->le : false;
}

void hci_pump(struct bt_host *h)
{
    while (h->credits && h->cmdq_r != h->cmdq_w) {
        uint8_t *b = h->cmdq[h->cmdq_r % BT_CMDQ].buf;
        uint16_t len = h->cmdq[h->cmdq_r % BT_CMDQ].len;
        h->cmdq_r++;
        int actual = 0;
        /* HCI command: class request to the interface (bmRequestType 0x20). */
        int r = h->pf.control(h->pf.ctx, 0x20, 0, 0, 0, b, len, &actual);
        if (r < 0) {
            bt_log(h, BT_LOG_ERROR, "hci: command %04x not accepted by the transport (%d)", bt_get16(b), r);
            continue;
        }
        h->credits--;
        h->pending_op = bt_get16(b);
        h->pending_ms = bt_now(h);
    }
    while (h->aclq_r != h->aclq_w) {
        int i = h->aclq_r % 32;
        struct bt_conn *c = host_conn(h, h->aclq[i].handle);
        if (!c) { /* disconnected meanwhile */
            h->aclq_r++;
            continue;
        }
        bool le = c->le && !h->le_shared;
        uint16_t *free_ = le ? &h->le_free : &h->acl_free;
        if (!*free_)
            break;
        if (h->pf.bulk_out(h->pf.ctx, h->aclq[i].buf, h->aclq[i].len) < 0)
            bt_log(h, BT_LOG_ERROR, "hci: ACL write failed");
        else {
            (*free_)--;
            c->acl_outstanding++;
        }
        h->aclq_r++;
        h->acl_out++;
    }
}

void hci_completed(struct bt_host *h, uint16_t handle, uint16_t n)
{
    struct bt_conn *c = host_conn(h, handle);
    if (!c)
        return;
    n = n > c->acl_outstanding ? c->acl_outstanding : n;
    c->acl_outstanding = (uint16_t)(c->acl_outstanding - n);
    bool le = c->le && !h->le_shared;
    uint16_t *free_ = le ? &h->le_free : &h->acl_free;
    uint16_t total = le ? h->le_total : h->acl_total;
    *free_ = (uint16_t)(*free_ + n > total ? total : *free_ + n);
}

/* Fragments an L2CAP frame (header + payload) to the controller's buffer
 * size and queues the fragments in order. */
void hci_acl_send(struct bt_host *h, struct bt_conn *c, uint16_t cid, const uint8_t *payload, size_t len)
{
    if (!c || len > 2000)
        return;
    uint8_t frame[2004];
    bt_put16(frame, (uint16_t)len);
    bt_put16(frame + 2, cid);
    memcpy(frame + 4, payload, len);
    size_t total = len + 4, off = 0;
    uint16_t mtu = c->le && !h->le_shared ? h->le_mtu : h->acl_mtu;
    if (mtu < 23 || mtu > 1021)
        mtu = mtu < 23 ? 23 : 1021;
    bool first = true;
    while (off < total) {
        if (h->aclq_w - h->aclq_r >= 32) {
            bt_log(h, BT_LOG_ERROR, "hci: ACL queue full, dropping %zu bytes on handle %03x", total - off, c->handle);
            return;
        }
        size_t n = total - off > mtu ? mtu : total - off;
        int i = h->aclq_w++ % 32;
        /* PB: first non-automatically-flushable (LE) / flushable (BR/EDR) start, then continuing. */
        uint16_t pb = first ? (c->le ? 0x0000 : 0x2000) : 0x1000;
        bt_put16(h->aclq[i].buf, (uint16_t)(c->handle | pb));
        bt_put16(h->aclq[i].buf + 2, (uint16_t)n);
        memcpy(h->aclq[i].buf + 4, frame + off, n);
        h->aclq[i].handle = c->handle;
        h->aclq[i].len = (uint16_t)(n + 4);
        off += n;
        first = false;
    }
    hci_pump(h);
}

static void acl_packet(struct bt_host *h, const uint8_t *p, size_t n)
{
    uint16_t hdr = bt_get16(p), len = bt_get16(p + 2);
    uint16_t handle = hdr & 0x0FFF, pb = (hdr >> 12) & 3;
    const uint8_t *d = p + 4;
    h->acl_in++;
    struct bt_conn *c = host_conn(h, handle);
    if (!c || len + 4u != n)
        return;
    if (pb == 2 || pb == 0) { /* start of an L2CAP frame */
        if (len < 4) {
            h->bad_packets++;
            c->rx_len = c->rx_need = 0;
            return;
        }
        uint16_t need = (uint16_t)(bt_get16(d) + 4);
        if (need > sizeof c->rx) {
            h->bad_packets++;
            bt_log(h, BT_LOG_WARN, "l2cap: %u-byte frame on handle %03x too large; dropped", need, handle);
            c->rx_len = c->rx_need = 0;
            return;
        }
        c->rx_need = need;
        c->rx_len = 0;
    } else if (pb == 1) {
        if (!c->rx_need) {
            h->bad_packets++;
            return;
        }
    } else {
        h->bad_packets++;
        return;
    }
    if (c->rx_len + len > c->rx_need) {
        h->bad_packets++;
        c->rx_len = c->rx_need = 0;
        return;
    }
    memcpy(c->rx + c->rx_len, d, len);
    c->rx_len = (uint16_t)(c->rx_len + len);
    if (c->rx_len == c->rx_need) {
        uint16_t full = c->rx_len;
        c->rx_len = c->rx_need = 0;
        host_acl(h, handle, c->rx, full);
    }
}

void hci_transport_in(struct bt_host *h, int kind, const uint8_t *d, size_t n)
{
    if (kind == BT_REC_EVENT) {
        while (n) {
            size_t want = h->evlen < 2 ? 2 - h->evlen : (size_t)h->evbuf[1] + 2 - h->evlen;
            size_t take = n < want ? n : want;
            memcpy(h->evbuf + h->evlen, d, take);
            h->evlen = (uint16_t)(h->evlen + take);
            d += take;
            n -= take;
            if (h->evlen >= 2 && h->evlen == (size_t)h->evbuf[1] + 2) {
                h->events++;
                uint16_t len = h->evlen;
                h->evlen = 0;
                host_event(h, h->evbuf, len);
            }
        }
    } else if (kind == BT_REC_ACL) {
        while (n) {
            size_t want = h->acllen < 4 ? 4 - h->acllen : (size_t)bt_get16(h->aclbuf + 2) + 4 - h->acllen;
            size_t take = n < want ? n : want;
            memcpy(h->aclbuf + h->acllen, d, take);
            h->acllen = (uint16_t)(h->acllen + take);
            d += take;
            n -= take;
            if (h->acllen == 4 && bt_get16(h->aclbuf + 2) > sizeof h->aclbuf - 4) {
                h->bad_packets++;
                h->acllen = 0; /* impossible length: resynchronise */
                continue;
            }
            if (h->acllen >= 4 && h->acllen == (size_t)bt_get16(h->aclbuf + 2) + 4) {
                uint16_t len = h->acllen;
                h->acllen = 0;
                acl_packet(h, h->aclbuf, len);
            }
        }
    }
}
