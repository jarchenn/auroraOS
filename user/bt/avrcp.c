/* AVRCP over AVCTP (2.2): AVCTP 1.4 framing on L2CAP PSM 0x17 and the
 * part of AVRCP 1.6 a source needs.
 *
 *  - Controller (category 2, "monitor/amplifier"): we register for the
 *    sink's EVENT_VOLUME_CHANGED and send SetAbsoluteVolume when the system
 *    volume changes. The device's own volume buttons change its volume; it
 *    tells us with a CHANGED notification and the system volume follows
 *    (BT_AUDIO_VOLUME). A sink that rejects the registration has no
 *    absolute volume: the mixer then scales the PCM itself (D-2.2-5).
 *  - Target (category 1): the sink's buttons arrive as PASS THROUGH
 *    commands (play, pause, stop, next, previous, volume up/down, mute);
 *    we accept them and report presses (BT_AUDIO_KEY). UNIT INFO and
 *    SUBUNIT INFO are answered; GetCapabilities lists the company id and no
 *    events (we notify nothing); everything else is NOT IMPLEMENTED.
 *
 * Every length is checked; a fragmented AVCTP packet is ignored (AVRCP
 * control PDUs we handle fit one packet); a command with a PID that is not
 * A/V remote control is answered with IPID set (AVCTP 1.4, 6.1.1). */
#include "host.h"

#define PID_AVRCP 0x110E
#define CT_CONTROL 0x0
#define CT_STATUS 0x1
#define CT_NOTIFY 0x3
#define RSP_NOT_IMPL 0x8
#define RSP_ACCEPTED 0x9
#define RSP_REJECTED 0xA
#define RSP_STABLE 0xC
#define RSP_CHANGED 0xD
#define RSP_INTERIM 0xF
#define SUBUNIT_PANEL 0x48 /* type 9 (panel) << 3 | id 0 */
#define OP_VENDOR 0x00
#define OP_UNIT_INFO 0x30
#define OP_SUBUNIT_INFO 0x31
#define OP_PASS_THROUGH 0x7C
#define PDU_GET_CAPS 0x10
#define PDU_REGISTER 0x31
#define PDU_SET_ABS_VOL 0x50
#define EVENT_VOLUME_CHANGED 0x0D

static void send_frame(struct bt_host *h, struct bt_conn *c, uint8_t label, bool response, bool ipid,
                       const uint8_t *av, size_t n)
{
    struct bt_chan *ch = l2cap_chan_lcid(c, c->avrcp.lcid);
    if (!ch || ch->state != 3 || n > 64)
        return;
    uint8_t b[3 + 64];
    b[0] = (uint8_t)(label << 4 | 0 << 2 | (response ? 2 : 0) | (ipid ? 1 : 0));
    b[1] = PID_AVRCP >> 8;
    b[2] = PID_AVRCP & 0xFF;
    memcpy(b + 3, av, n);
    l2cap_send(h, c, ch->rcid, b, 3 + n);
}

/* A vendor-dependent (AVRCP specific) command from us: returns its label. */
static uint8_t vendor_cmd(struct bt_host *h, struct bt_conn *c, uint8_t ctype, uint8_t pdu, const uint8_t *p,
                          uint16_t n)
{
    uint8_t av[10 + 16] = { ctype, SUBUNIT_PANEL, OP_VENDOR, 0x00, 0x19, 0x58, pdu, 0 };
    av[8] = (uint8_t)(n >> 8);
    av[9] = (uint8_t)n;
    memcpy(av + 10, p, n);
    uint8_t label = c->avrcp.label;
    c->avrcp.label = (uint8_t)((label + 1) & 0x0F);
    send_frame(h, c, label, false, false, av, 10u + n);
    return label;
}

static void register_volume(struct bt_host *h, struct bt_conn *c)
{
    uint8_t p[5] = { EVENT_VOLUME_CHANGED, 0, 0, 0, 0 };
    c->avrcp.reg_label = vendor_cmd(h, c, CT_NOTIFY, PDU_REGISTER, p, 5);
}

static void send_volume(struct bt_host *h, struct bt_conn *c, int v127)
{
    uint8_t p[1] = { (uint8_t)(v127 & 0x7F) };
    c->avrcp.set_label = vendor_cmd(h, c, CT_CONTROL, PDU_SET_ABS_VOL, p, 1);
    c->avrcp.set_pending = true;
    c->avrcp.want_vol = -1;
}

void avrcp_connect(struct bt_host *h, struct bt_conn *c)
{
    if (c->avrcp.lcid)
        return;
    struct bt_chan *ch = l2cap_connect(h, c, PSM_AVCTP);
    if (ch)
        c->avrcp.lcid = ch->lcid;
}

void avrcp_chan_open(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch)
{
    if (c->avrcp.lcid && c->avrcp.lcid != ch->lcid) {
        l2cap_close(h, c, ch); /* one control channel per link */
        return;
    }
    struct bt_avrcp *r = &c->avrcp;
    int16_t want = r->want_vol;
    memset(r, 0, sizeof *r);
    r->lcid = ch->lcid;
    r->dev_vol = -1;
    r->want_vol = want;
    register_volume(h, c);
}

void avrcp_chan_closed(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch)
{
    (void)h;
    if (ch->lcid != c->avrcp.lcid)
        return;
    bool had = c->avrcp.abs_vol;
    c->avrcp.lcid = 0;
    c->avrcp.abs_vol = false;
    c->avrcp.answered = false;
    if (had)
        host_audio_event(h, c, BT_AUDIO_ABSVOL, 0);
}

int avrcp_set_volume(struct bt_host *h, struct bt_conn *c, int vol100)
{
    struct bt_avrcp *r = &c->avrcp;
    if (vol100 < 0)
        vol100 = 0;
    if (vol100 > 100)
        vol100 = 100;
    int v = vol_to_avrcp(vol100);
    if (!r->lcid || !r->abs_vol) {
        r->want_vol = (int16_t)v; /* sent once absolute volume is known to work */
        return -1;
    }
    if (r->dev_vol == v && !r->set_pending)
        return 0;
    if (r->set_pending) {
        r->want_vol = (int16_t)v;
        return 0;
    }
    send_volume(h, c, v);
    return 0;
}

/* ---- responses to our commands -------------------------------------------------------- */

static void vendor_response(struct bt_host *h, struct bt_conn *c, uint8_t label, uint8_t ctype, uint8_t pdu,
                            const uint8_t *p, uint16_t n)
{
    struct bt_avrcp *r = &c->avrcp;
    if (pdu == PDU_REGISTER && label == r->reg_label) {
        if (ctype == RSP_INTERIM || ctype == RSP_CHANGED) {
            if (n < 2 || p[0] != EVENT_VOLUME_CHANGED)
                return;
            int v = p[1] & 0x7F;
            bool first = !r->abs_vol;
            r->abs_vol = r->answered = true;
            if (first)
                host_audio_event(h, c, BT_AUDIO_ABSVOL, 1);
            if (ctype == RSP_CHANGED) {
                r->dev_vol = (int16_t)v;
                r->volume_changes++;
                host_audio_event(h, c, BT_AUDIO_VOLUME, avrcp_to_vol(v));
                register_volume(h, c); /* notifications are one-shot: register again */
            } else {
                r->dev_vol = (int16_t)v;
                if (r->want_vol >= 0 && r->want_vol != r->dev_vol && !r->set_pending)
                    send_volume(h, c, r->want_vol);
            }
        } else if (ctype == RSP_REJECTED || ctype == RSP_NOT_IMPL) {
            bool had = r->abs_vol;
            r->abs_vol = false;
            r->answered = true;
            bt_log(h, BT_LOG_INFO, "avrcp: the device has no absolute volume; the system scales the audio");
            host_audio_event(h, c, BT_AUDIO_ABSVOL, 0);
            (void)had;
        }
        return;
    }
    if (pdu == PDU_SET_ABS_VOL && label == r->set_label && r->set_pending) {
        r->set_pending = false;
        if (ctype == RSP_ACCEPTED && n >= 1)
            r->dev_vol = (int16_t)(p[0] & 0x7F);
        if (r->want_vol >= 0 && r->want_vol != r->dev_vol)
            send_volume(h, c, r->want_vol);
        else
            r->want_vol = -1;
    }
}

/* ---- commands from the device ------------------------------------------------------------ */

static void vendor_command(struct bt_host *h, struct bt_conn *c, uint8_t label, const uint8_t *av, size_t n)
{
    /* av: ctype, subunit, opcode, company id (3), pdu, packet type, length (2), params */
    uint8_t pdu = av[6];
    uint16_t plen = (uint16_t)(av[8] << 8 | av[9]);
    if (n < 10u + plen) {
        uint8_t rsp[10 + 1] = { RSP_REJECTED, SUBUNIT_PANEL, OP_VENDOR, 0x00, 0x19, 0x58, pdu, 0, 0, 1, 0x01 };
        send_frame(h, c, label, true, false, rsp, sizeof rsp); /* invalid parameter */
        return;
    }
    if (pdu == PDU_GET_CAPS && plen >= 1) {
        uint8_t rsp[10 + 5] = { RSP_STABLE, SUBUNIT_PANEL, OP_VENDOR, 0x00, 0x19, 0x58, pdu, 0, 0, 0 };
        size_t k = 10;
        rsp[k++] = av[10];
        if (av[10] == 0x02) { /* company ids: the Bluetooth SIG's */
            rsp[k++] = 1;
            rsp[k++] = 0x00;
            rsp[k++] = 0x19;
            rsp[k++] = 0x58;
        } else {
            rsp[k++] = 0; /* events supported: none */
        }
        rsp[9] = (uint8_t)(k - 10);
        send_frame(h, c, label, true, false, rsp, k);
        return;
    }
    uint8_t rsp[10 + 1] = { av[0] == CT_NOTIFY || av[0] == CT_STATUS || av[0] == CT_CONTROL ? RSP_REJECTED
                                                                                             : RSP_NOT_IMPL,
                            SUBUNIT_PANEL, OP_VENDOR, 0x00, 0x19, 0x58, pdu, 0, 0, 1, 0x00 /* invalid command */ };
    send_frame(h, c, label, true, false, rsp, sizeof rsp);
}

void avrcp_data(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch, const uint8_t *d, size_t n)
{
    (void)ch;
    if (n < 3)
        return;
    uint8_t label = d[0] >> 4, type = (d[0] >> 2) & 3;
    bool response = (d[0] >> 1) & 1, ipid = d[0] & 1;
    uint16_t pid = (uint16_t)(d[1] << 8 | d[2]);
    if (type != 0)
        return; /* fragmented AVCTP: not used by the PDUs we handle */
    if (pid != PID_AVRCP) {
        if (!response)
            send_frame(h, c, label, true, true, NULL, 0);
        return;
    }
    if (ipid)
        return;
    const uint8_t *av = d + 3;
    size_t an = n - 3;
    if (an < 3)
        return;
    uint8_t ctype = av[0] & 0x0F, opcode = av[2];
    if (response) {
        if (opcode == OP_VENDOR && an >= 10) {
            uint16_t plen = (uint16_t)(av[8] << 8 | av[9]);
            if (an < 10u + plen || av[3] != 0x00 || av[4] != 0x19 || av[5] != 0x58)
                return;
            vendor_response(h, c, label, ctype, av[6], av + 10, plen);
        }
        return;
    }
    switch (opcode) {
    case OP_PASS_THROUGH: {
        if (an < 5)
            return;
        uint8_t rsp[8];
        size_t k = an < sizeof rsp ? an : sizeof rsp;
        memcpy(rsp, av, k);
        uint8_t op = av[3] & 0x7F;
        bool released = av[3] & 0x80;
        static const uint8_t known[] = { 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x4B, 0x4C };
        bool ok = false;
        for (size_t i = 0; i < sizeof known; i++)
            ok |= known[i] == op;
        rsp[0] = ok ? RSP_ACCEPTED : RSP_NOT_IMPL;
        send_frame(h, c, label, true, false, rsp, k);
        if (ok && !released) {
            c->avrcp.keys++;
            host_audio_event(h, c, BT_AUDIO_KEY, op);
        }
        return;
    }
    case OP_UNIT_INFO:
    case OP_SUBUNIT_INFO: {
        uint8_t rsp[8] = { RSP_STABLE, 0xFF, opcode, 0x07, SUBUNIT_PANEL, 0xFF, 0xFF, 0xFF };
        if (opcode == OP_UNIT_INFO) {
            rsp[3] = 0x07;
            rsp[4] = SUBUNIT_PANEL;
            rsp[5] = 0x00; /* company id: none */
            rsp[6] = 0x19;
            rsp[7] = 0x58;
        }
        send_frame(h, c, label, true, false, rsp, sizeof rsp);
        return;
    }
    case OP_VENDOR:
        if (an >= 10 && av[3] == 0x00 && av[4] == 0x19 && av[5] == 0x58) {
            vendor_command(h, c, label, av, an);
            return;
        }
        /* fall through */
    default: {
        uint8_t rsp[3] = { RSP_NOT_IMPL, av[1], opcode };
        send_frame(h, c, label, true, false, rsp, 3);
        return;
    }
    }
}
