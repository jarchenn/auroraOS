/* L2CAP (Core spec Vol 3 Part A, 2.1b/e): the fixed channels (BR/EDR
 * signalling 0x0001, ATT 0x0004, LE signalling 0x0005, SMP 0x0006),
 * BR/EDR connection-oriented channels in basic mode (SDP, HID control and
 * interrupt), and LE credit-based connection-oriented channels.
 *
 * Every length and identifier comes from the peer and is checked; a
 * malformed signalling command is answered with Command Reject. */
#include "host.h"

enum { CH_CLOSED = 0, CH_WAIT_RSP, CH_CONFIG, CH_OPEN, CH_WAIT_DISC };

#define SIG_REJECT 0x01
#define SIG_CONN_REQ 0x02
#define SIG_CONN_RSP 0x03
#define SIG_CONF_REQ 0x04
#define SIG_CONF_RSP 0x05
#define SIG_DISC_REQ 0x06
#define SIG_DISC_RSP 0x07
#define SIG_ECHO_REQ 0x08
#define SIG_ECHO_RSP 0x09
#define SIG_INFO_REQ 0x0A
#define SIG_INFO_RSP 0x0B
#define SIG_PARAM_REQ 0x12
#define SIG_PARAM_RSP 0x13
#define SIG_LE_CONN_REQ 0x14
#define SIG_LE_CONN_RSP 0x15
#define SIG_CREDITS 0x16

#define LE_COC_CREDITS 8
#define LE_COC_MPS 64

static void sig_send(struct bt_host *h, struct bt_conn *c, uint8_t code, uint8_t ident, const uint8_t *d, uint16_t n)
{
    uint8_t b[64];
    if (n > sizeof b - 4)
        return;
    b[0] = code;
    b[1] = ident;
    bt_put16(b + 2, n);
    memcpy(b + 4, d, n);
    hci_acl_send(h, c, c->le ? 0x0005 : 0x0001, b, (size_t)n + 4);
}

static uint8_t next_ident(struct bt_conn *c)
{
    c->sig_ident = (uint8_t)(c->sig_ident + 1);
    if (!c->sig_ident)
        c->sig_ident = 1;
    return c->sig_ident;
}

static void reject(struct bt_host *h, struct bt_conn *c, uint8_t ident, uint16_t reason)
{
    uint8_t d[2];
    bt_put16(d, reason);
    sig_send(h, c, SIG_REJECT, ident, d, 2);
}

struct bt_chan *l2cap_chan_psm(struct bt_conn *c, uint16_t psm)
{
    for (int i = 0; i < BT_MAX_CHAN; i++)
        if (c->chans[i].used && c->chans[i].psm == psm)
            return &c->chans[i];
    return NULL;
}

struct bt_chan *l2cap_chan_lcid(struct bt_conn *c, uint16_t lcid)
{
    for (int i = 0; i < BT_MAX_CHAN; i++)
        if (c->chans[i].used && c->chans[i].lcid == lcid)
            return &c->chans[i];
    return NULL;
}

static struct bt_chan *chan_ident(struct bt_conn *c, uint8_t ident)
{
    for (int i = 0; i < BT_MAX_CHAN; i++)
        if (c->chans[i].used && c->chans[i].ident == ident && c->chans[i].state == CH_WAIT_RSP)
            return &c->chans[i];
    return NULL;
}

static struct bt_chan *chan_new(struct bt_conn *c, uint16_t psm)
{
    for (int i = 0; i < BT_MAX_CHAN; i++)
        if (!c->chans[i].used) {
            struct bt_chan *ch = &c->chans[i];
            memset(ch, 0, sizeof *ch);
            ch->used = true;
            ch->psm = psm;
            ch->lcid = 0;
            for (int k = 0; k < 64 && !ch->lcid; k++) {
                if (c->next_cid < 0x0040 || c->next_cid > 0x007F)
                    c->next_cid = 0x0040;
                uint16_t cand = c->next_cid++;
                if (!l2cap_chan_lcid(c, cand))
                    ch->lcid = cand;
            }
            ch->lmtu = 672;
            ch->rmtu = 672;
            return ch;
        }
    return NULL;
}

static void chan_free(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch, bool notify)
{
    bool was_open = ch->state == CH_OPEN;
    ch->state = CH_CLOSED;
    if (notify || was_open)
        host_chan_closed(h, c, ch);
    ch->used = false;
}

static void send_config(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch)
{
    uint8_t d[8];
    bt_put16(d, ch->rcid);
    bt_put16(d + 2, 0);       /* flags */
    d[4] = 0x01;              /* option: MTU */
    d[5] = 2;
    bt_put16(d + 6, ch->lmtu);
    ch->ident = next_ident(c);
    sig_send(h, c, SIG_CONF_REQ, ch->ident, d, 8);
}

static void maybe_open(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch)
{
    if (ch->state == CH_CONFIG && ch->cfg_in && ch->cfg_out) {
        ch->state = CH_OPEN;
        bt_log(h, BT_LOG_DEBUG, "l2cap: PSM %#x open (local %#x, remote %#x, MTU %u)", ch->psm, ch->lcid, ch->rcid,
               ch->rmtu);
        host_chan_open(h, c, ch);
    }
}

struct bt_chan *l2cap_connect(struct bt_host *h, struct bt_conn *c, uint16_t psm)
{
    if (c->le)
        return NULL;
    struct bt_chan *ch = chan_new(c, psm);
    if (!ch)
        return NULL;
    ch->state = CH_WAIT_RSP;
    ch->ident = next_ident(c);
    uint8_t d[4];
    bt_put16(d, psm);
    bt_put16(d + 2, ch->lcid);
    sig_send(h, c, SIG_CONN_REQ, ch->ident, d, 4);
    return ch;
}

void l2cap_close(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch)
{
    if (!ch || !ch->used)
        return;
    if (ch->state == CH_OPEN || ch->state == CH_CONFIG) {
        uint8_t d[4];
        bt_put16(d, ch->rcid);
        bt_put16(d + 2, ch->lcid);
        ch->ident = next_ident(c);
        sig_send(h, c, SIG_DISC_REQ, ch->ident, d, 4);
        host_chan_closed(h, c, ch);
        ch->state = CH_WAIT_DISC;
        return;
    }
    chan_free(h, c, ch, false);
}

/* ---- BR/EDR signalling ------------------------------------------------------------ */

static void br_signal(struct bt_host *h, struct bt_conn *c, uint8_t code, uint8_t ident, const uint8_t *d, uint16_t n)
{
    struct bt_chan *ch;
    switch (code) {
    case SIG_CONN_REQ: {
        if (n < 4)
            return reject(h, c, ident, 0);
        uint16_t psm = bt_get16(d), scid = bt_get16(d + 2);
        uint8_t r[8];
        bt_put16(r + 2, scid);
        bt_put16(r + 6, 0);
        if (scid < 0x0040 || !host_accept_psm(h, c, psm) || !(ch = chan_new(c, psm))) {
            bt_put16(r, 0);
            bt_put16(r + 4, host_accept_psm(h, c, psm) ? 0x0004 /* no resources */ : 0x0002 /* PSM not supported */);
            sig_send(h, c, SIG_CONN_RSP, ident, r, 8);
            bt_log(h, BT_LOG_INFO, "l2cap: refused incoming PSM %#x", psm);
            return;
        }
        ch->rcid = scid;
        ch->incoming = true;
        ch->state = CH_CONFIG;
        bt_put16(r, ch->lcid);
        bt_put16(r + 4, 0);
        sig_send(h, c, SIG_CONN_RSP, ident, r, 8);
        send_config(h, c, ch);
        return;
    }
    case SIG_CONN_RSP: {
        if (n < 8)
            return;
        uint16_t dcid = bt_get16(d), scid = bt_get16(d + 2), res = bt_get16(d + 4);
        ch = l2cap_chan_lcid(c, scid);
        if (!ch || ch->state != CH_WAIT_RSP || ch->ident != ident)
            return;
        if (res == 1) /* pending */
            return;
        if (res != 0 || dcid < 0x0040) {
            bt_log(h, BT_LOG_WARN, "l2cap: PSM %#x refused by the device (result %u)", ch->psm, res);
            chan_free(h, c, ch, true);
            return;
        }
        ch->rcid = dcid;
        ch->state = CH_CONFIG;
        send_config(h, c, ch);
        return;
    }
    case SIG_CONF_REQ: {
        if (n < 4)
            return reject(h, c, ident, 0);
        ch = l2cap_chan_lcid(c, bt_get16(d));
        if (!ch || (ch->state != CH_CONFIG && ch->state != CH_OPEN)) {
            uint8_t r[6];
            bt_put16(r, bt_get16(d));
            bt_put16(r + 2, 0);
            bt_put16(r + 4, 0x0002); /* invalid CID */
            reject(h, c, ident, 2);
            return;
        }
        /* Options: MTU is all we use; unknown non-hint options are refused. */
        uint16_t off = 4;
        bool bad = false;
        while (off + 2 <= n) {
            uint8_t type = d[off], ln = d[off + 1];
            if (off + 2 + ln > n) {
                bad = true;
                break;
            }
            if ((type & 0x7F) == 0x01 && ln == 2)
                ch->rmtu = bt_get16(d + off + 2) < 48 ? 48 : bt_get16(d + off + 2);
            else if ((type & 0x7F) > 0x07 && !(type & 0x80))
                bad = true;
            off = (uint16_t)(off + 2 + ln);
        }
        uint8_t r[6];
        bt_put16(r, ch->rcid);
        bt_put16(r + 2, 0);
        bt_put16(r + 4, bad ? 0x0003 /* unknown options */ : 0);
        sig_send(h, c, SIG_CONF_RSP, ident, r, 6);
        if (!bad) {
            ch->cfg_in = true;
            maybe_open(h, c, ch);
        }
        return;
    }
    case SIG_CONF_RSP: {
        if (n < 6)
            return;
        ch = l2cap_chan_lcid(c, bt_get16(d));
        if (!ch || ch->state != CH_CONFIG)
            return;
        if (bt_get16(d + 4) != 0) {
            bt_log(h, BT_LOG_WARN, "l2cap: PSM %#x configuration refused (%u)", ch->psm, bt_get16(d + 4));
            l2cap_close(h, c, ch);
            return;
        }
        ch->cfg_out = true;
        maybe_open(h, c, ch);
        return;
    }
    case SIG_DISC_REQ: {
        if (n < 4)
            return reject(h, c, ident, 0);
        uint16_t dcid = bt_get16(d), scid = bt_get16(d + 2);
        ch = l2cap_chan_lcid(c, dcid);
        if (!ch || ch->rcid != scid)
            return reject(h, c, ident, 2);
        uint8_t r[4];
        bt_put16(r, dcid);
        bt_put16(r + 2, scid);
        sig_send(h, c, SIG_DISC_RSP, ident, r, 4);
        chan_free(h, c, ch, ch->state != CH_WAIT_DISC);
        return;
    }
    case SIG_DISC_RSP: {
        if (n < 4)
            return;
        ch = l2cap_chan_lcid(c, bt_get16(d + 2));
        if (ch && ch->state == CH_WAIT_DISC)
            chan_free(h, c, ch, false);
        return;
    }
    case SIG_ECHO_REQ:
        sig_send(h, c, SIG_ECHO_RSP, ident, d, n > 32 ? 32 : n);
        return;
    case SIG_INFO_REQ: {
        if (n < 2)
            return reject(h, c, ident, 0);
        uint16_t type = bt_get16(d);
        uint8_t r[12];
        bt_put16(r, type);
        if (type == 2) {          /* extended features: fixed channels */
            bt_put16(r + 2, 0);
            bt_put32(r + 4, 0x00000080);
            sig_send(h, c, SIG_INFO_RSP, ident, r, 8);
        } else if (type == 3) {   /* fixed channels: signalling only */
            bt_put16(r + 2, 0);
            memset(r + 4, 0, 8);
            r[4] = 0x02;
            sig_send(h, c, SIG_INFO_RSP, ident, r, 12);
        } else {
            bt_put16(r + 2, 1);   /* not supported */
            sig_send(h, c, SIG_INFO_RSP, ident, r, 4);
        }
        return;
    }
    case SIG_REJECT:
        if ((ch = chan_ident(c, ident)))
            chan_free(h, c, ch, true);
        return;
    case SIG_ECHO_RSP:
    case SIG_INFO_RSP:
        return;
    default:
        reject(h, c, ident, 0);
    }
}

/* ---- LE signalling and credit-based channels ------------------------------------- */

void l2cap_le_param_update(struct bt_host *h, struct bt_conn *c, const uint8_t *d, size_t n, uint8_t ident)
{
    uint16_t res = 1;
    uint8_t cmd[14];
    if (n >= 8) {
        uint16_t imin = bt_get16(d), imax = bt_get16(d + 2), lat = bt_get16(d + 4), to = bt_get16(d + 6);
        /* Vol 3 Part A 4.20 / Vol 4 Part E 7.8.18 ranges */
        if (imin >= 6 && imax <= 3200 && imin <= imax && lat <= 499 && to >= 10 && to <= 3200 &&
            (uint32_t)to * 4 > (uint32_t)(1 + lat) * imax) {
            res = 0;
            bt_put16(cmd, c->handle);
            bt_put16(cmd + 2, imin);
            bt_put16(cmd + 4, imax);
            bt_put16(cmd + 6, lat);
            bt_put16(cmd + 8, to);
            bt_put16(cmd + 10, 0);
            bt_put16(cmd + 12, 0);
        }
    }
    uint8_t r[2];
    bt_put16(r, res);
    sig_send(h, c, SIG_PARAM_RSP, ident, r, 2);
    if (!res)
        hci_cmd(h, 0x2013, cmd, 14);
}

struct bt_chan *l2cap_le_coc_connect(struct bt_host *h, struct bt_conn *c, uint16_t psm)
{
    if (!c->le)
        return NULL;
    struct bt_chan *ch = chan_new(c, psm);
    if (!ch)
        return NULL;
    ch->le_coc = true;
    ch->state = CH_WAIT_RSP;
    ch->lmtu = sizeof ch->sdu;
    ch->lmps = LE_COC_MPS;
    ch->rx_credits = LE_COC_CREDITS;
    ch->ident = next_ident(c);
    uint8_t d[10];
    bt_put16(d, psm);
    bt_put16(d + 2, ch->lcid);
    bt_put16(d + 4, ch->lmtu);
    bt_put16(d + 6, ch->lmps);
    bt_put16(d + 8, ch->rx_credits);
    sig_send(h, c, SIG_LE_CONN_REQ, ch->ident, d, 10);
    return ch;
}

static void coc_flush(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch)
{
    while (ch->tx_off < ch->tx_len && ch->tx_credits) {
        uint16_t n = (uint16_t)(ch->tx_len - ch->tx_off);
        if (n > ch->rmps)
            n = ch->rmps;
        hci_acl_send(h, c, ch->rcid, ch->tx + ch->tx_off, n);
        ch->tx_off = (uint16_t)(ch->tx_off + n);
        ch->tx_credits--;
    }
    if (ch->tx_off >= ch->tx_len && ch->tx_len) {
        ch->tx_len = ch->tx_off = 0;
        ch->sent_sdus++;
    }
}

int l2cap_le_coc_send(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch, const uint8_t *sdu, size_t n)
{
    if (!ch || !ch->le_coc || ch->state != CH_OPEN)
        return -1;
    if (ch->tx_len || n > ch->rmtu || n + 2 > sizeof ch->tx)
        return -2; /* busy or too large */
    bt_put16(ch->tx, (uint16_t)n);
    memcpy(ch->tx + 2, sdu, n);
    ch->tx_len = (uint16_t)(n + 2);
    ch->tx_off = 0;
    coc_flush(h, c, ch);
    return 0;
}

static void coc_data(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch, const uint8_t *d, size_t n)
{
    if (!ch->rx_credits) { /* the peer ignored flow control: close (Vol 3 Part A 10.1) */
        bt_log(h, BT_LOG_WARN, "l2cap: credit-based channel %#x: K-frame without credits; closing", ch->lcid);
        l2cap_close(h, c, ch);
        return;
    }
    ch->rx_credits--;
    if (n > ch->lmps) {
        l2cap_close(h, c, ch);
        return;
    }
    if (!ch->sdu_need) {
        if (n < 2)
            return;
        uint16_t need = bt_get16(d);
        if (need > ch->lmtu || need == 0) {
            l2cap_close(h, c, ch);
            return;
        }
        ch->sdu_need = need;
        ch->sdu_len = 0;
        d += 2;
        n -= 2;
    }
    if (ch->sdu_len + n > ch->sdu_need) {
        l2cap_close(h, c, ch);
        return;
    }
    memcpy(ch->sdu + ch->sdu_len, d, n);
    ch->sdu_len = (uint16_t)(ch->sdu_len + n);
    if (ch->rx_credits <= LE_COC_CREDITS / 2) {
        uint8_t r[4];
        bt_put16(r, ch->lcid);
        bt_put16(r + 2, LE_COC_CREDITS / 2);
        ch->rx_credits = (uint16_t)(ch->rx_credits + LE_COC_CREDITS / 2);
        sig_send(h, c, SIG_CREDITS, next_ident(c), r, 4);
    }
    if (ch->sdu_len == ch->sdu_need) {
        ch->recv_sdus++;
        uint16_t len = ch->sdu_len;
        ch->sdu_need = ch->sdu_len = 0;
        host_chan_data(h, c, ch, ch->sdu, len);
    }
}

static void le_signal(struct bt_host *h, struct bt_conn *c, uint8_t code, uint8_t ident, const uint8_t *d, uint16_t n)
{
    struct bt_chan *ch;
    switch (code) {
    case SIG_PARAM_REQ:
        l2cap_le_param_update(h, c, d, n, ident);
        return;
    case SIG_LE_CONN_REQ: {
        if (n < 10)
            return reject(h, c, ident, 0);
        uint8_t r[10] = { 0 };
        bt_put16(r + 8, 0x0002); /* we offer no LE PSMs */
        sig_send(h, c, SIG_LE_CONN_RSP, ident, r, 10);
        return;
    }
    case SIG_LE_CONN_RSP: {
        if (n < 10)
            return;
        ch = chan_ident(c, ident);
        if (!ch || !ch->le_coc)
            return;
        uint16_t dcid = bt_get16(d), mtu = bt_get16(d + 2), mps = bt_get16(d + 4), cr = bt_get16(d + 6),
                 res = bt_get16(d + 8);
        if (res || dcid < 0x0040 || dcid > 0x007F || mtu < 23 || mps < 23 || mps > 65533) {
            bt_log(h, BT_LOG_WARN, "l2cap: LE credit-based PSM %#x refused (result %u)", ch->psm, res);
            chan_free(h, c, ch, true);
            return;
        }
        ch->rcid = dcid;
        ch->rmtu = mtu;
        ch->rmps = mps > 1024 ? 1024 : mps;
        ch->tx_credits = cr;
        ch->state = CH_OPEN;
        bt_log(h, BT_LOG_INFO, "l2cap: LE credit-based channel PSM %#x open (MTU %u, MPS %u, %u credits)", ch->psm,
               mtu, mps, cr);
        host_chan_open(h, c, ch);
        return;
    }
    case SIG_CREDITS: {
        if (n < 4)
            return;
        ch = NULL;
        for (int i = 0; i < BT_MAX_CHAN; i++)
            if (c->chans[i].used && c->chans[i].le_coc && c->chans[i].rcid == bt_get16(d))
                ch = &c->chans[i];
        if (!ch)
            return;
        uint32_t t = (uint32_t)ch->tx_credits + bt_get16(d + 2);
        if (t > 65535) { /* credit overflow: disconnect the channel */
            l2cap_close(h, c, ch);
            return;
        }
        ch->tx_credits = (uint16_t)t;
        coc_flush(h, c, ch);
        return;
    }
    case SIG_DISC_REQ:
    case SIG_DISC_RSP:
        br_signal(h, c, code, ident, d, n); /* same format */
        return;
    case SIG_REJECT:
        if ((ch = chan_ident(c, ident)))
            chan_free(h, c, ch, true);
        return;
    case SIG_PARAM_RSP:
        return;
    default:
        reject(h, c, ident, 0);
    }
}

void l2cap_send(struct bt_host *h, struct bt_conn *c, uint16_t cid, const uint8_t *p, size_t n)
{
    hci_acl_send(h, c, cid, p, n);
}

void l2cap_frame(struct bt_host *h, struct bt_conn *c, const uint8_t *d, size_t n)
{
    if (n < 4)
        return;
    uint16_t len = bt_get16(d), cid = bt_get16(d + 2);
    if ((size_t)len + 4 != n)
        return;
    const uint8_t *p = d + 4;
    if (c->le) {
        if (cid == 0x0004)
            att_pdu(h, c, p, len);
        else if (cid == 0x0006)
            smp_pdu(h, c, p, len);
        else if (cid == 0x0005) {
            if (len >= 4 && bt_get16(p + 2) + 4u <= len) /* one command per LE signalling frame */
                le_signal(h, c, p[0], p[1], p + 4, bt_get16(p + 2));
        } else {
            struct bt_chan *ch = l2cap_chan_lcid(c, cid);
            if (ch && ch->le_coc && ch->state == CH_OPEN)
                coc_data(h, c, ch, p, len);
        }
        return;
    }
    if (cid == 0x0001) {
        size_t off = 0;
        while (off + 4 <= len) {
            uint16_t ln = bt_get16(p + off + 2);
            if (off + 4 + ln > len) {
                reject(h, c, p[off + 1], 0);
                break;
            }
            if (p[off + 1] == 0) /* identifier 0 is invalid */
                break;
            br_signal(h, c, p[off], p[off + 1], p + off + 4, ln);
            off += 4 + (size_t)ln;
        }
        return;
    }
    struct bt_chan *ch = l2cap_chan_lcid(c, cid);
    if (ch && ch->state == CH_OPEN && !ch->le_coc)
        host_chan_data(h, c, ch, p, len > ch->lmtu ? ch->lmtu : len);
}
