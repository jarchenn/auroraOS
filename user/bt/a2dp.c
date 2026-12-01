/* A2DP source (2.2): AVDTP 1.3 signalling and the media channel, with SBC
 * as the only codec (A2DP 1.3, AVDTP 1.3).
 *
 * Both roles of the signalling procedures are here:
 *  - initiator (INT), the usual case: after the link is encrypted we open
 *    the signalling channel (L2CAP PSM 0x19) and run DISCOVER ->
 *    GET_CAPABILITIES (per candidate sink endpoint) -> SET_CONFIGURATION ->
 *    OPEN, then open the second channel to PSM 0x19, the media channel.
 *    START and SUSPEND follow the audio service (bt_host_audio_start/
 *    suspend); CLOSE and ABORT end the stream.
 *  - acceptor (ACP): a sink that connects to us may run the same
 *    procedures against our one endpoint (SEID 1, audio source, SBC); we
 *    answer DISCOVER, GET_(ALL_)CAPABILITIES, SET_CONFIGURATION,
 *    GET_CONFIGURATION, OPEN, START, SUSPEND, CLOSE, ABORT and DELAYREPORT.
 *
 * Every field comes from the peer and is checked: lengths of the
 * capability lists and their elements, SEIDs, the transaction label of a
 * response, the state a command is legal in. Fragmented signalling packets
 * are not reassembled (ours and the answers to ours fit one L2CAP frame);
 * a fragmented command is answered with a general reject. A command we sent
 * that gets no answer in AVDTP_TIMEOUT_MS ends the stream. */
#include "host.h"

enum {
    A_IDLE = 0,
    A_SIG_CONNECTING, /* L2CAP signalling channel being opened by us */
    A_DISCOVER,       /* DISCOVER sent */
    A_GETCAP,         /* GET_CAPABILITIES sent for seps[sep_cur] */
    A_SETCONF,        /* SET_CONFIGURATION sent */
    A_OPENING,        /* OPEN sent */
    A_MEDIA,          /* opening the media channel (ours, or waiting for the sink's after its OPEN) */
    A_OPEN,           /* configured and open: ready to stream */
    A_STARTING,       /* START sent */
    A_STREAMING,
    A_SUSPENDING,     /* SUSPEND sent */
    A_CLOSING,        /* CLOSE sent */
    A_ACP_CONFIGURED, /* the sink configured our endpoint (we are ACP) and has not opened it yet */
    A_FAILED,
};

static const char *const names[] = { "idle", "connecting", "discover", "capabilities", "configuring", "opening",
                                     "media", "open", "starting", "streaming", "suspending", "closing",
                                     "configured", "failed" };

#define SIG_DISCOVER 0x01
#define SIG_GET_CAPS 0x02
#define SIG_SET_CONF 0x03
#define SIG_GET_CONF 0x04
#define SIG_RECONF 0x05
#define SIG_OPEN 0x06
#define SIG_START 0x07
#define SIG_CLOSE 0x08
#define SIG_SUSPEND 0x09
#define SIG_ABORT 0x0A
#define SIG_SECURITY 0x0B
#define SIG_GET_ALL_CAPS 0x0C
#define SIG_DELAY 0x0D

#define MSG_CMD 0
#define MSG_GENERAL_REJECT 1
#define MSG_ACCEPT 2
#define MSG_REJECT 3

#define CAT_MEDIA_TRANSPORT 0x01
#define CAT_MEDIA_CODEC 0x07
#define CAT_DELAY_REPORTING 0x08

#define ERR_BAD_ACP_SEID 0x12
#define ERR_SEP_IN_USE 0x13
#define ERR_BAD_SERV_CATEGORY 0x17
#define ERR_BAD_PAYLOAD 0x18
#define ERR_NOT_SUPPORTED 0x19
#define ERR_BAD_STATE 0x31
#define ERR_UNSUPPORTED_CONFIG 0x29

#define OUR_SEID 1
#define AVDTP_TIMEOUT_MS 5000
#define MAX_BITPOOL 53 /* the highest "high quality" bitpool A2DP 1.3 table 4.7 lists for 48 kHz joint stereo */

/* Our endpoint's SBC capabilities: 48 kHz; joint stereo and stereo; 16, 12,
 * 8 and 4 blocks; 8 subbands; loudness and SNR; bitpool 2..53. The mixer
 * runs at 48 kHz and there is no resampler, so 48 kHz is the only rate. */
static const uint8_t our_sbc_caps[4] = { 0x10 | 0x02 | 0x01, 0xF0 | 0x04 | 0x03, 2, MAX_BITPOOL };

const char *a2dp_state_name(const struct bt_conn *c) { return names[c->a2dp.state % (sizeof names / sizeof *names)]; }
bool a2dp_is_open(const struct bt_conn *c) { return c->a2dp.state >= A_OPEN && c->a2dp.state <= A_SUSPENDING; }
bool a2dp_is_streaming(const struct bt_conn *c) { return c->a2dp.state == A_STREAMING; }

static void set_state(struct bt_host *h, struct bt_conn *c, uint8_t st)
{
    if (c->a2dp.state != st)
        bt_log(h, BT_LOG_DEBUG, "a2dp: %s -> %s", names[c->a2dp.state], names[st]);
    c->a2dp.state = st;
    c->a2dp.since_ms = bt_now(h);
}

static void sig_send(struct bt_host *h, struct bt_conn *c, uint8_t label, uint8_t msg, uint8_t sig, const uint8_t *p,
                     size_t n)
{
    struct bt_chan *ch = l2cap_chan_lcid(c, c->a2dp.sig_lcid);
    if (!ch || ch->state != 3 || n > 60)
        return;
    uint8_t b[64];
    b[0] = (uint8_t)(label << 4 | 0 << 2 | msg); /* single packet */
    b[1] = sig & 0x3F;
    memcpy(b + 2, p, n);
    l2cap_send(h, c, ch->rcid, b, n + 2);
}

static void command(struct bt_host *h, struct bt_conn *c, uint8_t sig, const uint8_t *p, size_t n)
{
    uint8_t label = c->a2dp.label;
    c->a2dp.label = (uint8_t)((label + 1) & 0x0F);
    c->a2dp.wait_sig = sig;
    c->a2dp.wait_label = label;
    c->a2dp.wait_ms = bt_now(h);
    sig_send(h, c, label, MSG_CMD, sig, p, n);
}

static void fail(struct bt_host *h, struct bt_conn *c, const char *why)
{
    snprintf(c->a2dp.error, sizeof c->a2dp.error, "%s", why);
    bt_log(h, BT_LOG_WARN, "a2dp: %s", why);
    bool was_open = a2dp_is_open(c);
    set_state(h, c, A_FAILED);
    c->a2dp.wait_sig = 0;
    struct bt_chan *m = l2cap_chan_lcid(c, c->a2dp.media_lcid), *s = l2cap_chan_lcid(c, c->a2dp.sig_lcid);
    c->a2dp.media_lcid = c->a2dp.sig_lcid = 0; /* first, so the close callbacks see nothing of ours */
    if (m)
        l2cap_close(h, c, m);
    if (s)
        l2cap_close(h, c, s);
    if (was_open)
        host_audio_event(h, c, BT_AUDIO_GONE, 0);
    host_audio_failed(h, c, why);
}

void a2dp_connect(struct bt_host *h, struct bt_conn *c)
{
    if (c->a2dp.state != A_IDLE && c->a2dp.state != A_FAILED)
        return;
    struct bt_chan *sig = c->a2dp.sig_lcid ? l2cap_chan_lcid(c, c->a2dp.sig_lcid) : NULL;
    if (sig && sig->state == 3) { /* the sink opened signalling but stays quiet: take the lead */
        c->a2dp.initiator = true;
        set_state(h, c, A_DISCOVER);
        command(h, c, SIG_DISCOVER, NULL, 0);
        return;
    }
    struct bt_chan *ch = l2cap_connect(h, c, PSM_AVDTP);
    if (!ch) {
        fail(h, c, "no L2CAP channel for AVDTP");
        return;
    }
    c->a2dp.initiator = true;
    c->a2dp.sig_lcid = ch->lcid;
    c->a2dp.media_lcid = 0;
    c->a2dp.error[0] = 0;
    set_state(h, c, A_SIG_CONNECTING);
}

static void open_media(struct bt_host *h, struct bt_conn *c)
{
    struct bt_chan *ch = l2cap_connect(h, c, PSM_AVDTP);
    if (!ch) {
        fail(h, c, "no L2CAP channel for the media transport");
        return;
    }
    c->a2dp.media_lcid = ch->lcid;
    set_state(h, c, A_MEDIA);
}

void a2dp_chan_open(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch)
{
    struct bt_a2dp *a = &c->a2dp;
    if (!a->sig_lcid || (ch->lcid == a->sig_lcid && ch->incoming && a->state == A_IDLE)) {
        /* the sink opened signalling: it will be the initiator */
        a->sig_lcid = ch->lcid;
        a->initiator = false;
        set_state(h, c, A_IDLE);
        return;
    }
    if (ch->lcid == a->sig_lcid) {
        if (a->state == A_SIG_CONNECTING) {
            set_state(h, c, A_DISCOVER);
            command(h, c, SIG_DISCOVER, NULL, 0);
        }
        return;
    }
    /* a second channel to PSM 0x19: the media transport */
    if (a->state != A_MEDIA && a->state != A_OPENING && a->state != A_ACP_CONFIGURED) {
        bt_log(h, BT_LOG_WARN, "a2dp: unexpected AVDTP channel in state %s; closing it", names[a->state]);
        l2cap_close(h, c, ch);
        return;
    }
    a->media_lcid = ch->lcid;
    a->media_mtu = ch->rmtu;
    a->seq = 0;
    a->ts = 0;
    set_state(h, c, A_OPEN);
    host_audio_ready(h, c);
}

void a2dp_chan_closed(struct bt_host *h, struct bt_conn *c, struct bt_chan *ch)
{
    struct bt_a2dp *a = &c->a2dp;
    if (ch->lcid == a->media_lcid) {
        a->media_lcid = 0;
        bool was = a2dp_is_open(c);
        if (a->state != A_FAILED)
            set_state(h, c, A_IDLE);
        if (was)
            host_audio_event(h, c, BT_AUDIO_GONE, 0);
    } else if (ch->lcid == a->sig_lcid) {
        a->sig_lcid = 0;
        bool was = a2dp_is_open(c);
        struct bt_chan *m = l2cap_chan_lcid(c, a->media_lcid);
        if (m)
            l2cap_close(h, c, m);
        a->media_lcid = 0;
        if (a->state == A_SIG_CONNECTING)
            snprintf(a->error, sizeof a->error, "the device refused AVDTP");
        set_state(h, c, A_IDLE);
        a->wait_sig = 0;
        if (was)
            host_audio_event(h, c, BT_AUDIO_GONE, 0);
    }
}

/* ---- capabilities ----------------------------------------------------------------- */

int a2dp_find_sbc(const uint8_t *caps, size_t n, uint8_t ie[4])
{
    size_t off = 0;
    int found = -1;
    while (off + 2 <= n) {
        uint8_t cat = caps[off], losc = caps[off + 1];
        if (off + 2 + losc > n)
            return -1;
        const uint8_t *v = caps + off + 2;
        if (cat == CAT_MEDIA_CODEC) {
            if (losc >= 6 && (v[0] >> 4) == 0 /* audio */ && v[1] == 0x00 /* SBC */) {
                memcpy(ie, v + 2, 4);
                found = 0;
            }
        }
        off += 2 + (size_t)losc;
    }
    return off == n ? found : -1;
}

int a2dp_choose(const uint8_t caps[4], struct sbc_cfg *cfg, uint8_t ie[4])
{
    if (!(caps[0] & 0x10))
        return -1; /* no 48 kHz: the mixer cannot feed it (no resampler) */
    if (!(caps[1] & 0x04))
        return -2; /* no 8 subbands (A2DP makes them mandatory for sinks) */
    uint8_t mode = (caps[0] & 0x01) ? 0x01 : (caps[0] & 0x02) ? 0x02 : 0;
    if (!mode)
        return -3; /* mono or dual channel only */
    uint8_t blk = (caps[1] & 0x10) ? 0x10 : (caps[1] & 0x20) ? 0x20 : (caps[1] & 0x40) ? 0x40 : (caps[1] & 0x80) ? 0x80 : 0;
    uint8_t alloc = (caps[1] & 0x01) ? 0x01 : (caps[1] & 0x02) ? 0x02 : 0;
    if (!blk || !alloc)
        return -4;
    uint8_t minbp = caps[2] < 2 ? 2 : caps[2], maxbp = caps[3] > 250 ? 250 : caps[3];
    if (minbp > maxbp)
        return -5;
    uint8_t bp = maxbp < MAX_BITPOOL ? maxbp : MAX_BITPOOL;
    if (bp < minbp)
        bp = minbp;
    ie[0] = (uint8_t)(0x10 | mode);
    ie[1] = (uint8_t)(blk | 0x04 | alloc);
    ie[2] = minbp;
    ie[3] = bp;
    cfg->freq = SBC_FREQ_48000;
    cfg->mode = mode == 0x01 ? SBC_MODE_JOINT : SBC_MODE_STEREO;
    cfg->blocks = blk == 0x10 ? 16 : blk == 0x20 ? 12 : blk == 0x40 ? 8 : 4;
    cfg->subbands = 8;
    cfg->alloc = alloc == 0x01 ? SBC_ALLOC_LOUDNESS : SBC_ALLOC_SNR;
    cfg->bitpool = bp;
    return sbc_cfg_valid(cfg) ? 0 : -6;
}

/* A configuration the sink chose for our endpoint (ACP): exactly one value
 * in each field and within our capabilities. */
static int accept_config(const uint8_t ie[4], struct sbc_cfg *cfg)
{
    static const uint8_t one[9] = { 0, 1, 1, 0, 1, 0, 0, 0, 1 };
    uint8_t fs = ie[0] >> 4, cm = ie[0] & 0x0F, bl = ie[1] >> 4, sb = (ie[1] >> 2) & 3, al = ie[1] & 3;
    if (fs != 0x1 || (cm != 0x1 && cm != 0x2) || bl > 8 || !one[bl] || sb != 0x1 || (al != 1 && al != 2))
        return -1;
    cfg->freq = SBC_FREQ_48000;
    cfg->mode = cm == 0x1 ? SBC_MODE_JOINT : SBC_MODE_STEREO;
    cfg->blocks = bl == 1 ? 16 : bl == 2 ? 12 : bl == 4 ? 8 : 4;
    cfg->subbands = 8;
    cfg->alloc = al == 1 ? SBC_ALLOC_LOUDNESS : SBC_ALLOC_SNR;
    cfg->bitpool = ie[3] > MAX_BITPOOL ? MAX_BITPOOL : ie[3];
    if (ie[3] < 2 || ie[2] > ie[3] || ie[2] > MAX_BITPOOL)
        return -1;
    return sbc_cfg_valid(cfg) ? 0 : -1;
}

static void next_sep(struct bt_host *h, struct bt_conn *c)
{
    struct bt_a2dp *a = &c->a2dp;
    if (a->sep_cur >= a->nseps) {
        fail(h, c, "the device has no SBC sink endpoint we can use");
        return;
    }
    uint8_t p = (uint8_t)(a->seps[a->sep_cur] << 2);
    set_state(h, c, A_GETCAP);
    command(h, c, SIG_GET_CAPS, &p, 1);
}

static void set_configuration(struct bt_host *h, struct bt_conn *c)
{
    struct bt_a2dp *a = &c->a2dp;
    uint8_t p[2 + 2 + 8] = { (uint8_t)(a->rseid << 2), OUR_SEID << 2, CAT_MEDIA_TRANSPORT, 0, CAT_MEDIA_CODEC, 6,
                             0x00, 0x00 };
    memcpy(p + 8, a->cfg_ie, 4);
    set_state(h, c, A_SETCONF);
    command(h, c, SIG_SET_CONF, p, sizeof p);
}

/* ---- responses to our commands ------------------------------------------------------ */

static void response(struct bt_host *h, struct bt_conn *c, uint8_t label, uint8_t msg, uint8_t sig, const uint8_t *p,
                     size_t n)
{
    struct bt_a2dp *a = &c->a2dp;
    if (!a->wait_sig || label != a->wait_label || sig != a->wait_sig) {
        bt_log(h, BT_LOG_INFO, "a2dp: ignored a response (signal %#x, label %u) we did not wait for", sig, label);
        return;
    }
    a->wait_sig = 0;
    bool ok = msg == MSG_ACCEPT;
    switch (sig) {
    case SIG_DISCOVER:
        if (a->state != A_DISCOVER)
            return;
        if (!ok)
            return fail(h, c, "DISCOVER rejected");
        a->nseps = a->sep_cur = 0;
        for (size_t i = 0; i + 1 < n && a->nseps < 8; i += 2) {
            uint8_t seid = p[i] >> 2, in_use = (p[i] >> 1) & 1, media = p[i + 1] >> 4, tsep = (p[i + 1] >> 3) & 1;
            if (seid >= 1 && seid <= 0x3E && !in_use && media == 0 /* audio */ && tsep == 1 /* sink */)
                a->seps[a->nseps++] = seid;
        }
        if (!a->nseps)
            return fail(h, c, "the device has no free audio sink endpoint");
        next_sep(h, c);
        return;
    case SIG_GET_CAPS:
        if (a->state != A_GETCAP)
            return;
        if (ok && a2dp_find_sbc(p, n, a->caps) == 0 && a2dp_choose(a->caps, &a->cfg, a->cfg_ie) == 0) {
            a->rseid = a->seps[a->sep_cur];
            set_configuration(h, c);
            return;
        }
        a->sep_cur++;
        next_sep(h, c);
        return;
    case SIG_SET_CONF:
        if (a->state != A_SETCONF)
            return;
        if (!ok) {
            char m[48];
            snprintf(m, sizeof m, "SET_CONFIGURATION rejected (error %#x)", n >= 2 ? p[1] : 0);
            return fail(h, c, m);
        }
        {
            uint8_t q = (uint8_t)(a->rseid << 2);
            set_state(h, c, A_OPENING);
            command(h, c, SIG_OPEN, &q, 1);
        }
        return;
    case SIG_OPEN:
        if (a->state != A_OPENING)
            return;
        if (!ok)
            return fail(h, c, "OPEN rejected");
        open_media(h, c);
        return;
    case SIG_START:
        if (a->state != A_STARTING)
            return;
        if (!ok) {
            set_state(h, c, A_OPEN);
            bt_log(h, BT_LOG_WARN, "a2dp: START rejected (error %#x)", n >= 2 ? p[1] : 0);
            host_audio_event(h, c, BT_AUDIO_SUSPENDED, 0);
            return;
        }
        a->starts++;
        set_state(h, c, A_STREAMING);
        host_audio_event(h, c, BT_AUDIO_STARTED, 0);
        return;
    case SIG_SUSPEND:
        if (a->state != A_SUSPENDING)
            return;
        a->suspends++;
        set_state(h, c, A_OPEN); /* a rejected SUSPEND leaves nothing streaming either */
        host_audio_event(h, c, BT_AUDIO_SUSPENDED, 0);
        return;
    case SIG_CLOSE:
    case SIG_ABORT:
        fail(h, c, "stream closed");
        return;
    default:
        return;
    }
}

/* ---- commands from the sink (we are ACP for these) -------------------------------- */

static void reply(struct bt_host *h, struct bt_conn *c, uint8_t label, uint8_t sig, const uint8_t *p, size_t n)
{
    sig_send(h, c, label, MSG_ACCEPT, sig, p, n);
}

static void reject(struct bt_host *h, struct bt_conn *c, uint8_t label, uint8_t sig, uint8_t cat, uint8_t err)
{
    uint8_t p[2] = { cat, err };
    bool with_cat = sig == SIG_SET_CONF || sig == SIG_RECONF;
    bool with_seid = sig == SIG_START || sig == SIG_SUSPEND;
    if (with_cat)
        sig_send(h, c, label, MSG_REJECT, sig, p, 2);
    else if (with_seid)
        sig_send(h, c, label, MSG_REJECT, sig, p, 2); /* first SEID, error */
    else
        sig_send(h, c, label, MSG_REJECT, sig, p + 1, 1);
}

static uint8_t seid_of(const uint8_t *p, size_t n) { return n ? (uint8_t)(p[0] >> 2) : 0; }

static void incoming(struct bt_host *h, struct bt_conn *c, uint8_t label, uint8_t sig, const uint8_t *p, size_t n)
{
    struct bt_a2dp *a = &c->a2dp;
    switch (sig) {
    case SIG_DISCOVER: {
        bool used = a->state >= A_SETCONF && a->state != A_FAILED;
        uint8_t r[2] = { (uint8_t)(OUR_SEID << 2 | (used ? 2 : 0)), 0x00 /* audio, TSEP source */ };
        reply(h, c, label, sig, r, 2);
        return;
    }
    case SIG_GET_CAPS:
    case SIG_GET_ALL_CAPS: {
        if (seid_of(p, n) != OUR_SEID)
            return reject(h, c, label, sig, 0, ERR_BAD_ACP_SEID);
        uint8_t r[2 + 8] = { CAT_MEDIA_TRANSPORT, 0, CAT_MEDIA_CODEC, 6, 0x00, 0x00 };
        memcpy(r + 6, our_sbc_caps, 4);
        reply(h, c, label, sig, r, sizeof r);
        return;
    }
    case SIG_SET_CONF: {
        if (n < 2 || seid_of(p, n) != OUR_SEID)
            return reject(h, c, label, sig, 0, ERR_BAD_ACP_SEID);
        if (a->state != A_IDLE && a->state != A_FAILED && a->state != A_ACP_CONFIGURED)
            return reject(h, c, label, sig, 0, ERR_SEP_IN_USE);
        uint8_t ie[4];
        struct sbc_cfg cfg;
        if (a2dp_find_sbc(p + 2, n - 2, ie) != 0)
            return reject(h, c, label, sig, CAT_MEDIA_CODEC, ERR_BAD_PAYLOAD);
        if (accept_config(ie, &cfg) != 0)
            return reject(h, c, label, sig, CAT_MEDIA_CODEC, ERR_UNSUPPORTED_CONFIG);
        a->rseid = p[1] >> 2;
        a->cfg = cfg;
        memcpy(a->cfg_ie, ie, 4);
        a->wait_sig = 0; /* the sink took the lead: drop our own procedure */
        a->initiator = false;
        set_state(h, c, A_ACP_CONFIGURED);
        reply(h, c, label, sig, NULL, 0);
        return;
    }
    case SIG_GET_CONF: {
        if (seid_of(p, n) != OUR_SEID || a->state < A_SETCONF || a->state == A_FAILED)
            return reject(h, c, label, sig, 0, ERR_BAD_ACP_SEID);
        uint8_t r[2 + 8] = { CAT_MEDIA_TRANSPORT, 0, CAT_MEDIA_CODEC, 6, 0x00, 0x00 };
        memcpy(r + 6, a->cfg_ie, 4);
        reply(h, c, label, sig, r, sizeof r);
        return;
    }
    case SIG_OPEN:
        if (seid_of(p, n) != OUR_SEID)
            return reject(h, c, label, sig, 0, ERR_BAD_ACP_SEID);
        if (a->state != A_ACP_CONFIGURED)
            return reject(h, c, label, sig, 0, ERR_BAD_STATE);
        reply(h, c, label, sig, NULL, 0);
        set_state(h, c, A_MEDIA); /* the sink opens the media channel */
        return;
    case SIG_START:
        if (seid_of(p, n) != OUR_SEID)
            return reject(h, c, label, sig, (uint8_t)(seid_of(p, n) << 2), ERR_BAD_ACP_SEID);
        if (a->state != A_OPEN && a->state != A_STARTING)
            return reject(h, c, label, sig, OUR_SEID << 2, ERR_BAD_STATE);
        reply(h, c, label, sig, NULL, 0);
        if (a->state == A_STARTING)
            a->wait_sig = 0;
        a->starts++;
        set_state(h, c, A_STREAMING);
        host_audio_event(h, c, BT_AUDIO_STARTED, 0);
        return;
    case SIG_SUSPEND:
        if (seid_of(p, n) != OUR_SEID)
            return reject(h, c, label, sig, (uint8_t)(seid_of(p, n) << 2), ERR_BAD_ACP_SEID);
        if (a->state != A_STREAMING && a->state != A_SUSPENDING)
            return reject(h, c, label, sig, OUR_SEID << 2, ERR_BAD_STATE);
        reply(h, c, label, sig, NULL, 0);
        if (a->state == A_SUSPENDING)
            a->wait_sig = 0;
        a->suspends++;
        set_state(h, c, A_OPEN);
        host_audio_event(h, c, BT_AUDIO_SUSPENDED, 0);
        return;
    case SIG_CLOSE:
    case SIG_ABORT:
        if (sig == SIG_CLOSE && seid_of(p, n) != OUR_SEID)
            return reject(h, c, label, sig, 0, ERR_BAD_ACP_SEID);
        reply(h, c, label, sig, NULL, 0);
        {
            bool was = a2dp_is_open(c);
            struct bt_chan *m = l2cap_chan_lcid(c, a->media_lcid);
            a->media_lcid = 0;
            if (m)
                l2cap_close(h, c, m);
            a->wait_sig = 0;
            set_state(h, c, A_IDLE);
            if (was)
                host_audio_event(h, c, BT_AUDIO_GONE, 0);
        }
        return;
    case SIG_DELAY:
        if (n >= 3 && seid_of(p, n) == OUR_SEID) {
            a->delay_tenths_ms = (uint16_t)(p[1] << 8 | p[2]);
            reply(h, c, label, sig, NULL, 0);
        } else {
            reject(h, c, label, sig, 0, ERR_BAD_ACP_SEID);
        }
        return;
    case SIG_RECONF:
    case SIG_SECURITY:
        reject(h, c, label, sig, 0, ERR_NOT_SUPPORTED);
        return;
    default: { /* unknown signal: general reject (AVDTP 1.3, 8.18) */
        uint8_t hdr = 0;
        sig_send(h, c, label, MSG_GENERAL_REJECT, sig, &hdr, 0);
        return;
    }
    }
}

void a2dp_sig(struct bt_host *h, struct bt_conn *c, const uint8_t *d, size_t n)
{
    if (n < 2)
        return;
    uint8_t label = d[0] >> 4, type = (d[0] >> 2) & 3, msg = d[0] & 3, sig = d[1] & 0x3F;
    if (type != 0) { /* start/continue/end packets: not reassembled */
        if (type == 1 && msg == MSG_CMD && n >= 3)
            sig_send(h, c, label, MSG_GENERAL_REJECT, d[2] & 0x3F, NULL, 0);
        bt_log(h, BT_LOG_INFO, "a2dp: fragmented signalling packet ignored");
        return;
    }
    if (msg == MSG_CMD)
        incoming(h, c, label, sig, d + 2, n - 2);
    else if (msg == MSG_GENERAL_REJECT)
        response(h, c, label, MSG_REJECT, sig, NULL, 0);
    else
        response(h, c, label, msg, sig, d + 2, n - 2);
}

void a2dp_tick(struct bt_host *h, struct bt_conn *c)
{
    struct bt_a2dp *a = &c->a2dp;
    uint64_t now = bt_now(h);
    if (a->wait_sig && now - a->wait_ms > AVDTP_TIMEOUT_MS) {
        char m[48];
        snprintf(m, sizeof m, "no answer to AVDTP signal %#x", a->wait_sig);
        a->wait_sig = 0;
        fail(h, c, m);
        return;
    }
    if ((a->state == A_MEDIA || a->state == A_SIG_CONNECTING) && now - a->since_ms > 2 * AVDTP_TIMEOUT_MS)
        fail(h, c, a->state == A_MEDIA ? "the media channel did not open" : "the signalling channel did not open");
}

int a2dp_start(struct bt_host *h, struct bt_conn *c)
{
    struct bt_a2dp *a = &c->a2dp;
    if (a->state == A_STREAMING || a->state == A_STARTING)
        return 0;
    if (a->state != A_OPEN || a->wait_sig)
        return a->state == A_SUSPENDING ? 0 : -1;
    uint8_t p = (uint8_t)(a->rseid << 2);
    set_state(h, c, A_STARTING);
    command(h, c, SIG_START, &p, 1);
    return 0;
}

int a2dp_suspend(struct bt_host *h, struct bt_conn *c)
{
    struct bt_a2dp *a = &c->a2dp;
    if (a->state == A_OPEN || a->state == A_SUSPENDING)
        return 0;
    if (a->state != A_STREAMING || a->wait_sig)
        return -1;
    uint8_t p = (uint8_t)(a->rseid << 2);
    set_state(h, c, A_SUSPENDING);
    command(h, c, SIG_SUSPEND, &p, 1);
    return 0;
}
