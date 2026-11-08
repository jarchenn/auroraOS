/* 2.1c/d: pairing and HID over GATT end to end in C. The host stack pairs
 * with a scripted LE peripheral written here (SMP responder + a small GATT
 * server for a HOGP keyboard) over the fake controller (bt_fixture.h, 27-byte
 * LE buffers, so every ATT and SMP PDU is fragmented): LE Secure
 * Connections with passkey entry and Just Works, legacy pairing with key
 * distribution, every refusal path (wrong passkey, invalid/debug/reflected
 * public keys, timeout), reconnection with the stored keys, and reports to
 * input events. */
#include "harness.h"
#include "bt_fixture.h"
#include "btcrypto.h"

const char *t_suite = "btpair";

static struct fx F;

/* ---- the peer ------------------------------------------------------------------- */
enum { BADKEY_NONE = 0, BADKEY_OFFCURVE, BADKEY_DEBUG, BADKEY_REFLECT };

static struct peer {
    bt_addr_t addr;
    uint8_t io, auth, rkd_offer;
    bool sc_capable, silent_after_rsp;
    int badkey;
    uint32_t typed; /* the passkey "the user" types; set by the test */
    bool typed_set;
    /* state */
    uint8_t preq[7], pres[7];
    bool sc, passkey;
    uint8_t sk[32], pkb[64], pka[64], dh[32], na[16], nb[16], ca[16], tk[16], srand[16], mconf[16];
    int round;
    uint8_t ltk_be[16], stk_be[16];
    uint8_t legacy_ltk[16], rand8[8];
    uint16_t ediv;
    bool encrypted, bonded, failed;
    uint8_t fail_reason;
    uint16_t mtu;
    uint8_t cccd_in[2], cccd_batt[2];
    uint8_t battery;
} P;

static const uint8_t rmap[] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, 0x01, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00,
    0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x95, 0x01, 0x75, 0x08, 0x81, 0x01, 0x95, 0x06,
    0x75, 0x08, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x05, 0x07, 0x19, 0x00, 0x29, 0xFF, 0x81, 0x00, 0xC0,
};

static void prand(void *ctx, uint8_t *b, size_t n)
{
    (void)ctx;
    static uint32_t s = 777;
    for (size_t i = 0; i < n; i++) {
        s = s * 1664525u + 1013904223u;
        b[i] = (uint8_t)(s >> 24);
    }
}

static void psend(uint16_t cid, const uint8_t *p, size_t n) { fx_l2cap_in(&F, 0x40, cid, p, n); }

static void smp_out(uint8_t code, const uint8_t *p, size_t n)
{
    uint8_t b[80] = { code };
    memcpy(b + 1, p, n);
    psend(6, b, n + 1);
}

static void le(uint8_t *out, const uint8_t *be, size_t n) { bt_rev(out, be, n); }

static void addrs(uint8_t a[7], uint8_t b[7])
{
    a[0] = 0;
    bt_rev(a + 1, F.h.addr.b, 6);
    b[0] = 1;
    bt_rev(b + 1, P.addr.b, 6);
}

static void pk_r(uint8_t r[16], uint32_t pk)
{
    memset(r, 0, 16);
    r[12] = (uint8_t)(pk >> 24);
    r[13] = (uint8_t)(pk >> 16);
    r[14] = (uint8_t)(pk >> 8);
    r[15] = (uint8_t)pk;
}

static void peer_fail(uint8_t reason)
{
    P.failed = true;
    P.fail_reason = reason;
    smp_out(0x05, &reason, 1);
}

static uint8_t pending[80];
static size_t pending_n;

static void peer_smp(const uint8_t *d, size_t n)
{
    uint8_t code = d[0];
    const uint8_t *p = d + 1;
    if (code == 0x01) {
        memcpy(P.preq, d, 7);
        P.sc = (d[3] & 0x08) && P.sc_capable;
        bool mitm = (d[3] | P.auth) & 0x04;
        P.passkey = mitm && P.io == 2;
        uint8_t rsp[6] = { P.io, 0, P.auth, 16, (uint8_t)(d[5] & 0x02), (uint8_t)(d[6] & P.rkd_offer) };
        P.pres[0] = 0x02;
        memcpy(P.pres + 1, rsp, 6);
        smp_out(0x02, rsp, 6);
        P.round = 0;
        return;
    }
    if (P.silent_after_rsp)
        return;
    if (P.passkey && !P.typed_set && (code == 0x03 || code == 0x04)) { /* the user has not typed it yet */
        memcpy(pending, d, n);
        pending_n = n;
        return;
    }
    if (code == 0x05) {
        P.failed = true;
        P.fail_reason = p[0];
        return;
    }
    uint8_t a7[7], b7[7];
    addrs(a7, b7);
    if (P.sc && code == 0x0C) {
        le(P.pka, p, 32);
        le(P.pka + 32, p + 32, 32);
        bt_p256_keygen(prand, NULL, P.sk, P.pkb);
        bt_p256_ecdh(P.sk, P.pka, P.dh);
        uint8_t k[64], src[64];
        memcpy(src, P.pkb, 64);
        if (P.badkey == BADKEY_OFFCURVE)
            src[63] ^= 1;
        else if (P.badkey == BADKEY_DEBUG)
            memcpy(src, bt_smp_debug_pub, 64);
        else if (P.badkey == BADKEY_REFLECT)
            memcpy(src, P.pka, 64);
        le(k, src, 32);
        le(k + 32, src + 32, 32);
        smp_out(0x0C, k, 64);
        if (!P.passkey) {
            uint8_t cb[16], l[16];
            prand(NULL, P.nb, 16);
            bt_f4(P.pkb, P.pka, P.nb, 0, cb);
            le(l, cb, 16);
            smp_out(0x03, l, 16);
        }
        return;
    }
    if (P.sc && code == 0x03) {
        le(P.ca, p, 16);
        uint8_t z = (uint8_t)(0x80 | ((P.typed >> P.round) & 1)), cb[16], l[16];
        prand(NULL, P.nb, 16);
        bt_f4(P.pkb, P.pka, P.nb, z, cb);
        le(l, cb, 16);
        smp_out(0x03, l, 16);
        return;
    }
    if (P.sc && code == 0x04) {
        le(P.na, p, 16);
        if (P.passkey) {
            uint8_t z = (uint8_t)(0x80 | ((P.typed >> P.round) & 1)), chk[16];
            bt_f4(P.pka, P.pkb, P.na, z, chk);
            if (memcmp(chk, P.ca, 16))
                return peer_fail(0x04);
            P.round++;
        }
        uint8_t l[16];
        le(l, P.nb, 16);
        smp_out(0x04, l, 16);
        return;
    }
    if (P.sc && code == 0x0D) {
        uint8_t mk[16], ea[16], chk[16], r[16], ioa[3] = { P.preq[3], P.preq[2], P.preq[1] },
                                            iob[3] = { P.pres[3], P.pres[2], P.pres[1] }, l[16];
        pk_r(r, P.passkey ? P.typed : 0);
        bt_f5(P.dh, P.na, P.nb, a7, b7, mk, P.ltk_be);
        le(ea, p, 16);
        bt_f6(mk, P.na, P.nb, r, ioa, a7, b7, chk);
        if (memcmp(chk, ea, 16))
            return peer_fail(0x0B);
        bt_f6(mk, P.nb, P.na, r, iob, b7, a7, chk);
        le(l, chk, 16);
        smp_out(0x0D, l, 16);
        return;
    }
    if (!P.sc && code == 0x03) {
        le(P.mconf, p, 16);
        pk_r(P.tk, P.passkey ? P.typed : 0);
        uint8_t preq[7], pres[7], ia[6], ra[6], c[16], l[16];
        bt_rev(preq, P.preq, 7);
        bt_rev(pres, P.pres, 7);
        bt_rev(ia, F.h.addr.b, 6);
        bt_rev(ra, P.addr.b, 6);
        prand(NULL, P.srand, 16);
        bt_c1(P.tk, P.srand, preq, pres, 0, ia, 1, ra, c);
        le(l, c, 16);
        smp_out(0x03, l, 16);
        return;
    }
    if (!P.sc && code == 0x04) {
        uint8_t mrand[16], preq[7], pres[7], ia[6], ra[6], c[16], l[16];
        le(mrand, p, 16);
        bt_rev(preq, P.preq, 7);
        bt_rev(pres, P.pres, 7);
        bt_rev(ia, F.h.addr.b, 6);
        bt_rev(ra, P.addr.b, 6);
        bt_c1(P.tk, mrand, preq, pres, 0, ia, 1, ra, c);
        if (memcmp(c, P.mconf, 16))
            return peer_fail(0x04);
        le(l, P.srand, 16);
        smp_out(0x04, l, 16);
        bt_s1(P.tk, P.srand, mrand, P.stk_be);
        return;
    }
    (void)n;
}

/* Encryption: the controller compares the host's key with the device's. */
static void peer_encrypt(const uint8_t *cmd)
{
    uint8_t want[16];
    bool pairing_key = !P.bonded;
    if (pairing_key)
        le(want, P.sc ? P.ltk_be : P.stk_be, 16);
    else if (P.sc)
        le(want, P.ltk_be, 16);
    else
        memcpy(want, P.legacy_ltk, 16);
    uint8_t ev[6] = { 0x08, 4, 0, 0x40, 0x00, 1 };
    if (memcmp(cmd + 3 + 12, want, 16)) {
        ev[2] = 0x06;
        ev[5] = 0;
    }
    fx_status(&F, 0x2019, 0);
    fx_event(&F, ev, 6);
    if (ev[2])
        return;
    P.encrypted = true;
    if (pairing_key) { /* key distribution */
        uint8_t rkd = P.pres[6];
        if ((rkd & 1) && !P.sc) {
            prand(NULL, P.legacy_ltk, 16);
            prand(NULL, P.rand8, 8);
            P.ediv = 0x1234;
            smp_out(0x06, P.legacy_ltk, 16);
            uint8_t ci[10];
            bt_put16(ci, P.ediv);
            memcpy(ci + 2, P.rand8, 8);
            smp_out(0x07, ci, 10);
        }
        if (rkd & 2) {
            uint8_t irk[16];
            memset(irk, 0x3C, 16);
            smp_out(0x08, irk, 16);
            uint8_t ia[7] = { 1 };
            memcpy(ia + 1, P.addr.b, 6);
            smp_out(0x09, ia, 7);
        }
        P.bonded = true;
    }
}

/* GATT server: 1 HID svc [1..9], 10 Battery svc [10..13]. */
struct att {
    uint16_t h, type;
    const uint8_t *v;
    uint8_t vl;
    bool enc;
};

static uint8_t decl_map[5] = { 0x02, 3, 0, 0x4B, 0x2A }, decl_proto[5] = { 0x06, 5, 0, 0x4E, 0x2A },
               decl_in[5] = { 0x12, 7, 0, 0x4D, 0x2A }, decl_batt[5] = { 0x12, 12, 0, 0x19, 0x2A },
               rr_in[2] = { 1, 1 }, proto_v[1] = { 1 }, in_v[8], svc_hid[2] = { 0x12, 0x18 },
               svc_batt[2] = { 0x0F, 0x18 };

static struct att db[13];
static void build_db(void)
{
    struct att d[13] = {
        { 1, 0x2800, svc_hid, 2, false },    { 2, 0x2803, decl_map, 5, false },
        { 3, 0x2A4B, rmap, sizeof rmap, true }, { 4, 0x2803, decl_proto, 5, false },
        { 5, 0x2A4E, proto_v, 1, true },     { 6, 0x2803, decl_in, 5, false },
        { 7, 0x2A4D, in_v, 8, true },         { 8, 0x2902, P.cccd_in, 2, false },
        { 9, 0x2908, rr_in, 2, true },        { 10, 0x2800, svc_batt, 2, false },
        { 11, 0x2803, decl_batt, 5, false },  { 12, 0x2A19, &P.battery, 1, true },
        { 13, 0x2902, P.cccd_batt, 2, false },
    };
    memcpy(db, d, sizeof db);
}

static void att_err(uint8_t op, uint16_t h, uint8_t code)
{
    uint8_t e[5] = { 0x01, op, (uint8_t)h, (uint8_t)(h >> 8), code };
    psend(4, e, 5);
}

static void peer_att(const uint8_t *d, size_t n)
{
    uint8_t out[300];
    size_t k = 0;
    uint8_t op = d[0];
    if (op == 0x02) {
        P.mtu = bt_get16(d + 1) < 100 ? bt_get16(d + 1) : 100;
        uint8_t r[3] = { 0x03, 100, 0 };
        psend(4, r, 3);
    } else if (op == 0x10) {
        uint16_t s = bt_get16(d + 1);
        out[k++] = 0x11;
        out[k++] = 6;
        for (int i = 0; i < 13; i++)
            if (db[i].type == 0x2800 && db[i].h >= s) {
                uint16_t end = db[i].h == 1 ? 9 : 13;
                bt_put16(out + k, db[i].h);
                bt_put16(out + k + 2, end);
                memcpy(out + k + 4, db[i].v, 2);
                k += 6;
            }
        if (k == 2)
            return att_err(op, s, 0x0A);
        psend(4, out, k);
    } else if (op == 0x08) {
        uint16_t s = bt_get16(d + 1), e = bt_get16(d + 3), t = bt_get16(d + 5);
        out[k++] = 0x09;
        out[k++] = 7;
        for (int i = 0; i < 13; i++)
            if (db[i].type == t && db[i].h >= s && db[i].h <= e) {
                bt_put16(out + k, db[i].h);
                memcpy(out + k + 2, db[i].v, 5);
                k += 7;
            }
        if (k == 2)
            return att_err(op, s, 0x0A);
        psend(4, out, k);
    } else if (op == 0x04) {
        uint16_t s = bt_get16(d + 1), e = bt_get16(d + 3);
        out[k++] = 0x05;
        out[k++] = 1;
        for (int i = 0; i < 13; i++)
            if (db[i].h >= s && db[i].h <= e) {
                bt_put16(out + k, db[i].h);
                bt_put16(out + k + 2, db[i].type);
                k += 4;
            }
        if (k == 2)
            return att_err(op, s, 0x0A);
        psend(4, out, k);
    } else if (op == 0x0A || op == 0x0C) {
        uint16_t h = bt_get16(d + 1), off = op == 0x0C ? bt_get16(d + 3) : 0;
        if (h < 1 || h > 13)
            return att_err(op, h, 0x01);
        struct att *a = &db[h - 1];
        if (a->enc && !P.encrypted)
            return att_err(op, h, 0x05);
        out[k++] = (uint8_t)(op + 1);
        size_t m = a->vl > off ? a->vl - off : 0;
        if (m > (size_t)P.mtu - 1)
            m = (size_t)P.mtu - 1;
        memcpy(out + k, a->v + off, m);
        psend(4, out, k + m);
    } else if (op == 0x12 || op == 0x52) {
        uint16_t h = bt_get16(d + 1);
        if (h == 8 && n >= 5)
            memcpy(P.cccd_in, d + 3, 2);
        if (h == 13 && n >= 5)
            memcpy(P.cccd_batt, d + 3, 2);
        if (op == 0x12) {
            uint8_t r = 0x13;
            psend(4, &r, 1);
        }
    }
}

/* Moves everything: host ACL to the peer, host commands to the fake
 * controller (answers, Start Encryption via the peer). */
static void pump(int rounds)
{
    for (int r = 0; r < rounds; r++) {
        bool any = false;
        uint8_t out[1100];
        uint16_t cid;
        int n;
        while ((n = fx_l2cap_out(&F, &cid, out, sizeof out)) >= 0) {
            any = true;
            if (cid == 6)
                peer_smp(out, (size_t)n);
            else if (cid == 4)
                peer_att(out, (size_t)n);
        }
        while (fx_cmd_from < F.ncmd) {
            any = true;
            int i = fx_cmd_from++;
            uint16_t op = fx_cmd_op(&F, i);
            if (op == 0x2019)
                peer_encrypt(F.cmd[i]);
            else if (op == 0x200D) {
                fx_status(&F, op, 0);
                fx_le_connect(&F, 0x40, &P.addr, 1);
            } else if (op == 0x0406) {
                fx_status(&F, op, 0);
                uint8_t dc[6] = { 0x05, 4, 0, F.cmd[i][3], F.cmd[i][4], 0x16 };
                fx_event(&F, dc, 6);
            } else {
                fx_answer_one(&F, i);
            }
        }
        if (!any)
            return;
    }
}

static uint32_t shown_passkey(void)
{
    for (int i = F.nnotes - 1; i >= 0; i--)
        if (!strncmp(F.notes[i], "passkey C4:", 11))
            return (uint32_t)strtoul(F.notes[i] + 26, NULL, 10);
    return 0xFFFFFFFF;
}

static void setup(uint8_t io, uint8_t auth, bool sc)
{
    fx_init(&F, 0x0a12, 0x0001);
    F.quiet = true;
    fx_power_on(&F);
    memset(&P, 0, sizeof P);
    bt_addr_parse("C4:11:22:33:44:01", &P.addr);
    P.io = io;
    P.auth = auth;
    P.sc_capable = sc;
    P.rkd_offer = 0x03;
    P.battery = 77;
    P.mtu = 23;
    build_db();
    bt_host_discover(&F.h, true);
    fx_answer_all(&F, &fx_cmd_from);
    uint8_t ad[] = { 2, 1, 6, 3, 0x19, 0xC1, 0x03, 4, 9, 'K', 'b', 'd' };
    uint8_t ev[40] = { 0x3E, (uint8_t)(12 + sizeof ad), 0x02, 1, 0, 1 };
    memcpy(ev + 6, P.addr.b, 6);
    ev[12] = sizeof ad;
    memcpy(ev + 13, ad, sizeof ad);
    ev[13 + sizeof ad] = 0xC4;
    fx_event(&F, ev, 14 + sizeof ad);
}

static void start_pair(void)
{
    const char *why;
    CHECK_EQ(bt_host_pair(&F.h, &P.addr, &why), 0);
    fx_answer_all(&F, &fx_cmd_from);
    /* the device advertises again; the host connects */
    uint8_t ad[] = { 2, 1, 6 };
    uint8_t ev[24] = { 0x3E, (uint8_t)(12 + sizeof ad), 0x02, 1, 0, 1 };
    memcpy(ev + 6, P.addr.b, 6);
    ev[12] = sizeof ad;
    memcpy(ev + 13, ad, sizeof ad);
    ev[13 + sizeof ad] = 0xC4;
    fx_event(&F, ev, 14 + sizeof ad);
    pump(5);
}

static void finish_with_passkey(bool wrong)
{
    uint32_t pk = shown_passkey();
    CHECK(pk <= 999999);
    P.typed = wrong ? (pk ^ 1) : pk;
    P.typed_set = true;
    if (pending_n) {
        size_t n = pending_n;
        pending_n = 0;
        peer_smp(pending, n);
    }
    /* the host waits for the device's confirm in each round: drive it */
    pump(200);
}

TEST(sc_passkey_pairing_and_hogp)
{
    setup(2 /* KeyboardOnly */, 0x0D, true);
    start_pair();
    finish_with_passkey(false);
    CHECK(fx_noted(&F, "paired C4:11:22:33:44:01 LE Secure Connections, authenticated"));
    CHECK(fx_noted(&F, "connected C4:11:22:33:44:01 keyboard le"));
    CHECK(F.saves >= 1);
    struct bt_bond *b = &F.saved[0];
    uint8_t ltk_le[16];
    bt_rev(ltk_le, P.ltk_be, 16);
    CHECK(b->valid && b->sc && b->auth && !memcmp(b->ltk, ltk_le, 16) && b->has_irk);
    CHECK(fx_noted(&F, "battery C4:11:22:33:44:01 77"));
    CHECK(P.cccd_in[0] == 1 && P.cccd_batt[0] == 1);
    /* a notification becomes key events */
    uint8_t note[11] = { 0x1B, 7, 0, 0x02, 0, 0x04 };
    int n0 = F.nin;
    psend(4, note, 11);
    CHECK_EQ(F.nin - n0, 2);
    CHECK(F.in[n0].code == 0x2A && F.in[n0 + 1].code == 0x1E);
    /* battery notification */
    uint8_t bn[4] = { 0x1B, 12, 0, 33 };
    psend(4, bn, 4);
    CHECK(fx_noted(&F, "battery C4:11:22:33:44:01 33"));
    /* disconnect releases the held keys */
    n0 = F.nin;
    uint8_t dc[6] = { 0x05, 4, 0, 0x40, 0x00, 0x13 };
    fx_event(&F, dc, 6);
    CHECK_EQ(F.nin - n0, 2);
    CHECK(F.in[n0].flags == 0 && F.in[n0 + 1].flags == 0);
}

TEST(sc_just_works)
{
    setup(3 /* NoInputNoOutput */, 0x09, true);
    start_pair();
    pump(100);
    CHECK(fx_noted(&F, "paired C4:11:22:33:44:01 LE Secure Connections, Just Works"));
    CHECK(F.saves >= 1 && F.saved[0].sc && !F.saved[0].auth);
}

TEST(legacy_just_works_with_key_distribution)
{
    setup(3, 0x01, false);
    start_pair();
    pump(100);
    CHECK(fx_noted(&F, "paired C4:11:22:33:44:01 LE legacy pairing, Just Works"));
    struct bt_bond *b = &F.saved[0];
    CHECK(b->valid && !b->sc && !memcmp(b->ltk, P.legacy_ltk, 16) && b->ediv == 0x1234 &&
          !memcmp(b->rand, P.rand8, 8) && b->has_irk);
    CHECK(fx_noted(&F, "connected C4:11:22:33:44:01"));
    /* reconnect: the host encrypts with the distributed LTK/EDIV/Rand */
    uint8_t dc[6] = { 0x05, 4, 0, 0x40, 0x00, 0x13 };
    fx_event(&F, dc, 6);
    F.nnotes = 0;
    uint8_t ad[] = { 2, 1, 4 };
    uint8_t ev[24] = { 0x3E, (uint8_t)(12 + sizeof ad), 0x02, 1, 0, 1 };
    memcpy(ev + 6, P.addr.b, 6);
    ev[12] = sizeof ad;
    memcpy(ev + 13, ad, sizeof ad);
    ev[13 + sizeof ad] = 0xC4;
    P.encrypted = false;
    fx_event(&F, ev, 14 + sizeof ad);
    pump(100);
    CHECK(fx_noted(&F, "connected C4:11:22:33:44:01 keyboard le"));
    CHECK(F.h.reconnects >= 1);
}

TEST(wrong_passkey_is_refused)
{
    setup(2, 0x0D, true);
    start_pair();
    finish_with_passkey(true);
    CHECK(fx_noted(&F, "pair-failed C4:11:22:33:44:01"));
    CHECK(!fx_noted(&F, "paired"));
    CHECK_EQ(F.saves, 0);
    CHECK_EQ(F.h.pairings_failed, 1);
}

TEST(bad_public_keys_are_refused)
{
    static const int kinds[] = { BADKEY_OFFCURVE, BADKEY_DEBUG, BADKEY_REFLECT };
    static const char *const why[] = { "not on P-256", "debug key", "reflected" };
    for (int i = 0; i < 3; i++) {
        setup(3, 0x09, true);
        P.badkey = kinds[i];
        start_pair();
        pump(50);
        bool found = false;
        for (int k = 0; k < F.nnotes; k++)
            found |= !strncmp(F.notes[k], "pair-failed", 11) && strstr(F.notes[k], why[i]);
        CHECK(found);
        CHECK_EQ(F.saves, 0);
    }
}

TEST(pairing_times_out)
{
    setup(3, 0x09, true);
    P.silent_after_rsp = true;
    start_pair();
    pump(10);
    CHECK(!fx_noted(&F, "pair-failed"));
    F.now += 31000;
    bt_host_tick(&F.h);
    pump(5);
    CHECK(fx_noted(&F, "pair-failed C4:11:22:33:44:01 pairing timed out"));
}

void run_tests(void)
{
    RUN(sc_passkey_pairing_and_hogp);
    RUN(sc_just_works);
    RUN(legacy_just_works_with_key_distribution);
    RUN(wrong_passkey_is_refused);
    RUN(bad_public_keys_are_refused);
    RUN(pairing_times_out);
}
