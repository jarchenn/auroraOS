/* 2.1: a fake controller for the Bluetooth host tests and fuzz targets.
 *
 * Implements struct bt_platform: HCI commands (control transfers) and ACL
 * packets (bulk OUT) are captured; tests answer them with synthesized
 * events and ACL data. fx_power_on() runs the HCI initialisation with
 * Command Complete events like a CSR8510 (27-byte LE buffers). Header-only
 * so each test and harness gets its own copy. */
#ifndef AURORA_BT_FIXTURE_H
#define AURORA_BT_FIXTURE_H
#include "host.h"
#include <stdio.h>
#include <stdlib.h>

#define FX_MAX 512
struct fx {
    struct bt_host h;
    uint64_t now;
    /* captured commands */
    uint8_t cmd[FX_MAX][260];
    uint16_t cmdlen[FX_MAX];
    int ncmd;
    int outstanding;      /* commands sent but not completed (flow control check) */
    int max_outstanding;
    /* captured ACL packets (whole HCI ACL packets) */
    uint8_t acl[FX_MAX][1100];
    uint16_t acllen[FX_MAX];
    int nacl, acl_read;
    /* injected input events */
    struct aurora_input_event in[256];
    int nin;
    char notes[64][200];
    int nnotes;
    struct bt_bond saved[BT_MAX_BONDS];
    int saves;
    uint32_t rnd;
    int resets;
    int audio_ev[64], audio_arg[64], naudio; /* 2.2 */
    bool quiet;
    /* vendor control replies (MediaTek tests) */
    int (*vendor)(struct fx *f, uint8_t reqtype, uint8_t req, uint16_t value, uint16_t index, uint8_t *data,
                  uint16_t len, int *actual);
};

static struct fx *FX;

static int fx_control(void *ctx, uint8_t reqtype, uint8_t req, uint16_t value, uint16_t index, uint8_t *data,
                      uint16_t len, int *actual)
{
    struct fx *f = ctx;
    if (reqtype == 0x20 && req == 0 && !(len >= 2 && bt_get16(data) == 0xFC6F)) {
        if (f->ncmd < FX_MAX && len <= 260) {
            memcpy(f->cmd[f->ncmd], data, len);
            f->cmdlen[f->ncmd++] = len;
        }
        f->outstanding++;
        if (f->outstanding > f->max_outstanding)
            f->max_outstanding = f->outstanding;
        if (actual)
            *actual = len;
        return 0;
    }
    if (f->vendor)
        return f->vendor(f, reqtype, req, value, index, data, len, actual);
    return -1;
}

static int fx_bulk(void *ctx, const uint8_t *d, size_t n)
{
    struct fx *f = ctx;
    if (f->nacl < FX_MAX && n <= 1100) {
        memcpy(f->acl[f->nacl], d, n);
        f->acllen[f->nacl++] = (uint16_t)n;
    }
    return 0;
}

static uint64_t fx_now(void *ctx) { return ((struct fx *)ctx)->now; }
static void fx_sleep(void *ctx, unsigned ms) { ((struct fx *)ctx)->now += ms; }
static void fx_random(void *ctx, uint8_t *b, size_t n)
{
    struct fx *f = ctx;
    for (size_t i = 0; i < n; i++) {
        f->rnd = f->rnd * 1103515245u + 12345u;
        b[i] = (uint8_t)(f->rnd >> 16);
    }
}
static void fx_input(void *ctx, const struct aurora_input_event *ev, int n)
{
    struct fx *f = ctx;
    for (int i = 0; i < n && f->nin < 256; i++)
        f->in[f->nin++] = ev[i];
}
static void fx_log(void *ctx, int level, const char *m)
{
    struct fx *f = ctx;
    if (!f->quiet && level >= BT_LOG_WARN)
        fprintf(stderr, "    [bt log] %s\n", m);
}
static void fx_notify(void *ctx, const char *line)
{
    struct fx *f = ctx;
    if (f->nnotes < 64)
        snprintf(f->notes[f->nnotes++], 200, "%s", line);
}
static bool fx_save(void *ctx, const struct bt_bond *b, int n)
{
    struct fx *f = ctx;
    memcpy(f->saved, b, sizeof(struct bt_bond) * (size_t)(n > BT_MAX_BONDS ? BT_MAX_BONDS : n));
    f->saves++;
    return true;
}
/* 2.2: audio events from the host */
static void fx_audio(void *ctx, int ev, int arg, const char *addr, const char *name)
{
    struct fx *f = ctx;
    (void)addr;
    (void)name;
    if (f->naudio < 64) {
        f->audio_ev[f->naudio] = ev;
        f->audio_arg[f->naudio++] = arg;
    }
}

static int fx_reset(void *ctx)
{
    ((struct fx *)ctx)->resets++;
    return 0;
}

static void fx_init(struct fx *f, uint16_t vid, uint16_t pid)
{
    memset(f, 0, sizeof *f);
    FX = f;
    f->rnd = 12345;
    f->now = 1000;
    struct bt_platform pf = { f, fx_control, fx_bulk, fx_now, fx_sleep, fx_random, fx_input, fx_log,
                              fx_notify, fx_save, NULL, fx_reset, fx_audio };
    bt_host_init(&f->h, &pf, vid, pid);
}

static void fx_event(struct fx *f, const uint8_t *ev, size_t n) { bt_host_usb_in(&f->h, BT_REC_EVENT, ev, n); }

/* Command Complete for the oldest outstanding command (credits 1). */
static void fx_complete(struct fx *f, uint16_t op, const uint8_t *ret, size_t n)
{
    uint8_t ev[260] = { 0x0E, (uint8_t)(3 + n), 1 };
    bt_put16(ev + 3, op);
    memcpy(ev + 5, ret, n);
    if (f->outstanding)
        f->outstanding--;
    fx_event(f, ev, 5 + n);
}

static void fx_status(struct fx *f, uint16_t op, uint8_t st)
{
    uint8_t ev[6] = { 0x0F, 4, st, 1 };
    bt_put16(ev + 4, op);
    if (f->outstanding)
        f->outstanding--;
    fx_event(f, ev, 6);
}

static uint16_t fx_cmd_op(struct fx *f, int i) { return bt_get16(f->cmd[i]); }

/* Answers captured command i with a success. */
static void fx_answer_one(struct fx *f, int i)
{
    {
        uint16_t op = fx_cmd_op(f, i);
        uint8_t r[16] = { 0 };
        size_t n = 1;
        switch (op) {
        case 0x1001: r[1] = 6; bt_put16(r + 5, 10); n = 9; break;
        case 0x1009: memcpy(r + 1, "\x13\x71\xDA\x7D\x1A\x00", 6); n = 7; break;
        case 0x1005: bt_put16(r + 1, 1021); r[3] = 0; bt_put16(r + 4, 8); n = 8; break;
        case 0x2002: bt_put16(r + 1, 27); r[3] = 8; n = 4; break;
        default: break;
        }
        if (op == 0x0401 || op == 0x0405 || op == 0x0406 || op == 0x200D || op == 0x2019 || op == 0x0411 ||
            op == 0x0413 || op == 0x2013 || op == 0x0409)
            fx_status(f, op, 0);
        else
            fx_complete(f, op, r, n);
    }
}

/* Answers every captured command from index *from on with a success. */
static void fx_answer_all(struct fx *f, int *from)
{
    while (*from < f->ncmd)
        fx_answer_one(f, (*from)++);
}

static int fx_cmd_from;
static void fx_power_on(struct fx *f)
{
    bt_host_power(&f->h, true);
    fx_cmd_from = 0;
    for (int k = 0; k < 40 && f->h.state != BT_ON; k++)
        fx_answer_all(f, &fx_cmd_from);
    fx_answer_all(f, &fx_cmd_from);
}

static bool fx_noted(struct fx *f, const char *prefix)
{
    for (int i = 0; i < f->nnotes; i++)
        if (!strncmp(f->notes[i], prefix, strlen(prefix)))
            return true;
    return false;
}

/* LE Connection Complete as central for addr (HCI order). */
static void fx_le_connect(struct fx *f, uint16_t handle, const bt_addr_t *a, uint8_t type)
{
    uint8_t ev[21] = { 0x3E, 19, 0x01, 0x00 };
    bt_put16(ev + 4, handle);
    ev[6] = 0; /* central */
    ev[7] = type;
    memcpy(ev + 8, a->b, 6);
    bt_put16(ev + 14, 24);
    bt_put16(ev + 18, 200);
    fx_event(f, ev, sizeof ev);
}

/* Delivers an L2CAP frame from the peer on handle (fragmented to 27 bytes). */
static void fx_l2cap_in(struct fx *f, uint16_t handle, uint16_t cid, const uint8_t *p, size_t n)
{
    uint8_t frame[2100];
    bt_put16(frame, (uint16_t)n);
    bt_put16(frame + 2, cid);
    memcpy(frame + 4, p, n);
    size_t total = n + 4, off = 0;
    bool first = true;
    while (off < total) {
        size_t k = total - off > 27 ? 27 : total - off;
        uint8_t pkt[40];
        bt_put16(pkt, (uint16_t)(handle | (first ? 0x2000 : 0x1000)));
        bt_put16(pkt + 2, (uint16_t)k);
        memcpy(pkt + 4, frame + off, k);
        /* and split the ACL packet itself across two transfer records */
        size_t cut = (k + 4) / 2;
        bt_host_usb_in(&f->h, BT_REC_ACL, pkt, cut);
        bt_host_usb_in(&f->h, BT_REC_ACL, pkt + cut, k + 4 - cut);
        off += k;
        first = false;
    }
}

static void fx_nocp(struct fx *f, uint16_t handle, uint16_t n)
{
    uint8_t ev[7] = { 0x13, 5, 1 };
    bt_put16(ev + 3, handle);
    bt_put16(ev + 5, n);
    fx_event(f, ev, 7);
}

/* Reassembles the next L2CAP frame the host sent (any handle); returns its
 * payload length (-1 if none), cid in *cid. Also completes the packets. */
static int fx_l2cap_out(struct fx *f, uint16_t *cid, uint8_t *out, size_t cap)
{
    while (f->acl_read < f->nacl) {
        const uint8_t *p = f->acl[f->acl_read];
        uint16_t h = bt_get16(p) & 0x0FFF, pb = (bt_get16(p) >> 12) & 3, len = bt_get16(p + 2);
        if (pb == 1) { /* stray continuation */
            f->acl_read++;
            continue;
        }
        uint16_t need = bt_get16(p + 4) + 4;
        uint8_t frame[2100];
        size_t got = 0;
        int i = f->acl_read;
        while (got < need && i < f->nacl) {
            uint16_t l = bt_get16(f->acl[i] + 2);
            memcpy(frame + got, f->acl[i] + 4, l);
            got += l;
            i++;
        }
        if (got < need)
            return -1;
        int start = f->acl_read;
        f->acl_read = i;
        fx_nocp(f, h, (uint16_t)(i - start)); /* the controller "sent" them */
        (void)len;
        *cid = bt_get16(frame + 2);
        size_t n = need - 4;
        if (n > cap)
            n = cap;
        memcpy(out, frame + 4, n);
        return (int)n;
    }
    return -1;
}


#endif
