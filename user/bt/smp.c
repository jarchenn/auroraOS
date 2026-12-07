/* Security Manager, central (initiator) role (Core spec Vol 3 Part H,
 * 2.1c): LE Secure Connections (P-256 ECDH, f4/f5/f6/g2) with Just Works,
 * Numeric Comparison and Passkey Entry, and LE legacy pairing (c1/s1) as a
 * fallback for devices without Secure Connections (D-2.1-6). Our IO
 * capability is KeyboardDisplay: a keyboard types the passkey we display.
 *
 * Security checks beyond the state machine: the peer's public key must be
 * on the curve, must not be the specification's debug key, and must not
 * equal ours (reflection); every confirm value is compared in constant
 * time; a failed check ends the pairing with Pairing Failed and is logged;
 * pairing times out after 30 s (Vol 3 Part H 3.4). */
#include "host.h"
#include "btcrypto.h"
#include <stdio.h>

#define SMP_PAIR_REQ 0x01
#define SMP_PAIR_RSP 0x02
#define SMP_CONFIRM 0x03
#define SMP_RANDOM 0x04
#define SMP_FAILED 0x05
#define SMP_ENC_INFO 0x06
#define SMP_CENTRAL_ID 0x07
#define SMP_ID_INFO 0x08
#define SMP_ID_ADDR 0x09
#define SMP_SIGN_INFO 0x0A
#define SMP_SEC_REQ 0x0B
#define SMP_PUBKEY 0x0C
#define SMP_DHCHECK 0x0D
#define SMP_KEYPRESS 0x0E

enum { IO_DISPLAY_ONLY = 0, IO_DISPLAY_YESNO, IO_KEYBOARD_ONLY, IO_NONE, IO_KEYBOARD_DISPLAY };
enum { M_JUSTWORKS = 0, M_PASSKEY_WE_DISPLAY, M_PASSKEY_WE_INPUT, M_NUMCMP };
enum {
    S_IDLE = 0, S_WAIT_RSP, S_WAIT_PK, S_WAIT_USER, S_WAIT_CONFIRM, S_WAIT_RANDOM, S_WAIT_NUMCMP, S_WAIT_DHCHECK,
    S_WAIT_ENC, S_WAIT_KEYS, S_DONE
};

#define OUR_IO IO_KEYBOARD_DISPLAY
#define OUR_AUTH 0x0D /* bonding | MITM | Secure Connections */
#define OUR_RKD 0x03  /* we want the device's LTK (legacy) and IRK */
#define OUR_IKD 0x00  /* we distribute nothing: no privacy, no signing */

struct smp {
    uint8_t state, method;
    bool sc;
    uint8_t preq[7], pres[7];
    uint8_t sk[32], pka[64], pkb[64], dh[32];
    uint8_t na[16], nb[16], cb[16], ca[16];
    uint32_t pk;
    bool pk_known;
    int round;
    uint8_t mackey[16], ltk[16];
    uint8_t tk[16], mrand[16], sconf[16], stk[16];
    uint8_t rkd, ikd, got;
    uint8_t peer_ltk[16], peer_rand[8];
    uint16_t peer_ediv;
    uint8_t peer_irk[16];
    uint8_t peer_id_type;
    bt_addr_t peer_id;
    uint64_t deadline;
    uint8_t key_size;
    bool numcmp_ok;
};

_Static_assert(sizeof(struct smp) <= BT_SMP_STATE_SIZE, "smp state does not fit");
size_t smp_state_size(void) { return sizeof(struct smp); }

static struct smp *S(struct bt_conn *c) { return (struct smp *)(void *)c->smp; }

bool smp_active(struct bt_conn *c)
{
    uint8_t st = S(c)->state;
    return st != S_IDLE && st != S_DONE;
}

void smp_init(struct bt_host *h, struct bt_conn *c)
{
    (void)h;
    memset(c->smp, 0, sizeof c->smp);
}

static void send(struct bt_host *h, struct bt_conn *c, uint8_t code, const uint8_t *p, size_t n)
{
    uint8_t b[72];
    b[0] = code;
    memcpy(b + 1, p, n);
    l2cap_send(h, c, 0x0006, b, n + 1);
}

static void wipe(struct smp *s)
{
    /* Ephemeral secrets do not outlive the pairing. */
    volatile uint8_t *p = (volatile uint8_t *)s->sk;
    for (size_t i = 0; i < sizeof s->sk; i++)
        p[i] = 0;
    memset(s->dh, 0, sizeof s->dh);
    memset(s->tk, 0, sizeof s->tk);
    memset(s->stk, 0, sizeof s->stk);
    memset(s->mackey, 0, sizeof s->mackey);
}

static void fail(struct bt_host *h, struct bt_conn *c, uint8_t reason, const char *why, bool tell_peer)
{
    struct smp *s = S(c);
    if (tell_peer)
        send(h, c, SMP_FAILED, &reason, 1);
    s->state = S_IDLE;
    wipe(s);
    char m[96];
    snprintf(m, sizeof m, "%s (SMP reason %#x)", why, reason);
    host_pair_result(h, c, false, m);
}

static void addr7(uint8_t out[7], uint8_t type, const bt_addr_t *a)
{
    out[0] = type ? 1 : 0;
    bt_rev(out + 1, a->b, 6);
}

/* Our address is the controller's public address. */
static void our7(struct bt_host *h, uint8_t out[7]) { addr7(out, 0, &h->addr); }
static void peer7(struct bt_conn *c, uint8_t out[7]) { addr7(out, c->peer_type, &c->peer); }

static void rnd_cb(void *ctx, uint8_t *b, size_t n) { bt_rand((struct bt_host *)ctx, b, n); }

void smp_start(struct bt_host *h, struct bt_conn *c)
{
    struct smp *s = S(c);
    memset(s, 0, sizeof *s);
    uint8_t p[6] = { OUR_IO, 0 /* no OOB */, OUR_AUTH, 16, OUR_IKD, OUR_RKD };
    s->preq[0] = SMP_PAIR_REQ;
    memcpy(s->preq + 1, p, 6);
    s->state = S_WAIT_RSP;
    s->deadline = bt_now(h) + 30000;
    c->pairing = true;
    send(h, c, SMP_PAIR_REQ, p, 6);
}

static uint8_t pick_method(uint8_t rio, bool sc, bool mitm)
{
    if (!mitm || rio == IO_NONE)
        return M_JUSTWORKS;
    switch (rio) {
    case IO_DISPLAY_ONLY: return M_PASSKEY_WE_INPUT;
    case IO_DISPLAY_YESNO: return sc ? M_NUMCMP : M_PASSKEY_WE_INPUT;
    case IO_KEYBOARD_ONLY: return M_PASSKEY_WE_DISPLAY;
    case IO_KEYBOARD_DISPLAY: return sc ? M_NUMCMP : M_PASSKEY_WE_DISPLAY;
    default: return M_JUSTWORKS;
    }
}

static void le_value(uint8_t *out, const uint8_t *be, size_t n) { bt_rev(out, be, n); }

static void sc_send_confirm_round(struct bt_host *h, struct bt_conn *c)
{
    struct smp *s = S(c);
    uint8_t z = (uint8_t)(0x80 | ((s->pk >> s->round) & 1)), cai[16], le[16];
    bt_rand(h, s->na, 16);
    bt_f4(s->pka, s->pkb, s->na, z, cai);
    le_value(le, cai, 16);
    send(h, c, SMP_CONFIRM, le, 16);
    s->state = S_WAIT_CONFIRM;
}

static void legacy_send_confirm(struct bt_host *h, struct bt_conn *c)
{
    struct smp *s = S(c);
    memset(s->tk, 0, 16);
    if (s->method != M_JUSTWORKS) {
        s->tk[12] = (uint8_t)(s->pk >> 24);
        s->tk[13] = (uint8_t)(s->pk >> 16);
        s->tk[14] = (uint8_t)(s->pk >> 8);
        s->tk[15] = (uint8_t)s->pk;
    }
    uint8_t preq[7], pres[7], ia[6], ra[6], conf[16], le[16];
    bt_rev(preq, s->preq, 7);
    bt_rev(pres, s->pres, 7);
    bt_rev(ia, h->addr.b, 6);
    bt_rev(ra, c->peer.b, 6);
    bt_rand(h, s->mrand, 16);
    bt_c1(s->tk, s->mrand, preq, pres, 0, ia, c->peer_type ? 1 : 0, ra, conf);
    le_value(le, conf, 16);
    send(h, c, SMP_CONFIRM, le, 16);
    s->state = S_WAIT_CONFIRM;
}

/* The authentication stage can begin once the passkey is known. */
static void begin_auth(struct bt_host *h, struct bt_conn *c)
{
    struct smp *s = S(c);
    if ((s->method == M_PASSKEY_WE_INPUT) && !s->pk_known) {
        s->state = S_WAIT_USER;
        return;
    }
    if (!s->sc) {
        legacy_send_confirm(h, c);
        return;
    }
    if (s->method == M_PASSKEY_WE_DISPLAY || s->method == M_PASSKEY_WE_INPUT) {
        s->round = 0;
        sc_send_confirm_round(h, c);
    } else {
        s->state = S_WAIT_CONFIRM; /* the responder sends Cb first */
    }
}

static void send_dhcheck(struct bt_host *h, struct bt_conn *c)
{
    struct smp *s = S(c);
    uint8_t a[7], b[7], r[16] = { 0 }, ioa[3], ea[16], le[16];
    our7(h, a);
    peer7(c, b);
    if (s->method == M_PASSKEY_WE_DISPLAY || s->method == M_PASSKEY_WE_INPUT) {
        r[12] = (uint8_t)(s->pk >> 24);
        r[13] = (uint8_t)(s->pk >> 16);
        r[14] = (uint8_t)(s->pk >> 8);
        r[15] = (uint8_t)s->pk;
    }
    bt_f5(s->dh, s->na, s->nb, a, b, s->mackey, s->ltk);
    ioa[0] = s->preq[3];
    ioa[1] = s->preq[2];
    ioa[2] = s->preq[1];
    bt_f6(s->mackey, s->na, s->nb, r, ioa, a, b, ea);
    le_value(le, ea, 16);
    send(h, c, SMP_DHCHECK, le, 16);
    s->state = S_WAIT_DHCHECK;
}

static void start_encryption(struct bt_host *h, struct bt_conn *c, const uint8_t key_be[16])
{
    uint8_t p[28] = { 0 };
    bt_put16(p, c->handle);
    /* rand 0, ediv 0 (SC LTK or legacy STK) */
    le_value(p + 12, key_be, 16);
    hci_cmd(h, 0x2019, p, 28);
    S(c)->state = S_WAIT_ENC;
}

static void finish(struct bt_host *h, struct bt_conn *c)
{
    struct smp *s = S(c);
    if (s->rkd & 0x01 && s->sc)
        s->rkd &= (uint8_t)~0x01; /* SC derives the LTK; EncKey is ignored */
    bool need_enc = (s->rkd & 0x01) && !s->sc, need_id = s->rkd & 0x02;
    if ((need_enc && (s->got & 3) != 3) || (need_id && (s->got & 0x0C) != 0x0C))
        return; /* more keys to come */
    /* We distribute nothing (OUR_IKD = 0). Store the bond. */
    int bi = host_bond_of(h, c);
    if (bi < 0) {
        fail(h, c, 0x08, "no room for another bond", true);
        return;
    }
    struct bt_bond *b = &h->bonds[bi];
    b->br = false;
    b->sc = s->sc;
    b->auth = s->method != M_JUSTWORKS;
    b->key_size = s->key_size;
    if (s->sc) {
        le_value(b->ltk, s->ltk, 16);
        b->ediv = 0;
        memset(b->rand, 0, 8);
    } else {
        memcpy(b->ltk, s->peer_ltk, 16);
        b->ediv = s->peer_ediv;
        memcpy(b->rand, s->peer_rand, 8);
    }
    if (need_id) {
        memcpy(b->irk, s->peer_irk, 16);
        b->has_irk = true;
        if (s->peer_id_type <= 1) { /* identity address: public or static random */
            b->addr = s->peer_id;
            b->addr_type = s->peer_id_type;
        }
    }
    b->valid = true;
    s->state = S_DONE;
    wipe(s);
    host_pair_result(h, c, true, s->sc ? (b->auth ? "LE Secure Connections, authenticated (passkey)"
                                                  : "LE Secure Connections, Just Works")
                                       : (b->auth ? "LE legacy pairing, passkey" : "LE legacy pairing, Just Works"));
}

void smp_encrypted(struct bt_host *h, struct bt_conn *c, bool ok)
{
    struct smp *s = S(c);
    if (s->state != S_WAIT_ENC)
        return;
    if (!ok) {
        fail(h, c, 0x08, "encryption with the new key failed", false);
        return;
    }
    s->state = S_WAIT_KEYS;
    s->deadline = bt_now(h) + 30000;
    finish(h, c);
}

int smp_passkey_reply(struct bt_host *h, struct bt_conn *c, uint32_t pk)
{
    struct smp *s = S(c);
    if (s->method != M_PASSKEY_WE_INPUT || s->pk_known || pk > 999999)
        return -1;
    s->pk = pk;
    s->pk_known = true;
    if (s->state == S_WAIT_USER)
        begin_auth(h, c);
    return 0;
}

int smp_confirm_reply(struct bt_host *h, struct bt_conn *c, bool yes)
{
    struct smp *s = S(c);
    if (s->state != S_WAIT_NUMCMP)
        return -1;
    if (!yes) {
        fail(h, c, 0x0C, "numeric comparison rejected by the user", true);
        return 0;
    }
    send_dhcheck(h, c);
    return 0;
}

void smp_tick(struct bt_host *h, struct bt_conn *c)
{
    struct smp *s = S(c);
    if (smp_active(c) && bt_now(h) > s->deadline)
        fail(h, c, 0x08, "pairing timed out", true);
}

static void on_response(struct bt_host *h, struct bt_conn *c, const uint8_t *p, size_t n)
{
    struct smp *s = S(c);
    if (n != 6)
        return fail(h, c, 0x0A, "malformed Pairing Response", true);
    memcpy(s->pres + 1, p, 6);
    s->pres[0] = SMP_PAIR_RSP;
    uint8_t rio = p[0], oob = p[1], auth = p[2], maxk = p[3], ikd = p[4], rkd = p[5];
    if (rio > IO_KEYBOARD_DISPLAY || oob > 1)
        return fail(h, c, 0x0A, "invalid Pairing Response", true);
    if (maxk < 16) /* we use full-strength keys only */
        return fail(h, c, 0x06, "device offers a short encryption key", true);
    if ((ikd & ~OUR_IKD) || (rkd & ~(OUR_RKD | 0x04)))
        return fail(h, c, 0x0A, "device asked for keys we did not offer", true);
    s->key_size = maxk;
    s->sc = (auth & 0x08) != 0; /* OUR_AUTH always asks for Secure Connections */
    s->method = pick_method(rio, s->sc, (auth | OUR_AUTH) & 0x04);
    s->rkd = rkd & OUR_RKD;
    s->ikd = ikd;
    s->deadline = bt_now(h) + 30000;
    char a[18];
    bt_addr_fmt(&c->peer, a);
    bt_log(h, BT_LOG_INFO, "smp: %s: %s, %s", a, s->sc ? "LE Secure Connections" : "legacy pairing",
           s->method == M_JUSTWORKS ? "Just Works" : s->method == M_NUMCMP ? "numeric comparison"
           : s->method == M_PASSKEY_WE_DISPLAY ? "passkey entry on the device" : "passkey entry here");
    if (s->method == M_PASSKEY_WE_DISPLAY) {
        uint8_t r[4];
        bt_rand(h, r, 4);
        s->pk = bt_get32(r) % 1000000u;
        s->pk_known = true;
        bt_notify(h, "passkey %s %06u", a, (unsigned)s->pk);
    } else if (s->method == M_PASSKEY_WE_INPUT) {
        bt_notify(h, "passkey-request %s", a);
    }
    if (s->sc) {
        if (!bt_p256_keygen(rnd_cb, h, s->sk, s->pka))
            return fail(h, c, 0x08, "key generation failed", true);
        uint8_t le[64];
        le_value(le, s->pka, 32);
        le_value(le + 32, s->pka + 32, 32);
        send(h, c, SMP_PUBKEY, le, 64);
        s->state = S_WAIT_PK;
        return;
    }
    begin_auth(h, c);
}

static void on_pubkey(struct bt_host *h, struct bt_conn *c, const uint8_t *p, size_t n)
{
    struct smp *s = S(c);
    if (n != 64)
        return fail(h, c, 0x0A, "malformed public key", true);
    le_value(s->pkb, p, 32);
    le_value(s->pkb + 32, p + 32, 32);
    if (!bt_p256_valid(s->pkb))
        return fail(h, c, 0x0A, "device public key is not on P-256", true);
    if (!memcmp(s->pkb, bt_smp_debug_pub, 64))
        return fail(h, c, 0x0A, "device uses the debug key", true);
    if (!memcmp(s->pkb, s->pka, 32))
        return fail(h, c, 0x0A, "device reflected our public key", true);
    if (!bt_p256_ecdh(s->sk, s->pkb, s->dh))
        return fail(h, c, 0x0B, "ECDH failed", true);
    begin_auth(h, c);
}

static void on_confirm(struct bt_host *h, struct bt_conn *c, const uint8_t *p, size_t n)
{
    struct smp *s = S(c);
    if (n != 16)
        return fail(h, c, 0x0A, "malformed confirm", true);
    if (s->sc) {
        le_value(s->cb, p, 16);
        if (s->method == M_JUSTWORKS || s->method == M_NUMCMP)
            bt_rand(h, s->na, 16);
        uint8_t le[16];
        le_value(le, s->na, 16);
        send(h, c, SMP_RANDOM, le, 16);
    } else {
        le_value(s->sconf, p, 16);
        uint8_t le[16];
        le_value(le, s->mrand, 16);
        send(h, c, SMP_RANDOM, le, 16);
    }
    s->state = S_WAIT_RANDOM;
}

static void on_random(struct bt_host *h, struct bt_conn *c, const uint8_t *p, size_t n)
{
    struct smp *s = S(c);
    if (n != 16)
        return fail(h, c, 0x0A, "malformed random", true);
    if (!s->sc) {
        uint8_t srand[16], preq[7], pres[7], ia[6], ra[6], chk[16];
        le_value(srand, p, 16);
        bt_rev(preq, s->preq, 7);
        bt_rev(pres, s->pres, 7);
        bt_rev(ia, h->addr.b, 6);
        bt_rev(ra, c->peer.b, 6);
        bt_c1(s->tk, srand, preq, pres, 0, ia, c->peer_type ? 1 : 0, ra, chk);
        if (!bt_ct_eq(chk, s->sconf, 16))
            return fail(h, c, 0x04, "confirm value mismatch (wrong passkey?)", true);
        bt_s1(s->tk, srand, s->mrand, s->stk);
        start_encryption(h, c, s->stk);
        return;
    }
    le_value(s->nb, p, 16);
    uint8_t chk[16];
    if (s->method == M_JUSTWORKS || s->method == M_NUMCMP) {
        bt_f4(s->pkb, s->pka, s->nb, 0, chk);
        if (!bt_ct_eq(chk, s->cb, 16))
            return fail(h, c, 0x04, "confirm value mismatch", true);
        if (s->method == M_NUMCMP) {
            uint32_t v = bt_g2(s->pka, s->pkb, s->na, s->nb);
            char a[18];
            bt_addr_fmt(&c->peer, a);
            bt_notify(h, "confirm %s %06u", a, (unsigned)v);
            s->state = S_WAIT_NUMCMP;
            return;
        }
        send_dhcheck(h, c);
        return;
    }
    uint8_t z = (uint8_t)(0x80 | ((s->pk >> s->round) & 1));
    bt_f4(s->pkb, s->pka, s->nb, z, chk);
    if (!bt_ct_eq(chk, s->cb, 16)) {
        char m[64];
        snprintf(m, sizeof m, "confirm value mismatch in passkey round %d (wrong passkey?)", s->round + 1);
        return fail(h, c, 0x04, m, true);
    }
    if (++s->round < 20) {
        sc_send_confirm_round(h, c);
        return;
    }
    send_dhcheck(h, c);
}

static void on_dhcheck(struct bt_host *h, struct bt_conn *c, const uint8_t *p, size_t n)
{
    struct smp *s = S(c);
    if (n != 16)
        return fail(h, c, 0x0A, "malformed DHKey check", true);
    uint8_t eb[16], chk[16], a[7], b[7], r[16] = { 0 }, iob[3];
    le_value(eb, p, 16);
    our7(h, a);
    peer7(c, b);
    if (s->method == M_PASSKEY_WE_DISPLAY || s->method == M_PASSKEY_WE_INPUT) {
        r[12] = (uint8_t)(s->pk >> 24);
        r[13] = (uint8_t)(s->pk >> 16);
        r[14] = (uint8_t)(s->pk >> 8);
        r[15] = (uint8_t)s->pk;
    }
    iob[0] = s->pres[3];
    iob[1] = s->pres[2];
    iob[2] = s->pres[1];
    bt_f6(s->mackey, s->nb, s->na, r, iob, b, a, chk);
    if (!bt_ct_eq(chk, eb, 16))
        return fail(h, c, 0x0B, "DHKey check failed", true);
    start_encryption(h, c, s->ltk);
}

void smp_pdu(struct bt_host *h, struct bt_conn *c, const uint8_t *d, size_t n)
{
    if (!n || !c->le)
        return;
    struct smp *s = S(c);
    uint8_t code = d[0];
    const uint8_t *p = d + 1;
    n--;
    if (code == SMP_FAILED) {
        if (smp_active(c)) {
            char m[64];
            snprintf(m, sizeof m, "device ended pairing (reason %#x)", n ? p[0] : 0);
            s->state = S_IDLE;
            wipe(s);
            host_pair_result(h, c, false, m);
        }
        return;
    }
    if (code == SMP_SEC_REQ) {
        if (!smp_active(c))
            host_security_request(h, c, n ? p[0] : 0);
        return;
    }
    if (code == SMP_KEYPRESS)
        return;
    if (code == SMP_PAIR_REQ) { /* we are central: a peripheral must not send this */
        uint8_t r = 0x07;      /* command not supported */
        send(h, c, SMP_FAILED, &r, 1);
        return;
    }
    switch (s->state) {
    case S_WAIT_RSP:
        if (code == SMP_PAIR_RSP)
            return on_response(h, c, p, n);
        break;
    case S_WAIT_PK:
        if (code == SMP_PUBKEY)
            return on_pubkey(h, c, p, n);
        break;
    case S_WAIT_CONFIRM:
        if (code == SMP_CONFIRM)
            return on_confirm(h, c, p, n);
        break;
    case S_WAIT_RANDOM:
        if (code == SMP_RANDOM)
            return on_random(h, c, p, n);
        break;
    case S_WAIT_DHCHECK:
        if (code == SMP_DHCHECK)
            return on_dhcheck(h, c, p, n);
        break;
    case S_WAIT_ENC:  /* key PDUs can overtake our Encryption Change event */
    case S_WAIT_KEYS:
        if (code == SMP_ENC_INFO && n == 16 && !s->sc) {
            memcpy(s->peer_ltk, p, 16);
            s->got |= 1;
        } else if (code == SMP_CENTRAL_ID && n == 10 && !s->sc) {
            s->peer_ediv = bt_get16(p);
            memcpy(s->peer_rand, p + 2, 8);
            s->got |= 2;
        } else if (code == SMP_ID_INFO && n == 16) {
            memcpy(s->peer_irk, p, 16);
            s->got |= 4;
        } else if (code == SMP_ID_ADDR && n == 7) {
            s->peer_id_type = p[0];
            memcpy(s->peer_id.b, p + 1, 6);
            s->got |= 8;
        } else if (code == SMP_SIGN_INFO && n == 16) {
            /* not requested; ignored */
        } else {
            break;
        }
        if (s->state == S_WAIT_KEYS)
            finish(h, c);
        return;
    default:
        break;
    }
    if (smp_active(c))
        fail(h, c, 0x08, "unexpected SMP command", true);
}
