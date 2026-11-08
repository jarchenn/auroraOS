/* 2.1: fuzz targets for every Bluetooth parser of over-the-air (or
 * controller) data, in the real host stack (user/bt) on the fake controller
 * of the host tests (tests/host/bt_fixture.h). One file, nine targets,
 * selected by BT_TARGET:
 *   1 bthci   - transport records: events and ACL, any split, any order
 *   2 btl2cap - L2CAP frames on an LE and a BR/EDR link (signalling, CoC, data)
 *   3 btatt   - ATT PDUs during HID-over-GATT discovery and afterwards
 *   4 btsmp   - SMP PDUs at every stage of an LE pairing we started
 *   5 btsdp   - SDP responses (data elements, continuation) and the HID record walk
 *   6 bthid   - HID report descriptors and reports through hidmap (0.8e parser)
 *   7 btavdtp  - (2.2) AVDTP signalling in both roles, capability parsing, the media path
 *   8 btavrcp  - (2.2) AVCTP/AVRCP commands and responses, absolute volume
 *   9 btsdpsrv - (2.2) SDP server requests and the A2DP/AVRCP record walk
 * Each input starts from a fresh, powered-on host (no state leaks between
 * runs). */
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include "bt_fixture.h"

static struct fx F;

static struct bt_conn *le_link(void)
{
    bt_addr_t a = { { 1, 0x44, 0x33, 0x22, 0x11, 0xC4 } };
    struct bt_bond b;
    memset(&b, 0, sizeof b);
    b.valid = true;
    b.addr = a;
    b.addr_type = 1;
    bt_host_set_bonds(&F.h, &b, 1);
    fx_le_connect(&F, 0x40, &a, 1);
    fx_answer_all(&F, &fx_cmd_from);
    uint8_t enc[6] = { 0x08, 4, 0, 0x40, 0x00, 1 };
    fx_event(&F, enc, 6);
    return host_conn(&F.h, 0x40);
}

static struct bt_conn *br_link(void)
{
    bt_addr_t a = { { 0x33, 0x22, 0x11, 0x20, 0x1F, 0x00 } };
    struct bt_bond b[2];
    memset(b, 0, sizeof b);
    b[0].valid = true;
    b[0].addr.b[5] = 0xC4;
    b[1].valid = b[1].br = true;
    b[1].addr = a;
    memset(b[1].linkkey, 0x5A, 16);
    bt_host_set_bonds(&F.h, b, 2);
    uint8_t req[12] = { 0x04, 10 };
    memcpy(req + 2, a.b, 6);
    req[11] = 1;
    fx_event(&F, req, 12);
    fx_answer_all(&F, &fx_cmd_from);
    uint8_t cc[13] = { 0x03, 11, 0, 0x41, 0x00 };
    memcpy(cc + 5, a.b, 6);
    cc[11] = 1;
    fx_event(&F, cc, 13);
    uint8_t enc[6] = { 0x08, 4, 0, 0x41, 0x00, 1 };
    fx_event(&F, enc, 6);
    return host_conn(&F.h, 0x41);
}

/* 2.2: a bonded classic audio device on an encrypted link */
static struct bt_conn *audio_link(void)
{
    bt_addr_t a = { { 0x01, 0xBB, 0xAA, 0x20, 0x1F, 0x00 } };
    struct bt_bond b;
    memset(&b, 0, sizeof b);
    b.valid = b.br = true;
    b.addr = a;
    b.addr_type = BT_ADDR_BREDR;
    b.kind = BT_KIND_AUDIO;
    memset(b.linkkey, 0x33, 16);
    bt_host_set_bonds(&F.h, &b, 1);
    F.h.autoc[0].want = false;
    uint8_t req[12] = { 0x04, 10 };
    memcpy(req + 2, a.b, 6);
    req[9] = 0x04;
    req[11] = 1;
    fx_event(&F, req, 12);
    fx_answer_all(&F, &fx_cmd_from);
    uint8_t cc[13] = { 0x03, 11, 0, 0x42, 0x00 };
    memcpy(cc + 5, a.b, 6);
    cc[11] = 1;
    fx_event(&F, cc, 13);
    fx_answer_all(&F, &fx_cmd_from);
    uint8_t ac[5] = { 0x06, 3, 0, 0x42, 0 };
    fx_event(&F, ac, 5);
    fx_answer_all(&F, &fx_cmd_from);
    uint8_t enc[6] = { 0x08, 4, 0, 0x42, 0x00, 1 };
    fx_event(&F, enc, 6);
    return host_conn(&F.h, 0x42);
}

/* An open L2CAP channel made by hand (the fuzzers skip the signalling). */
static struct bt_chan *fake_chan(struct bt_conn *c, int slot, uint16_t psm, uint16_t cid, uint16_t mtu)
{
    struct bt_chan *ch = &c->chans[slot];
    memset(ch, 0, sizeof *ch);
    ch->used = true;
    ch->psm = psm;
    ch->lcid = ch->rcid = cid;
    ch->rmtu = ch->lmtu = mtu;
    ch->state = 3;
    return ch;
}

static void drain(void)
{
    uint8_t out[1100];
    uint16_t cid;
    while (fx_l2cap_out(&F, &cid, out, sizeof out) >= 0)
        ;
    fx_answer_all(&F, &fx_cmd_from);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    fx_init(&F, 0x0a12, 0x0001);
    F.quiet = true;
    fx_power_on(&F);
#if BT_TARGET == 1
    struct bt_conn *c = le_link();
    (void)c;
    bt_host_discover(&F.h, true);
    size_t off = 0;
    while (off < size) { /* [kind|len] then len bytes */
        uint8_t k = data[off++];
        size_t n = k & 0x3F;
        if (n > size - off)
            n = size - off;
        bt_host_usb_in(&F.h, (k & 0x80) ? BT_REC_ACL : BT_REC_EVENT, data + off, n);
        off += n;
        if (k & 0x40)
            drain();
        F.now += 7;
        bt_host_tick(&F.h);
    }
#elif BT_TARGET == 2 || BT_TARGET == 3 || BT_TARGET == 4
    struct bt_conn *le = le_link();
#if BT_TARGET == 2
    br_link();
#endif
    drain();
#if BT_TARGET == 3
    if (le)
        gatt_start(&F.h, le);
#elif BT_TARGET == 4
    if (le) {
        le->reason = 1;
        smp_start(&F.h, le);
    }
#endif
    drain();
    size_t off = 0;
    while (off + 3 <= size) { /* [cid selector][len16] then the PDU */
        uint8_t sel = data[off];
        size_t n = (size_t)(data[off + 1] | data[off + 2] << 8) % 600;
        off += 3;
        if (n > size - off)
            n = size - off;
#if BT_TARGET == 2
        static const uint16_t cids[] = { 4, 5, 6, 0x40, 0x41, 1, 0x40, 0x41 };
        uint16_t cid = cids[sel & 7];
        fx_l2cap_in(&F, (sel & 8) ? 0x41 : 0x40, cid, data + off, n);
#elif BT_TARGET == 3
        fx_l2cap_in(&F, 0x40, 4, data + off, n);
#else
        if (sel & 1) { /* an Encryption Change at a random moment */
            uint8_t enc[6] = { 0x08, 4, (uint8_t)(sel >> 7), 0x40, 0x00, 1 };
            fx_event(&F, enc, 6);
        }
        fx_l2cap_in(&F, 0x40, 6, data + off, n);
#endif
        off += n;
        drain();
        F.now += 100;
        bt_host_tick(&F.h);
    }
    (void)le;
#elif BT_TARGET == 5
    uint8_t out[512];
    uint16_t pc, pi;
    (void)sdp_find_hid_descriptor(data, size, out, sizeof out, &pc, &pi);
    struct bt_conn *c = br_link();
    if (c) {
        struct bt_chan *ch = &c->chans[0];
        memset(ch, 0, sizeof *ch);
        ch->used = true;
        ch->psm = 1;
        ch->lcid = ch->rcid = 0x40;
        ch->state = 3;
        c->reason = 1;
        c->br_step = 3;
        sdp_start(&F.h, c, ch);
        size_t off = 0;
        while (off < size && c->used && ch->used) {
            size_t n = data[off++] % 128;
            if (n > size - off)
                n = size - off;
            uint8_t pdu[140];
            memcpy(pdu, data + off, n);
            if (n >= 3) { /* keep the transaction id right half of the time */
                if (pdu[0] & 1) {
                    pdu[1] = (uint8_t)(c->sdp_tid >> 8);
                    pdu[2] = (uint8_t)c->sdp_tid;
                }
            }
            sdp_data(&F.h, c, ch, pdu, n);
            off += n;
            drain();
        }
    }
#elif BT_TARGET == 6
    if (size < 1)
        return 0;
    size_t dlen = size - 1, rl = dlen ? data[0] % (dlen + 1) : 0;
    dlen -= rl;
    struct bt_hid *hd = malloc(sizeof *hd);
    memset(hd, 0, sizeof *hd);
    if (dlen <= BT_RMAP_MAX && hidmap_init(hd, data + 1, dlen) == 0) {
        struct aurora_input_event ev[24];
        const uint8_t *r = data + 1 + dlen;
        for (size_t off = 0; off < rl;) {
            size_t n = r[off] % 24;
            off++;
            if (n > rl - off)
                n = rl - off;
            uint8_t *rep = malloc(n ? n : 1);
            memcpy(rep, r + off, n);
            (void)hidmap_report(hd, n ? rep[0] : 0, rep, n, ev, 24);
            free(rep);
            off += n;
        }
        (void)hidmap_release_all(hd, ev, 24);
    }
    free(hd);
#elif BT_TARGET == 7
    /* AVDTP signalling (both roles), the capability parsers, the media path */
    uint8_t ie[4];
    struct sbc_cfg cfg;
    if (a2dp_find_sbc(data, size, ie) == 0)
        (void)a2dp_choose(ie, &cfg, ie);
    struct bt_conn *c = audio_link();
    if (c) {
        c->audio = true;
        drain();
        struct bt_chan *sig = fake_chan(c, 0, PSM_AVDTP, 0x50, 672);
        a2dp_chan_open(&F.h, c, sig); /* the sink opened signalling */
        size_t off = 0;
        while (off + 2 <= size && c->used) { /* [selector][len] then the signalling packet */
            uint8_t sel = data[off], n = data[off + 1] % 64;
            off += 2;
            if (n > size - off)
                n = (uint8_t)(size - off);
            uint8_t pdu[64];
            memcpy(pdu, data + off, n);
            off += n;
            if ((sel & 3) == 1)
                a2dp_connect(&F.h, c); /* we take the lead (DISCOVER) */
            if ((sel & 4) && n && c->a2dp.wait_sig) { /* answer what we are waiting for */
                pdu[0] = (uint8_t)(c->a2dp.wait_label << 4 | (pdu[0] & 0x0F));
                if (n >= 2)
                    pdu[1] = c->a2dp.wait_sig;
            }
            if ((sel & 8) && !c->a2dp.media_lcid && !l2cap_chan_lcid(c, 0x51) && c->a2dp.sig_lcid)
                a2dp_chan_open(&F.h, c, fake_chan(c, 1, PSM_AVDTP, 0x51, (uint16_t)(100 + sel * 3)));
            if (sel & 0x10)
                bt_host_audio_start(&F.h);
            if (sel & 0x20)
                bt_host_audio_suspend(&F.h);
            if (sel & 0x40) {
                static uint8_t frames[15 * 119];
                int fpp = bt_host_audio_frames_per_packet(&F.h);
                (void)bt_host_audio_send(&F.h, frames, fpp ? fpp : 1, 119, 128);
            }
            if (c->a2dp.sig_lcid)
                a2dp_sig(&F.h, c, pdu, n);
            drain();
            F.now += (sel & 0x80) ? 3000 : 50;
            bt_host_tick(&F.h);
        }
    }
#elif BT_TARGET == 8
    /* AVRCP: commands and responses from the device, our volume changes */
    struct bt_conn *c = audio_link();
    if (c) {
        c->audio = true;
        drain();
        struct bt_chan *ch = fake_chan(c, 0, PSM_AVCTP, 0x52, 672);
        avrcp_chan_open(&F.h, c, ch);
        size_t off = 0;
        while (off + 2 <= size && c->used) {
            uint8_t sel = data[off], n = data[off + 1] % 64;
            off += 2;
            if (n > size - off)
                n = (uint8_t)(size - off);
            uint8_t pdu[64];
            memcpy(pdu, data + off, n);
            off += n;
            if ((sel & 1) && n) /* a response to our registration or volume command */
                pdu[0] = (uint8_t)(((sel & 2) ? c->avrcp.set_label : c->avrcp.reg_label) << 4 | (pdu[0] & 0x0F));
            if (sel & 4)
                (void)avrcp_set_volume(&F.h, c, sel >> 1);
            avrcp_data(&F.h, c, ch, pdu, n);
            drain();
            F.now += 20;
        }
    }
#elif BT_TARGET == 9
    /* the SDP server's request parser and the sink-record walker */
    uint8_t out[700];
    uint16_t max = size >= 2 ? (uint16_t)(data[0] | data[1] << 8) : 48;
    (void)sdp_server_respond(data, size, max, out, sizeof out);
    struct bt_sdp_audio info;
    (void)sdp_audio_info(data, size, &info);
#endif
    return 0;
}
