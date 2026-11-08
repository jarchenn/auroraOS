/* 2.1: the Bluetooth host stack's layers against synthesized traffic:
 * HCI transport reassembly and flow control, the initialisation sequence,
 * advertising reports, L2CAP signalling (BR/EDR connection-oriented
 * channels, LE credit-based channels, malformed commands), SDP data
 * elements, HID report mapping, bond records, the MediaTek firmware
 * download sequence. */
#include "harness.h"
#include "bt_fixture.h"

const char *t_suite = "bthost";

static struct fx F;

TEST(event_reassembly_and_resync)
{
    fx_init(&F, 0x0a12, 0x0001);
    fx_power_on(&F);
    CHECK_EQ(F.h.state, BT_ON);
    CHECK_EQ(F.max_outstanding, 1);     /* never more than the one credit the controller gave */
    CHECK_EQ(F.h.le_mtu, 27);
    CHECK_EQ(F.h.le_total, 8);
    CHECK_EQ(F.h.acl_mtu, 1021);
    CHECK(fx_noted(&F, "state on 00:1A:7D:DA:71:13"));
    /* an event split into 1-byte records still parses */
    uint64_t before = F.h.events;
    uint8_t cc[] = { 0x0E, 0x04, 0x01, 0x00, 0x00, 0x00 }; /* NOP command complete */
    for (size_t i = 0; i < sizeof cc; i++)
        bt_host_usb_in(&F.h, BT_REC_EVENT, cc + i, 1);
    CHECK_EQ(F.h.events, before + 1);
    /* two events in one record */
    uint8_t two[12];
    memcpy(two, cc, 6);
    memcpy(two + 6, cc, 6);
    bt_host_usb_in(&F.h, BT_REC_EVENT, two, 12);
    CHECK_EQ(F.h.events, before + 3);
    /* an ACL header announcing an impossible length is dropped, and the stream resynchronises */
    uint64_t bad = F.h.bad_packets;
    uint8_t junk[4] = { 0x40, 0x20, 0xFF, 0xFF };
    bt_host_usb_in(&F.h, BT_REC_ACL, junk, 4);
    CHECK_EQ(F.h.bad_packets, bad + 1);
    CHECK_EQ(F.h.acllen, 0);
}

TEST(command_queue_respects_credits)
{
    fx_init(&F, 0x0a12, 0x0001);
    fx_power_on(&F);
    int n0 = F.ncmd;
    uint8_t p[2] = { 1, 0 };
    hci_cmd(&F.h, 0x200C, p, 2);
    hci_cmd(&F.h, 0x200C, p, 2);
    hci_cmd(&F.h, 0x200C, p, 2);
    CHECK_EQ(F.ncmd - n0, 1);           /* one in flight, two queued */
    fx_complete(&F, 0x200C, (const uint8_t *)"\0", 1);
    CHECK_EQ(F.ncmd - n0, 2);
    /* a Command Status with 0 credits stops the queue until the next event with credits */
    uint8_t cs0[6] = { 0x0F, 4, 0, 0, 0x0C, 0x20 };
    if (F.outstanding)
        F.outstanding--;
    fx_event(&F, cs0, 6);
    CHECK_EQ(F.ncmd - n0, 2);
    uint8_t nop[6] = { 0x0E, 4, 1, 0, 0, 0 };
    fx_event(&F, nop, 6);
    CHECK_EQ(F.ncmd - n0, 3);
    /* no answer at all: after the timeout the stack resets the port */
    F.now += 5000;
    bt_host_tick(&F.h);
    CHECK_EQ(F.resets, 1);
    CHECK_EQ(F.h.cmd_timeouts, 1);
}

static void adv(struct fx *f, const bt_addr_t *a, const uint8_t *ad, uint8_t n, uint8_t evt)
{
    uint8_t ev[64] = { 0x3E, (uint8_t)(12 + n), 0x02, 1, evt, 1 };
    memcpy(ev + 6, a->b, 6);
    ev[12] = n;
    memcpy(ev + 13, ad, n);
    ev[13 + n] = 0xC4;
    fx_event(f, ev, 14 + n);
}

TEST(advertising_reports)
{
    fx_init(&F, 0x0a12, 0x0001);
    fx_power_on(&F);
    bt_host_discover(&F.h, true);
    fx_answer_all(&F, &fx_cmd_from);
    bt_addr_t a = { { 1, 2, 3, 4, 5, 0xC6 } };
    static const uint8_t ad[] = { 2, 1, 6, 3, 0x19, 0xC1, 0x03, 3, 3, 0x12, 0x18, 5, 9, 'K', 'b', 'd', '!' };
    adv(&F, &a, ad, sizeof ad, 0);
    struct bt_dev *d = NULL;
    for (int i = 0; i < BT_MAX_DEV; i++)
        if (F.h.devs[i].used && bt_addr_eq(&F.h.devs[i].addr, &a))
            d = &F.h.devs[i];
    CHECK(d != NULL);
    if (d) {
        CHECK_STR(d->name, "Kbd!");
        CHECK_EQ(d->kind, BT_KIND_KEYBOARD);
        CHECK(d->discoverable);
    }
    CHECK(fx_noted(&F, "device C6:05:04:03:02:01 le keyboard"));  /* printed MSB first */
    /* malformed AD structures: a length running past the data, a zero-length entry */
    bt_addr_t b = { { 9, 9, 9, 9, 9, 0xC9 } };
    static const uint8_t bad[] = { 2, 1, 6, 30, 9, 'x' };
    adv(&F, &b, bad, sizeof bad, 0);
    static const uint8_t z[] = { 0, 0, 0 };
    adv(&F, &b, z, sizeof z, 0);
    /* a report whose data length exceeds the event is ignored */
    uint8_t ev[20] = { 0x3E, 14, 0x02, 1, 0, 1, 1, 2, 3, 4, 5, 6, 31 };
    fx_event(&F, ev, 16);
    CHECK_EQ(F.h.state, BT_ON);
}

TEST(classic_l2cap_signalling)
{
    fx_init(&F, 0x0a12, 0x0001);
    fx_power_on(&F);
    bt_addr_t a = { { 0x33, 0x22, 0x11, 0x20, 0x1F, 0x00 } };
    /* a bonded classic device reconnects: Connection Request, accepted */
    struct bt_bond b;
    memset(&b, 0, sizeof b);
    b.valid = b.br = true;
    b.addr = a;
    b.kind = BT_KIND_KEYBOARD;
    memset(b.linkkey, 0x5A, 16);
    bt_host_set_bonds(&F.h, &b, 1);
    uint8_t req[12] = { 0x04, 10 };
    memcpy(req + 2, a.b, 6);
    req[8] = 0x40;
    req[9] = 0x25;
    req[11] = 1;
    int n0 = F.ncmd;
    fx_event(&F, req, 12);
    CHECK_EQ(fx_cmd_op(&F, n0), 0x0409); /* Accept Connection Request */
    fx_answer_all(&F, &fx_cmd_from);
    uint8_t cc[13] = { 0x03, 11, 0, 0x41, 0x00 };
    memcpy(cc + 5, a.b, 6);
    cc[11] = 1;
    fx_event(&F, cc, 13);
    struct bt_conn *c = host_conn(&F.h, 0x41);
    CHECK(c != NULL);
    if (!c)
        return;
    /* Link Key Request: answered with the stored key */
    uint8_t lkr[8] = { 0x17, 6 };
    memcpy(lkr + 2, a.b, 6);
    n0 = F.ncmd;
    fx_event(&F, lkr, 8);
    CHECK_EQ(fx_cmd_op(&F, n0), 0x040B);
    CHECK(memcmp(F.cmd[n0] + 3 + 6, b.linkkey, 16) == 0);
    fx_answer_all(&F, &fx_cmd_from);
    /* the device opens HID control before our Encryption Change arrived: accepted (reason incoming) */
    uint8_t creq[8] = { 0x02, 0x07, 4, 0, 0x11, 0x00, 0x40, 0x00 };
    fx_l2cap_in(&F, 0x41, 0x0001, creq, 8);
    uint8_t out[300];
    uint16_t cid;
    int n = fx_l2cap_out(&F, &cid, out, sizeof out);
    CHECK_EQ(cid, 0x0001);
    CHECK(n >= 12 && out[0] == 0x03 && out[1] == 0x07);
    CHECK_EQ(bt_get16(out + 4 + 4), 0); /* result: success */
    uint16_t our = bt_get16(out + 4);
    n = fx_l2cap_out(&F, &cid, out, sizeof out); /* our Configuration Request */
    CHECK(n >= 4 && out[0] == 0x04);
    uint8_t ident = out[1];
    /* their Configuration Request with an MTU option and an unknown hint (0x80 bit) */
    uint8_t cfg[16] = { 0x04, 0x08, 12, 0 };
    bt_put16(cfg + 4, our);
    cfg[8] = 0x01;
    cfg[9] = 2;
    bt_put16(cfg + 10, 185);
    cfg[12] = 0x8F; /* an unknown option with the hint bit: ignored */
    cfg[13] = 2;
    fx_l2cap_in(&F, 0x41, 0x0001, cfg, 16);
    n = fx_l2cap_out(&F, &cid, out, sizeof out);
    CHECK(n >= 10 && out[0] == 0x05 && bt_get16(out + 8) == 0);
    uint8_t cfr[10] = { 0x05, ident, 6, 0, 0x40, 0x00, 0, 0, 0, 0 };
    fx_l2cap_in(&F, 0x41, 0x0001, cfr, 10);
    struct bt_chan *ch = l2cap_chan_psm(c, 0x0011);
    if (ch)
        fprintf(stderr, "DBG state=%d rmtu=%d cfg_in=%d cfg_out=%d lcid=%x\n", ch->state, ch->rmtu, ch->cfg_in,
                ch->cfg_out, ch->lcid);
    CHECK(ch && ch->state == 3 && ch->rmtu == 185);
    /* an unknown PSM is refused; a command with a lying length is rejected */
    uint8_t creq2[8] = { 0x02, 0x09, 4, 0, 0x55, 0x00, 0x41, 0x00 };
    fx_l2cap_in(&F, 0x41, 0x0001, creq2, 8);
    n = fx_l2cap_out(&F, &cid, out, sizeof out);
    CHECK(n >= 12 && out[0] == 0x03 && bt_get16(out + 8) == 0x0002);
    uint8_t lie[6] = { 0x08, 0x0A, 40, 0, 1, 2 };
    fx_l2cap_in(&F, 0x41, 0x0001, lie, 6);
    n = fx_l2cap_out(&F, &cid, out, sizeof out);
    CHECK(n >= 4 && out[0] == 0x01); /* Command Reject */
    /* information request */
    uint8_t info[6] = { 0x0A, 0x0B, 2, 0, 2, 0 };
    fx_l2cap_in(&F, 0x41, 0x0001, info, 6);
    n = fx_l2cap_out(&F, &cid, out, sizeof out);
    CHECK(n == 12 && out[0] == 0x0B && bt_get32(out + 8) == 0x80);
    /* HID data is ignored until the link is encrypted */
    uint8_t rep[10] = { 0xA1, 0, 0, 0x04 };
    host_chan_data(&F.h, c, ch, rep, 10);
    CHECK_EQ(F.nin, 0);
    /* disconnection releases the channel */
    uint8_t dc[6] = { 0x05, 4, 0, 0x41, 0x00, 0x13 };
    fx_event(&F, dc, 6);
    CHECK(host_conn(&F.h, 0x41) == NULL);
}

static struct bt_conn *le_conn(struct fx *f, uint16_t handle)
{
    bt_addr_t a = { { 1, 0x44, 0x33, 0x22, 0x11, 0xC4 } };
    struct bt_bond b;
    memset(&b, 0, sizeof b);
    b.valid = true;
    b.addr = a;
    b.addr_type = 1;
    bt_host_set_bonds(&f->h, &b, 1);
    fx_le_connect(f, handle, &a, 1);
    fx_answer_all(f, &fx_cmd_from);
    struct bt_conn *c = host_conn(&f->h, handle);
    uint8_t enc[6] = { 0x08, 4, 0, (uint8_t)handle, (uint8_t)(handle >> 8), 1 };
    fx_event(f, enc, 6);
    return c;
}

TEST(le_credit_based_channel)
{
    fx_init(&F, 0x0a12, 0x0001);
    fx_power_on(&F);
    struct bt_conn *c = le_conn(&F, 0x40);
    CHECK(c != NULL);
    if (!c)
        return;
    uint8_t out[1100];
    uint16_t cid;
    while (fx_l2cap_out(&F, &cid, out, sizeof out) >= 0)
        ; /* ATT traffic from the connect */
    struct bt_chan *ch = l2cap_le_coc_connect(&F.h, c, 0x0081);
    CHECK(ch != NULL);
    int n = fx_l2cap_out(&F, &cid, out, sizeof out);
    CHECK(cid == 5 && n == 14 && out[0] == 0x14);
    uint8_t ident = out[1];
    uint16_t lcid = bt_get16(out + 6);
    /* response: MTU 512, MPS 30, 3 credits */
    uint8_t rsp[14] = { 0x15, ident, 10, 0 };
    bt_put16(rsp + 4, 0x0050);
    bt_put16(rsp + 6, 512);
    bt_put16(rsp + 8, 30);
    bt_put16(rsp + 10, 3);
    fx_l2cap_in(&F, 0x40, 5, rsp, 14);
    CHECK(ch->state == 3 && ch->tx_credits == 3 && ch->rmps == 30);
    /* a 100-byte SDU needs 4 K-frames (2-byte length + 102 bytes / 30); only 3 credits */
    uint8_t sdu[100];
    for (int i = 0; i < 100; i++)
        sdu[i] = (uint8_t)i;
    CHECK_EQ(l2cap_le_coc_send(&F.h, c, ch, sdu, 100), 0);
    int frames = 0;
    size_t got = 0;
    uint8_t rx[200];
    while ((n = fx_l2cap_out(&F, &cid, out, sizeof out)) >= 0)
        if (cid == 0x0050) {
            frames++;
            memcpy(rx + got, out, (size_t)n);
            got += (size_t)n;
        }
    CHECK_EQ(frames, 3);
    CHECK_EQ(l2cap_le_coc_send(&F.h, c, ch, sdu, 10), -2); /* busy */
    uint8_t cr[8] = { 0x16, 0x33, 4, 0, 0x50, 0x00, 5, 0 };
    fx_l2cap_in(&F, 0x40, 5, cr, 8);
    while ((n = fx_l2cap_out(&F, &cid, out, sizeof out)) >= 0)
        if (cid == 0x0050) {
            frames++;
            memcpy(rx + got, out, (size_t)n);
            got += (size_t)n;
        }
    CHECK_EQ(frames, 4);
    CHECK_EQ(got, 102);
    CHECK_EQ(bt_get16(rx), 100);
    CHECK(memcmp(rx + 2, sdu, 100) == 0);
    /* receive a segmented SDU: 2 frames */
    uint8_t k1[20] = { 30, 0 }, k2[12];
    for (int i = 0; i < 18; i++)
        k1[2 + i] = (uint8_t)(0xA0 + i);
    for (int i = 0; i < 12; i++)
        k2[i] = (uint8_t)(0xB0 + i);
    int notes = F.nnotes;
    fx_l2cap_in(&F, 0x40, lcid, k1, 20);
    fx_l2cap_in(&F, 0x40, lcid, k2, 12);
    CHECK_EQ(ch->recv_sdus, 1);
    CHECK(F.nnotes > notes);
    /* credit overflow closes the channel */
    uint8_t big[8] = { 0x16, 0x34, 4, 0, 0x50, 0x00, 0xFF, 0xFF };
    fx_l2cap_in(&F, 0x40, 5, big, 8);
    CHECK(ch->state != 3);
}

TEST(le_param_update_validation)
{
    fx_init(&F, 0x0a12, 0x0001);
    fx_power_on(&F);
    struct bt_conn *c = le_conn(&F, 0x40);
    if (!c)
        return;
    uint8_t out[300];
    uint16_t cid;
    while (fx_l2cap_out(&F, &cid, out, sizeof out) >= 0)
        ;
    uint8_t ok[12] = { 0x12, 1, 8, 0, 6, 0, 12, 0, 0, 0, 200, 0 };
    int n0 = F.ncmd;
    fx_l2cap_in(&F, 0x40, 5, ok, 12);
    int n = fx_l2cap_out(&F, &cid, out, sizeof out);
    CHECK(n == 6 && out[0] == 0x13 && bt_get16(out + 4) == 0);
    fx_answer_all(&F, &fx_cmd_from);
    bool update = false;
    for (int i = n0; i < F.ncmd; i++)
        update |= fx_cmd_op(&F, i) == 0x2013;
    CHECK(update);
    uint8_t bad[12] = { 0x12, 2, 8, 0, 6, 0, 3, 0, 0, 0, 200, 0 }; /* max < min */
    fx_l2cap_in(&F, 0x40, 5, bad, 12);
    n = fx_l2cap_out(&F, &cid, out, sizeof out);
    CHECK(n == 6 && bt_get16(out + 4) == 1);
}

TEST(sdp_hid_record)
{
    /* attribute lists: seq { record seq { 0x0004 protocols(L2CAP 0x11), 0x000D additional(L2CAP 0x13),
     * 0x0206 HIDDescriptorList { { 0x22, "\x05\x01..." } } } } */
    static const uint8_t rec[] = {
        0x35, 0x30,
        0x35, 0x2E,
        0x09, 0x00, 0x04, 0x35, 0x0D, 0x35, 0x06, 0x19, 0x01, 0x00, 0x09, 0x00, 0x11, 0x35, 0x03, 0x19, 0x00, 0x11,
        0x09, 0x00, 0x0D, 0x35, 0x0A, 0x35, 0x08, 0x35, 0x06, 0x19, 0x01, 0x00, 0x09, 0x00, 0x13,
        0x09, 0x02, 0x06, 0x35, 0x08, 0x35, 0x06, 0x08, 0x22, 0x25, 0x02, 0x05, 0x01,
    };
    uint8_t out[64];
    uint16_t pc = 0, pi = 0;
    CHECK_EQ(sdp_find_hid_descriptor(rec, sizeof rec, out, sizeof out, &pc, &pi), 2);
    CHECK_EQ(pc, 0x11);
    CHECK_EQ(pi, 0x13);
    CHECK(out[0] == 0x05 && out[1] == 0x01);
    /* every truncation is rejected or yields no descriptor, never reads past the end */
    for (size_t n = 0; n < sizeof rec; n++) {
        uint8_t *cp = malloc(n ? n : 1);
        memcpy(cp, rec, n);
        int r = sdp_find_hid_descriptor(cp, n, out, sizeof out, &pc, &pi);
        CHECK(r < 0 || n == sizeof rec);
        free(cp);
    }
    /* a descriptor larger than the caller's buffer */
    CHECK_EQ(sdp_find_hid_descriptor(rec, sizeof rec, out, 1, NULL, NULL), -2);
    /* a 4-byte length claiming 4 GiB */
    static const uint8_t huge[] = { 0x37, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
    CHECK(sdp_find_hid_descriptor(huge, sizeof huge, out, sizeof out, NULL, NULL) < 0);
}

static const uint8_t kbd_map[] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, 0x01, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00,
    0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x95, 0x01, 0x75, 0x08, 0x81, 0x01, 0x95, 0x06,
    0x75, 0x08, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x05, 0x07, 0x19, 0x00, 0x29, 0xFF, 0x81, 0x00, 0xC0,
    0x06, 0x43, 0xFF, 0x0A, 0x02, 0x06, 0xA1, 0x01, 0x85, 0x11, 0x75, 0x08, 0x95, 0x13, 0x15, 0x00,
    0x26, 0xFF, 0x00, 0x09, 0x02, 0x81, 0x00, 0xC0,
};

TEST(hid_keyboard_reports)
{
    struct bt_hid hd;
    memset(&hd, 0, sizeof hd);
    CHECK_EQ(hidmap_init(&hd, kbd_map, sizeof kbd_map), 0); /* report ID 0x11 (>= 16) is accepted */
    CHECK(hd.lay.uses_report_ids);
    struct aurora_input_event ev[24];
    uint8_t r1[8] = { 0x02, 0, 0x04 };    /* shift + a */
    int n = hidmap_report(&hd, 1, r1, 8, ev, 24);
    CHECK_EQ(n, 2);
    CHECK(ev[0].type == AURORA_INPUT_KEY && ev[0].code == 0x2A && ev[0].flags == AURORA_INPUT_PRESSED);
    CHECK(ev[1].code == 0x1E && ev[1].flags == AURORA_INPUT_PRESSED);
    uint8_t r2[8] = { 0x02, 0, 0x04, 0x05 };  /* + b */
    n = hidmap_report(&hd, 1, r2, 8, ev, 24);
    CHECK(n == 1 && ev[0].code == 0x30);
    uint8_t ro[8] = { 0x02, 0, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01 }; /* rollover: state kept */
    CHECK_EQ(hidmap_report(&hd, 1, ro, 8, ev, 24), 0);
    n = hidmap_report(&hd, 0x11, r2, 8, ev, 24);   /* the vendor report is not a keyboard report */
    CHECK_EQ(n, 0);
    uint8_t r3[8] = { 0, 0, 0x05 };
    n = hidmap_report(&hd, 1, r3, 8, ev, 24);
    CHECK_EQ(n, 2); /* shift up, a up */
    n = hidmap_release_all(&hd, ev, 24);
    CHECK(n == 1 && ev[0].code == 0x30 && ev[0].flags == 0);
    CHECK_EQ(hidmap_release_all(&hd, ev, 24), 0);
    /* short reports read as zeros, never past the end */
    n = hidmap_report(&hd, 1, r1, 3, ev, 24);
    CHECK(n >= 1);
}

TEST(hid_mouse_reports)
{
    static const uint8_t mouse[] = {
        0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x85, 0x02, 0x09, 0x01, 0xA1, 0x00, 0x05, 0x09, 0x19, 0x01,
        0x29, 0x05, 0x15, 0x00, 0x25, 0x01, 0x95, 0x05, 0x75, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x03,
        0x81, 0x01, 0x05, 0x01, 0x16, 0x01, 0xF8, 0x26, 0xFF, 0x07, 0x75, 0x0C, 0x95, 0x02, 0x09, 0x30,
        0x09, 0x31, 0x81, 0x06, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x01, 0x09, 0x38, 0x81, 0x06,
        0xC0, 0xC0,
    };
    struct bt_hid hd;
    memset(&hd, 0, sizeof hd);
    CHECK_EQ(hidmap_init(&hd, mouse, sizeof mouse), 0);
    struct aurora_input_event ev[4];
    /* buttons 1, dx = -5 (12-bit), dy = +300, wheel -1 */
    int dx = -5 & 0xFFF, dy = 300;
    uint8_t r[5] = { 0x01, (uint8_t)dx, (uint8_t)((dx >> 8) | ((dy & 0xF) << 4)), (uint8_t)(dy >> 4), 0xFF };
    int n = hidmap_report(&hd, 2, r, 5, ev, 4);
    CHECK_EQ(n, 1);
    CHECK(ev[0].type == AURORA_INPUT_MOUSE && ev[0].dx == -5 && ev[0].dy == 300 && ev[0].wheel == -1 &&
          ev[0].buttons == 1);
    CHECK_EQ(hidmap_release_all(&hd, ev, 4), 1); /* button 1 released */
    CHECK(ev[0].buttons == 0);
}

TEST(bond_records)
{
    struct bt_bond b, c;
    memset(&b, 0, sizeof b);
    b.valid = true;
    bt_addr_parse("C4:11:22:33:44:01", &b.addr);
    b.addr_type = 1;
    b.kind = BT_KIND_KEYBOARD;
    strcpy(b.name, "Kbd with spaces");
    for (int i = 0; i < 16; i++)
        b.ltk[i] = (uint8_t)(i * 17);
    b.sc = b.auth = true;
    b.key_size = 16;
    b.has_irk = true;
    memset(b.irk, 0xEE, 16);
    char line[2048];
    size_t n = bt_bond_format(&b, line, sizeof line);
    CHECK(n > 0);
    CHECK(bt_bond_parse_line(line, &c));
    CHECK(bt_addr_eq(&b.addr, &c.addr) && c.addr_type == 1 && c.kind == BT_KIND_KEYBOARD);
    CHECK_STR(c.name, "Kbd with spaces");
    CHECK(!memcmp(b.ltk, c.ltk, 16) && c.sc && c.auth && c.has_irk && !memcmp(b.irk, c.irk, 16) && !c.br);
    /* classic with a cached descriptor */
    memset(&b, 0, sizeof b);
    b.valid = b.br = true;
    bt_addr_parse("00:1F:20:11:22:33", &b.addr);
    memset(b.linkkey, 0x42, 16);
    b.addr_type = BT_ADDR_BREDR; /* as host.c records classic devices (found by make bt) */
    strcpy(b.name, "Aurora Sim Classic Keyboard");
    b.keytype = 8;
    b.rmap_len = 3;
    memcpy(b.rmap, "\x05\x01\x09", 3);
    n = bt_bond_format(&b, line, sizeof line);
    CHECK(bt_bond_parse_line(line, &c));
    CHECK(c.br && c.keytype == 8 && c.rmap_len == 3 && !memcmp(c.linkkey, b.linkkey, 16) && c.addr_type == BT_ADDR_BREDR);
    CHECK_STR(c.name, "Aurora Sim Classic Keyboard");
    /* malformed lines are refused as a whole */
    CHECK(!bt_bond_parse_line("bond v=2 br=0", &c));
    CHECK(!bt_bond_parse_line("hello", &c));
    char t[2048];
    snprintf(t, sizeof t, "%s", line);
    char *k = strstr(t, "linkkey=");
    k[8] = 'z';
    CHECK(!bt_bond_parse_line(t, &c));
    snprintf(t, sizeof t, "%s", line);
    k = strstr(t, "kind=");
    k[5] = '9';
    CHECK(!bt_bond_parse_line(t, &c));
    bt_addr_t a;
    CHECK(!bt_addr_parse("00:1F:20:11:22", &a));
    CHECK(!bt_addr_parse("00:1F:20:11:22:3G", &a));
}

/* MediaTek: a fake chip answering the register reads and WMT commands. */
static uint8_t fake_fw[96 + 64 * 2 + 600];
static int wmt_cmds, wmt_blocks, func_on; /* wmt_cmds: all WMT commands seen */
static uint8_t wmt_evt[16];
static int wmt_evt_len;
static size_t fw_bytes;

static int mtk_vendor(struct fx *f, uint8_t reqtype, uint8_t req, uint16_t value, uint16_t index, uint8_t *data,
                      uint16_t len, int *actual)
{
    (void)f;
    uint32_t reg = (uint32_t)value << 16 | index;
    if (reqtype == 0xC0 && req == 0x63) {
        bt_put32(data, reg == 0x70010200 ? 0x7961 : reg == 0x80021004 ? 1 : 0);
        *actual = 4;
        return 0;
    }
    if (reqtype == 0xDE) {
        bt_put32(data, reg == 0x70002510 ? 0x100 : 0);
        *actual = 4;
        return 0;
    }
    if (reqtype == 0x5E) {
        *actual = 4;
        return 0;
    }
    if (reqtype == 0x20 && len >= 8 && bt_get16(data) == 0xFC6F) {
        uint8_t op = data[4], flag = data[7];
        wmt_cmds++;
        if (op == 1 && flag)
            wmt_blocks++, fw_bytes += (size_t)(len - 8);
        if (op == 6)
            func_on++;
        uint8_t e[] = { 0xE4, 7, 2, op, 3, 0, 0, 0x04, 0x04 };
        memcpy(wmt_evt, e, sizeof e);
        wmt_evt_len = op == 6 ? 9 : 7;
        if (op != 6)
            wmt_evt[1] = 5;
        *actual = len;
        return 0;
    }
    if (reqtype == 0xC0 && req == 1 && value == 0x30) {
        static int polls;
        if (++polls % 3) { /* the event is "not ready" on the first polls */
            *actual = 0;
            return 0;
        }
        memcpy(data, wmt_evt, (size_t)wmt_evt_len);
        *actual = wmt_evt_len;
        return 0;
    }
    return -1;
}

static bool mtk_fw(void *ctx, const char *name, const uint8_t **data, size_t *len)
{
    (void)ctx;
    if (strcmp(name, "mediatek/BT_RAM_CODE_MT7961_1_2_hdr.bin"))
        return false;
    *data = fake_fw;
    *len = sizeof fake_fw;
    return true;
}

TEST(mediatek_firmware_download)
{
    memset(fake_fw, 0, sizeof fake_fw);
    bt_put32(fake_fw + 32 + 12, 2); /* two sections */
    bt_put32(fake_fw + 96 + 4, 224);
    bt_put32(fake_fw + 96 + 16, 520);   /* 3 blocks: 250, 250, 20 */
    bt_put32(fake_fw + 160 + 4, 224 + 520);
    bt_put32(fake_fw + 160 + 16, 0);    /* an empty section is skipped */
    fx_init(&F, 0x0e8d, 0x0608);
    F.vendor = mtk_vendor;
    F.h.pf.firmware = mtk_fw;
    wmt_cmds = wmt_blocks = func_on = 0;
    fw_bytes = 0;
    fx_power_on(&F);
    CHECK_EQ(wmt_blocks, 3);
    CHECK_EQ(fw_bytes, 520);
    CHECK_EQ(func_on, 1);
    CHECK(wmt_cmds >= 5); /* query, 3 blocks, function on */
    CHECK_EQ(F.h.state, BT_ON);
    /* a header that claims sections beyond the file is refused */
    bt_put32(fake_fw + 32 + 12, 200);
    fx_init(&F, 0x0e8d, 0x0608);
    F.vendor = mtk_vendor;
    F.h.pf.firmware = mtk_fw;
    F.quiet = true;
    bt_host_power(&F.h, true);
    CHECK_EQ(F.h.state, BT_FAILED);
    CHECK(fx_noted(&F, "state failed"));
    /* missing firmware */
    fx_init(&F, 0x0e8d, 0x0608);
    F.vendor = mtk_vendor;
    F.quiet = true;
    bt_host_power(&F.h, true);
    CHECK_EQ(F.h.state, BT_FAILED);
}

void run_tests(void)
{
    RUN(event_reassembly_and_resync);
    RUN(command_queue_respects_credits);
    RUN(advertising_reports);
    RUN(classic_l2cap_signalling);
    RUN(le_credit_based_channel);
    RUN(le_param_update_validation);
    RUN(sdp_hid_record);
    RUN(hid_keyboard_reports);
    RUN(hid_mouse_reports);
    RUN(bond_records);
    RUN(mediatek_firmware_download);
}
