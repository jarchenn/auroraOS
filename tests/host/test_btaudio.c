/* 2.2: Bluetooth audio host tests: the SBC encoder (against values from the
 * independent Python reference, tools/sbc_ref.py), the AVDTP source as
 * initiator and as acceptor, AVRCP (absolute volume both ways, buttons,
 * unit info, wrong PIDs), the SDP server and the sink-record walker, and
 * the stream's media packets -- on the fake controller (bt_fixture.h). */
#include "harness.h"
#include "bt_fixture.h"
#include "sbc.h"

static struct fx F;

/* ---- SBC ------------------------------------------------------------------------- */

static uint64_t fnv1a64(const uint8_t *d, size_t n, uint64_t h)
{
    for (size_t i = 0; i < n; i++)
        h = (h ^ d[i]) * 0x100000001B3ull;
    return h;
}

/* sbc_ref.test_signal(): triangle waves plus LCG noise */
static void test_signal(int16_t *out, int n)
{
    uint32_t seed = 1;
    for (int i = 0; i < n; i++) {
        seed = seed * 1103515245u + 12345u;
        int noise = (int)((seed >> 16) & 0x3FF) - 512;
        int tl = (i * 300) % 96000;
        tl = tl < 48000 ? tl : 96000 - tl;
        int tr = (i * 77) % 20000;
        tr = tr < 10000 ? tr : 20000 - tr;
        int l = (tl - 24000) + noise, r = (tr - 5000) * 3 - noise * 4;
        out[2 * i] = (int16_t)(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
        out[2 * i + 1] = (int16_t)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
    }
}

TEST(sbc_lengths_and_crc)
{
    struct sbc_cfg c = { SBC_FREQ_48000, 16, SBC_MODE_JOINT, SBC_ALLOC_LOUDNESS, 8, 51 };
    CHECK_EQ(sbc_frame_length(&c), 115);
    c.bitpool = 53;
    CHECK_EQ(sbc_frame_length(&c), 119);
    struct sbc_cfg s = { SBC_FREQ_48000, 8, SBC_MODE_STEREO, SBC_ALLOC_SNR, 8, 35 };
    CHECK_EQ(sbc_frame_length(&s), 47);
    struct sbc_cfg bad = c;
    bad.subbands = 4;
    CHECK(!sbc_cfg_valid(&bad));
    bad = c;
    bad.mode = SBC_MODE_MONO;
    CHECK(!sbc_cfg_valid(&bad));
    bad = c;
    bad.bitpool = 1;
    CHECK(!sbc_cfg_valid(&bad));
    bad = c;
    bad.blocks = 10;
    CHECK(!sbc_cfg_valid(&bad));
    /* CRC values from tools/sbc_ref.crc8 */
    static const uint8_t d[5] = { 0xBD, 0x33, 0x12, 0x34, 0x56 };
    CHECK_EQ(sbc_crc8(d, 40), 0x6a);
    CHECK_EQ(sbc_crc8(d, 37), 0x8a);
    uint8_t hdr[4] = { 0x9C, 0xFD, 0x33, 0 };
    struct sbc_cfg p;
    CHECK_EQ(sbc_parse_header(hdr, 4, &p), 115);
    CHECK(p.freq == SBC_FREQ_48000 && p.blocks == 16 && p.mode == SBC_MODE_JOINT && p.subbands == 8 && p.bitpool == 51);
    hdr[0] = 0x9D;
    CHECK_EQ(sbc_parse_header(hdr, 4, &p), -1);
}

TEST(sbc_matches_reference)
{
    /* fnv1a64 of Encoder(cfg).encode(test_signal(blocks*8*30)) in tools/sbc_ref.py */
    static const struct {
        uint8_t bitpool, mode, alloc, blocks;
        uint64_t fnv;
        size_t bytes;
    } v[] = {
        { 51, SBC_MODE_JOINT, SBC_ALLOC_LOUDNESS, 16, 0x70a5d78d0efa3742ull, 3450 },
        { 35, SBC_MODE_STEREO, SBC_ALLOC_SNR, 8, 0x5f49599ad0420e1dull, 1410 },
        { 2, SBC_MODE_JOINT, SBC_ALLOC_SNR, 4, 0x8d8574629a77f16cull, 420 },
        { 250, SBC_MODE_STEREO, SBC_ALLOC_LOUDNESS, 16, 0xda8d06765b93805cull, 15360 },
    };
    static int16_t pcm[16 * 8 * 30 * 2];
    static struct sbc_enc e;
    for (size_t k = 0; k < sizeof v / sizeof *v; k++) {
        struct sbc_cfg c = { SBC_FREQ_48000, v[k].blocks, v[k].mode, v[k].alloc, 8, v[k].bitpool };
        int n = v[k].blocks * 8 * 30;
        test_signal(pcm, n);
        sbc_enc_init(&e, &c);
        uint64_t h = 0xCBF29CE484222325ull;
        size_t total = 0;
        for (int f = 0; f < 30; f++) {
            uint8_t out[SBC_MAX_FRAME];
            int len = sbc_encode(&e, pcm + f * v[k].blocks * 8 * 2, out, sizeof out);
            CHECK_EQ(len, sbc_frame_length(&c));
            if (len <= 0)
                break;
            CHECK_EQ(out[0], 0x9C);
            h = fnv1a64(out, (size_t)len, h);
            total += (size_t)len;
        }
        CHECK_EQ(total, v[k].bytes);
        if (h != v[k].fnv)
            fprintf(stderr, "  case %zu: fnv %016llx, reference %016llx\n", k, (unsigned long long)h,
                    (unsigned long long)v[k].fnv);
        CHECK(h == v[k].fnv);
    }
    /* the first frame of sbc_ref.Encoder(Config()).encode(test_signal(512)) starts 9c fd 33 12 fe ec ab 9a */
    struct sbc_cfg c = { SBC_FREQ_48000, 16, SBC_MODE_JOINT, SBC_ALLOC_LOUDNESS, 8, 51 };
    test_signal(pcm, 128);
    sbc_enc_init(&e, &c);
    uint8_t out[SBC_MAX_FRAME];
    sbc_encode(&e, pcm, out, sizeof out);
    static const uint8_t head[8] = { 0x9c, 0xfd, 0x33, 0x12, 0xfe, 0xec, 0xab, 0x9a };
    CHECK(memcmp(out, head, 8) == 0);
    CHECK_EQ(sbc_encode(&e, pcm, out, 10), -1); /* no room */
}

TEST(sbc_bit_allocation)
{
    uint32_t seed = 7;
    for (int round = 0; round < 2000; round++) {
        uint8_t sf[2][8];
        for (int ch = 0; ch < 2; ch++)
            for (int sb = 0; sb < 8; sb++) {
                seed = seed * 1103515245u + 12345u;
                sf[ch][sb] = (uint8_t)((seed >> 16) % 16);
            }
        seed = seed * 1103515245u + 12345u;
        struct sbc_cfg c = { (uint8_t)(seed >> 20 & 3), 16, (uint8_t)(seed >> 22 & 1 ? SBC_MODE_JOINT : SBC_MODE_STEREO),
                             (uint8_t)(seed >> 23 & 1), 8, (uint8_t)(2 + (seed >> 24) % 120) };
        int bits[2][8], sum = 0, all16 = 1;
        sbc_bit_alloc(&c, (const uint8_t(*)[8])sf, bits);
        for (int ch = 0; ch < 2; ch++)
            for (int sb = 0; sb < 8; sb++) {
                CHECK(bits[ch][sb] >= 0 && bits[ch][sb] <= 16); /* 1 is possible: the last pass adds single bits */
                sum += bits[ch][sb];
                all16 &= bits[ch][sb] == 16;
            }
        CHECK(sum <= c.bitpool);
        if (sum != c.bitpool && !all16 && sum < c.bitpool - 1) {
            fprintf(stderr, "  bitpool %u, allocated %d\n", c.bitpool, sum);
            CHECK(0);
            break;
        }
    }
    /* silence: every scale factor 0, loudness gives bitneed -5 everywhere */
    struct sbc_cfg c = { SBC_FREQ_48000, 16, SBC_MODE_JOINT, SBC_ALLOC_LOUDNESS, 8, 53 };
    static struct sbc_enc e;
    sbc_enc_init(&e, &c);
    static int16_t zero[128 * 2];
    uint8_t out[SBC_MAX_FRAME];
    CHECK_EQ(sbc_encode(&e, zero, out, sizeof out), 119);
    int zsf = 1;
    for (int i = 0; i < 8; i++)
        zsf &= out[4 + 1 + i] == 0 || i == 0; /* after the join byte */
    CHECK(zsf);
    for (int v = 0; v <= 100; v++)
        CHECK_EQ(avrcp_to_vol(vol_to_avrcp(v)), v); /* the volume mapping round-trips */
    CHECK_EQ(vol_to_avrcp(100), 127);
    CHECK_EQ(vol_to_avrcp(0), 0);
}

/* ---- a classic audio link on the fake controller ------------------------------------ */

static const bt_addr_t SPKR = { { 0x01, 0xBB, 0xAA, 0x20, 0x1F, 0x00 } };
#define HANDLE 0x42

static struct bt_conn *audio_link(void)
{
    fx_init(&F, 0x0a12, 0x0001);
    F.quiet = true;
    fx_power_on(&F);
    struct bt_bond b;
    memset(&b, 0, sizeof b);
    b.valid = b.br = true;
    b.addr = SPKR;
    b.addr_type = BT_ADDR_BREDR;
    b.kind = BT_KIND_AUDIO;
    snprintf(b.name, sizeof b.name, "Speaker");
    memset(b.linkkey, 0x33, 16);
    bt_host_set_bonds(&F.h, &b, 1);
    F.h.autoc[0].want = false; /* no paging in these tests unless asked */
    /* the speaker connects to us: accepted, we authenticate, then encrypt */
    uint8_t req[12] = { 0x04, 10 };
    memcpy(req + 2, SPKR.b, 6);
    req[8] = 0x14;
    req[9] = 0x04;
    req[10] = 0x24;
    req[11] = 1;
    int n0 = F.ncmd;
    fx_event(&F, req, 12);
    CHECK_EQ(fx_cmd_op(&F, n0), 0x0409);
    fx_answer_all(&F, &fx_cmd_from);
    uint8_t cc[13] = { 0x03, 11, 0, HANDLE, 0x00 };
    memcpy(cc + 5, SPKR.b, 6);
    cc[11] = 1;
    n0 = F.ncmd;
    fx_event(&F, cc, 13);
    CHECK_EQ(fx_cmd_op(&F, n0), 0x0411); /* Authentication Requested: audio devices are authenticated by us */
    fx_answer_all(&F, &fx_cmd_from);
    uint8_t lkr[8] = { 0x17, 6 };
    memcpy(lkr + 2, SPKR.b, 6);
    n0 = F.ncmd;
    fx_event(&F, lkr, 8);
    CHECK_EQ(fx_cmd_op(&F, n0), 0x040B);
    fx_answer_all(&F, &fx_cmd_from);
    uint8_t ac[5] = { 0x06, 3, 0, HANDLE, 0 };
    n0 = F.ncmd;
    fx_event(&F, ac, 5);
    CHECK_EQ(fx_cmd_op(&F, n0), 0x0413); /* Set Connection Encryption */
    fx_answer_all(&F, &fx_cmd_from);
    uint8_t enc[6] = { 0x08, 4, 0, HANDLE, 0x00, 1 };
    fx_event(&F, enc, 6);
    struct bt_conn *c = host_conn(&F.h, HANDLE);
    CHECK(c && c->audio && c->encrypted);
    return c;
}

/* The fake sink's side of L2CAP: our channel ids start at 0x0070. */
static uint16_t next_sink_cid = 0x0070;
static uint8_t sig_ident = 0x50;

/* Answers the host's Connection Request (the next signalling frame) and the
 * configuration; returns the host's cid, our cid in *ours. */
static uint16_t sink_accept(uint16_t want_psm, uint16_t mtu, uint16_t *ours)
{
    uint8_t out[1100];
    uint16_t cid;
    int n = fx_l2cap_out(&F, &cid, out, sizeof out);
    CHECK(n >= 8 && cid == 1 && out[0] == 0x02);
    if (n < 8 || out[0] != 0x02)
        return 0;
    CHECK_EQ(bt_get16(out + 4), want_psm);
    uint16_t host_cid = bt_get16(out + 6), me = next_sink_cid++;
    uint8_t rsp[12] = { 0x03, out[1], 8, 0 };
    bt_put16(rsp + 4, me);
    bt_put16(rsp + 6, host_cid);
    fx_l2cap_in(&F, HANDLE, 1, rsp, 12);
    n = fx_l2cap_out(&F, &cid, out, sizeof out); /* the host's Configuration Request */
    CHECK(n >= 8 && out[0] == 0x04 && bt_get16(out + 4) == me);
    uint8_t cfr[10] = { 0x05, out[1], 6, 0 };
    bt_put16(cfr + 4, host_cid);
    fx_l2cap_in(&F, HANDLE, 1, cfr, 10);
    uint8_t cfq[12] = { 0x04, sig_ident++, 8, 0 };
    bt_put16(cfq + 4, host_cid);
    cfq[8] = 0x01;
    cfq[9] = 2;
    bt_put16(cfq + 10, mtu);
    fx_l2cap_in(&F, HANDLE, 1, cfq, 12);
    n = fx_l2cap_out(&F, &cid, out, sizeof out); /* its Configuration Response */
    CHECK(n >= 6 && out[0] == 0x05);
    *ours = me;
    return host_cid;
}

/* The sink opens a channel to us; returns the host's cid. */
static uint16_t sink_open(uint16_t psm, uint16_t *ours)
{
    uint16_t me = next_sink_cid++;
    uint8_t req[8] = { 0x02, sig_ident++, 4, 0 };
    bt_put16(req + 4, psm);
    bt_put16(req + 6, me);
    fx_l2cap_in(&F, HANDLE, 1, req, 8);
    uint8_t out[1100];
    uint16_t cid;
    int n = fx_l2cap_out(&F, &cid, out, sizeof out);
    CHECK(n >= 12 && out[0] == 0x03 && bt_get16(out + 8) == 0);
    uint16_t host_cid = bt_get16(out + 4);
    n = fx_l2cap_out(&F, &cid, out, sizeof out); /* host's Configuration Request */
    CHECK(n >= 4 && out[0] == 0x04);
    uint8_t cfr[10] = { 0x05, out[1], 6, 0 };
    bt_put16(cfr + 4, host_cid);
    fx_l2cap_in(&F, HANDLE, 1, cfr, 10);
    uint8_t cfq[12] = { 0x04, sig_ident++, 8, 0 };
    bt_put16(cfq + 4, host_cid);
    cfq[8] = 0x01;
    cfq[9] = 2;
    bt_put16(cfq + 10, 672);
    fx_l2cap_in(&F, HANDLE, 1, cfq, 12);
    n = fx_l2cap_out(&F, &cid, out, sizeof out);
    CHECK(n >= 6 && out[0] == 0x05);
    *ours = me;
    return host_cid;
}

/* Next frame the host sent on our channel `me`; length or -1. */
static int recv_on(uint16_t me, uint8_t *out, size_t cap)
{
    uint16_t cid;
    for (int i = 0; i < 8; i++) {
        int n = fx_l2cap_out(&F, &cid, out, cap);
        if (n < 0)
            return -1;
        if (cid == me)
            return n;
    }
    return -1;
}

static bool audio_event(int ev, int arg)
{
    for (int i = 0; i < F.naudio; i++)
        if (F.audio_ev[i] == ev && (arg < 0 || F.audio_arg[i] == arg))
            return true;
    return false;
}

static const uint8_t SINK_CAPS[] = { 0x01, 0x00, 0x07, 0x06, 0x00, 0x00, 0x3F, 0xFF, 0x02, 0x35 };

TEST(avdtp_source_initiator)
{
    struct bt_conn *c = audio_link();
    if (!c)
        return;
    /* the device opens nothing within 1.5 s: we set up the stream */
    F.now += 1600;
    bt_host_tick(&F.h);
    uint16_t sig, host_sig = sink_accept(PSM_AVDTP, 672, &sig);
    CHECK(host_sig != 0);
    uint8_t out[1100];
    int n = recv_on(sig, out, sizeof out);
    CHECK(n == 2 && (out[0] & 0x0F) == 0 && out[1] == 0x01); /* DISCOVER command */
    uint8_t label = out[0] >> 4;
    /* SEPs: 1 in use, 2 a source, 3 a video sink, 4 the audio sink */
    uint8_t d[2 + 8] = { (uint8_t)(label << 4 | 2), 0x01, 1 << 2 | 2, 0x08, 2 << 2, 0x00, 3 << 2, 0x18, 4 << 2, 0x08 };
    fx_l2cap_in(&F, HANDLE, host_sig, d, sizeof d);
    n = recv_on(sig, out, sizeof out);
    CHECK(n == 3 && out[1] == 0x02 && out[2] >> 2 == 4); /* GET_CAPABILITIES for SEID 4 only */
    /* a response with the wrong label is ignored */
    uint8_t wrong[2 + sizeof SINK_CAPS] = { (uint8_t)(((out[0] >> 4) + 1) << 4 | 2), 0x02 };
    memcpy(wrong + 2, SINK_CAPS, sizeof SINK_CAPS);
    fx_l2cap_in(&F, HANDLE, host_sig, wrong, sizeof wrong);
    CHECK_EQ(recv_on(sig, out + 600, 400), -1);
    uint8_t gc[2 + sizeof SINK_CAPS] = { (uint8_t)((out[0] & 0xF0) | 2), 0x02 };
    memcpy(gc + 2, SINK_CAPS, sizeof SINK_CAPS);
    fx_l2cap_in(&F, HANDLE, host_sig, gc, sizeof gc);
    n = recv_on(sig, out, sizeof out);
    /* SET_CONFIGURATION: ACP 4, INT 1, media transport, SBC 48 kHz joint, 16 blocks, 8 subbands, loudness, 2..53 */
    static const uint8_t want[] = { 0x03, 4 << 2, 1 << 2, 0x01, 0x00, 0x07, 0x06, 0x00, 0x00, 0x11, 0x15, 0x02, 0x35 };
    CHECK(n == (int)sizeof want + 1 && memcmp(out + 1, want, sizeof want) == 0);
    uint8_t acc[2] = { (uint8_t)((out[0] & 0xF0) | 2), 0x03 };
    fx_l2cap_in(&F, HANDLE, host_sig, acc, 2);
    n = recv_on(sig, out, sizeof out);
    CHECK(n == 3 && out[1] == 0x06 && out[2] >> 2 == 4); /* OPEN */
    acc[0] = (uint8_t)((out[0] & 0xF0) | 2);
    acc[1] = 0x06;
    fx_l2cap_in(&F, HANDLE, host_sig, acc, 2);
    uint16_t media, host_media = sink_accept(PSM_AVDTP, 895, &media); /* the media channel */
    CHECK(host_media != 0);
    CHECK(audio_event(BT_AUDIO_READY, -1));
    CHECK(fx_noted(&F, "connected 00:1F:20:AA:BB:01 audio br"));
    CHECK(bt_host_audio_conn(&F.h) == c);
    CHECK_EQ(c->a2dp.cfg.bitpool, 53);
    CHECK_EQ(bt_host_audio_frames_per_packet(&F.h), 7); /* (895 - 13) / 119 */
    /* the host also opens AVCTP; refuse it here (no AVRCP on this sink) */
    n = fx_l2cap_out(&F, &(uint16_t){ 0 }, out, sizeof out);
    CHECK(n >= 8 && out[0] == 0x02 && bt_get16(out + 4) == PSM_AVCTP);
    uint8_t refuse[12] = { 0x03, out[1], 8, 0, 0, 0, out[6], out[7], 0x02, 0, 0, 0 };
    fx_l2cap_in(&F, HANDLE, 1, refuse, 12);
    /* sending before START fails; START, accepted */
    uint8_t frames[7 * 119];
    memset(frames, 0x9C, sizeof frames);
    CHECK_EQ(bt_host_audio_send(&F.h, frames, 7, 119, 128), -1);
    CHECK_EQ(bt_host_audio_start(&F.h), 0);
    n = recv_on(sig, out, sizeof out);
    CHECK(n == 3 && out[1] == 0x07 && out[2] >> 2 == 4);
    acc[0] = (uint8_t)((out[0] & 0xF0) | 2);
    acc[1] = 0x07;
    fx_l2cap_in(&F, HANDLE, host_sig, acc, 2);
    CHECK(audio_event(BT_AUDIO_STARTED, -1) && bt_host_audio_streaming(&F.h));
    /* two media packets: RTP version 2, PT 96, consecutive sequence numbers, timestamps by 7 * 128 */
    CHECK_EQ(bt_host_audio_send(&F.h, frames, 7, 119, 128), 0);
    CHECK_EQ(bt_host_audio_send(&F.h, frames, 7, 119, 128), 0);
    CHECK_EQ(bt_host_audio_send(&F.h, frames, 8, 119, 128), -1); /* larger than the MTU */
    n = recv_on(media, out, sizeof out);
    CHECK(n == 13 + 7 * 119 && out[0] == 0x80 && out[1] == 0x60 && bt_get16(out + 2) == 0 && out[12] == 7);
    n = recv_on(media, out, sizeof out);
    CHECK(n == 13 + 7 * 119 && out[3] == 1 && out[7] == (uint8_t)(7 * 128) && out[6] == (uint8_t)((7 * 128) >> 8));
    /* SUSPEND, accepted */
    CHECK_EQ(bt_host_audio_suspend(&F.h), 0);
    n = recv_on(sig, out, sizeof out);
    CHECK(n == 3 && out[1] == 0x09);
    acc[0] = (uint8_t)((out[0] & 0xF0) | 2);
    acc[1] = 0x09;
    fx_l2cap_in(&F, HANDLE, host_sig, acc, 2);
    CHECK(audio_event(BT_AUDIO_SUSPENDED, -1) && !bt_host_audio_streaming(&F.h));
    /* START with no answer: after 5 s the stream is given up */
    CHECK_EQ(bt_host_audio_start(&F.h), 0);
    F.now += 5200;
    bt_host_tick(&F.h);
    CHECK(audio_event(BT_AUDIO_GONE, -1));
    CHECK(fx_noted(&F, "audio-failed"));
    fx_answer_all(&F, &fx_cmd_from); /* the Disconnect */
    /* the link drops: the bond is paged again (the user did not disconnect it) */
    F.h.autoc[0].want = true;
    uint8_t dc[6] = { 0x05, 4, 0, HANDLE, 0x00, 0x08 };
    fx_event(&F, dc, 6);
    F.now += 1500;
    int n0 = F.ncmd;
    bt_host_tick(&F.h);
    CHECK(F.ncmd > n0 && fx_cmd_op(&F, F.ncmd - 1) == 0x0405 && !memcmp(F.cmd[F.ncmd - 1] + 3, SPKR.b, 6));
}

TEST(avdtp_source_acceptor)
{
    struct bt_conn *c = audio_link();
    if (!c)
        return;
    uint16_t sig, host_sig = sink_open(PSM_AVDTP, &sig);
    uint8_t out[1100];
    /* DISCOVER: our one endpoint, SEID 1, audio source, free */
    uint8_t cmd[16] = { 0x30, 0x01 };
    fx_l2cap_in(&F, HANDLE, host_sig, cmd, 2);
    int n = recv_on(sig, out, sizeof out);
    CHECK(n == 4 && out[0] == 0x32 && out[1] == 0x01 && out[2] == (1 << 2) && out[3] == 0x00);
    /* GET_CAPABILITIES for a wrong SEID: rejected (BAD_ACP_SEID); for SEID 1: SBC, 48 kHz only */
    cmd[0] = 0x40;
    cmd[1] = 0x02;
    cmd[2] = 5 << 2;
    fx_l2cap_in(&F, HANDLE, host_sig, cmd, 3);
    n = recv_on(sig, out, sizeof out);
    CHECK(n == 3 && out[0] == 0x43 && out[2] == 0x12);
    cmd[2] = 1 << 2;
    fx_l2cap_in(&F, HANDLE, host_sig, cmd, 3);
    n = recv_on(sig, out, sizeof out);
    CHECK(n == 12 && out[0] == 0x42 && out[4] == 0x07 && out[8] == 0x13 && out[11] == 53);
    /* SET_CONFIGURATION at 44.1 kHz: refused (no resampler); at 48 kHz: accepted */
    uint8_t sc[2 + 2 + 2 + 8] = { 0x50, 0x03, 1 << 2, 9 << 2, 0x01, 0x00, 0x07, 0x06, 0x00, 0x00, 0x21, 0x15, 2, 40 };
    fx_l2cap_in(&F, HANDLE, host_sig, sc, sizeof sc);
    n = recv_on(sig, out, sizeof out);
    CHECK(n == 4 && out[0] == 0x53 && out[2] == 0x07 && out[3] == 0x29);
    sc[0] = 0x60;
    sc[10] = 0x11;
    fx_l2cap_in(&F, HANDLE, host_sig, sc, sizeof sc);
    n = recv_on(sig, out, sizeof out);
    CHECK(n == 2 && out[0] == 0x62);
    CHECK_EQ(c->a2dp.cfg.bitpool, 40);
    CHECK_EQ(c->a2dp.rseid, 9);
    /* START before OPEN: bad state */
    uint8_t st[3] = { 0x70, 0x07, 1 << 2 };
    fx_l2cap_in(&F, HANDLE, host_sig, st, 3);
    n = recv_on(sig, out, sizeof out);
    CHECK(n == 4 && out[0] == 0x73 && out[3] == 0x31);
    /* OPEN, then the sink opens the media channel */
    uint8_t op[3] = { 0x80, 0x06, 1 << 2 };
    fx_l2cap_in(&F, HANDLE, host_sig, op, 3);
    n = recv_on(sig, out, sizeof out);
    CHECK(n == 2 && out[0] == 0x82);
    uint16_t media;
    sink_open(PSM_AVDTP, &media);
    CHECK(audio_event(BT_AUDIO_READY, -1) && bt_host_audio_conn(&F.h) == c);
    /* the sink starts the stream */
    st[0] = 0x90;
    fx_l2cap_in(&F, HANDLE, host_sig, st, 3);
    n = recv_on(sig, out, sizeof out);
    CHECK(n == 2 && out[0] == 0x92);
    CHECK(bt_host_audio_streaming(&F.h));
    /* DELAYREPORT 150.0 ms; an unknown signal gets a general reject; fragmented packets are not reassembled */
    uint8_t dr[5] = { 0xA0, 0x0D, 1 << 2, 0x05, 0xDC };
    fx_l2cap_in(&F, HANDLE, host_sig, dr, 5);
    n = recv_on(sig, out, sizeof out);
    CHECK(n == 2 && out[0] == 0xA2);
    CHECK_EQ(c->a2dp.delay_tenths_ms, 1500);
    uint8_t unk[2] = { 0xB0, 0x2F };
    fx_l2cap_in(&F, HANDLE, host_sig, unk, 2);
    n = recv_on(sig, out, sizeof out);
    CHECK(n == 2 && out[0] == 0xB1 && out[1] == 0x2F);
    uint8_t frag[5] = { 0xC4, 2, 0x01, 1, 2 };
    fx_l2cap_in(&F, HANDLE, host_sig, frag, 5);
    n = recv_on(sig, out, sizeof out);
    CHECK(n == 2 && (out[0] & 3) == 1);
    /* SUSPEND, then CLOSE: the stream is gone */
    uint8_t su[3] = { 0xD0, 0x09, 1 << 2 };
    fx_l2cap_in(&F, HANDLE, host_sig, su, 3);
    n = recv_on(sig, out, sizeof out);
    CHECK(n == 2 && out[0] == 0xD2 && !bt_host_audio_streaming(&F.h));
    uint8_t cl[3] = { 0xE0, 0x08, 1 << 2 };
    fx_l2cap_in(&F, HANDLE, host_sig, cl, 3);
    n = recv_on(sig, out, sizeof out);
    CHECK(n == 2 && out[0] == 0xE2);
    CHECK(audio_event(BT_AUDIO_GONE, -1) && bt_host_audio_conn(&F.h) == NULL);
}

TEST(a2dp_capability_parsing)
{
    uint8_t ie[4];
    CHECK_EQ(a2dp_find_sbc(SINK_CAPS, sizeof SINK_CAPS, ie), 0);
    CHECK(ie[0] == 0x3F && ie[3] == 0x35);
    static const uint8_t lying[] = { 0x01, 0x00, 0x07, 0x09, 0x00, 0x00, 0x3F, 0xFF };
    CHECK_EQ(a2dp_find_sbc(lying, sizeof lying, ie), -1);
    static const uint8_t aac[] = { 0x01, 0x00, 0x07, 0x08, 0x00, 0x02, 0x80, 0x01, 0x8C, 0x84, 0xE2, 0x00 };
    CHECK_EQ(a2dp_find_sbc(aac, sizeof aac, ie), -1);
    struct sbc_cfg cfg;
    uint8_t chosen[4];
    static const uint8_t only441[4] = { 0x2F, 0xFF, 2, 53 }, monoonly[4] = { 0x18, 0xFF, 2, 53 },
                         stereo[4] = { 0x12, 0x8D, 10, 35 }, badpool[4] = { 0x11, 0x15, 60, 40 };
    CHECK(a2dp_choose(only441, &cfg, chosen) < 0);
    CHECK(a2dp_choose(monoonly, &cfg, chosen) < 0);
    CHECK(a2dp_choose(badpool, &cfg, chosen) < 0);
    CHECK_EQ(a2dp_choose(stereo, &cfg, chosen), 0); /* stereo, 4 blocks, loudness, bitpool 35 */
    CHECK(cfg.mode == SBC_MODE_STEREO && cfg.blocks == 4 && cfg.alloc == SBC_ALLOC_LOUDNESS && cfg.bitpool == 35);
    CHECK(chosen[0] == 0x12 && chosen[1] == 0x85 && chosen[2] == 10 && chosen[3] == 35);
}

/* An open stream with AVCTP: returns our AVCTP cid; host cid in *hc. */
static struct bt_conn *stream_with_avrcp(uint16_t *avctp, uint16_t *host_avctp, bool absvol_ok)
{
    struct bt_conn *c = audio_link();
    if (!c)
        return NULL;
    uint16_t sig, host_sig = sink_open(PSM_AVDTP, &sig), media;
    uint8_t out[1100];
    uint8_t sc[2 + 2 + 2 + 8] = { 0x10, 0x03, 1 << 2, 9 << 2, 0x01, 0x00, 0x07, 0x06, 0x00, 0x00, 0x11, 0x15, 2, 53 };
    fx_l2cap_in(&F, HANDLE, host_sig, sc, sizeof sc);
    recv_on(sig, out, sizeof out);
    uint8_t op[3] = { 0x20, 0x06, 1 << 2 };
    fx_l2cap_in(&F, HANDLE, host_sig, op, 3);
    recv_on(sig, out, sizeof out);
    sink_open(PSM_AVDTP, &media);
    /* the host opens AVCTP after the stream is ready */
    *host_avctp = sink_accept(PSM_AVCTP, 672, avctp);
    int n = recv_on(*avctp, out, sizeof out);
    /* RegisterNotification(EVENT_VOLUME_CHANGED): NOTIFY, panel, vendor dependent, BT SIG, PDU 0x31 */
    static const uint8_t reg[] = { 0x11, 0x0E, 0x03, 0x48, 0x00, 0x00, 0x19, 0x58, 0x31, 0x00, 0x00, 0x05, 0x0D };
    CHECK(n == 18 && (out[0] & 0x0F) == 0 && memcmp(out + 1, reg, sizeof reg) == 0);
    uint8_t rsp[16] = { (uint8_t)((out[0] & 0xF0) | 0x02), 0x11, 0x0E, 0x0F, 0x48, 0x00, 0x00, 0x19, 0x58, 0x31,
                        0x00, 0x00, 0x02, 0x0D, 64 };
    if (!absvol_ok) { /* REJECTED, error "invalid parameter" */
        rsp[3] = 0x0A;
        rsp[12] = 1;
        rsp[13] = 0x01;
    }
    fx_l2cap_in(&F, HANDLE, *host_avctp, rsp, absvol_ok ? 15 : 14);
    return c;
}

TEST(avrcp_absolute_volume)
{
    uint16_t me, hc;
    struct bt_conn *c = stream_with_avrcp(&me, &hc, true);
    if (!c)
        return;
    CHECK(c->avrcp.abs_vol && audio_event(BT_AUDIO_ABSVOL, 1));
    CHECK_EQ(c->avrcp.dev_vol, 64);
    /* system volume 70 -> SetAbsoluteVolume(89) */
    uint8_t out[1100];
    CHECK_EQ(bt_host_audio_volume(&F.h, 70), 0);
    int n = recv_on(me, out, sizeof out);
    CHECK(n == 14 && out[3] == 0x00 && out[9] == 0x50 && out[13] == 89);
    uint8_t label = out[0] >> 4;
    /* while it is outstanding another change waits; the answer releases it */
    CHECK_EQ(bt_host_audio_volume(&F.h, 30), 0);
    CHECK_EQ(recv_on(me, out, sizeof out), -1);
    uint8_t acc[14] = { (uint8_t)(label << 4 | 2), 0x11, 0x0E, 0x09, 0x48, 0x00, 0x00, 0x19, 0x58, 0x50, 0, 0, 1, 89 };
    fx_l2cap_in(&F, HANDLE, hc, acc, 14);
    n = recv_on(me, out, sizeof out);
    CHECK(n == 14 && out[9] == 0x50 && out[13] == vol_to_avrcp(30));
    acc[0] = (uint8_t)((out[0] & 0xF0) | 2);
    acc[13] = (uint8_t)vol_to_avrcp(30);
    fx_l2cap_in(&F, HANDLE, hc, acc, 14);
    /* the same volume again sends nothing */
    CHECK_EQ(bt_host_audio_volume(&F.h, 30), 0);
    CHECK_EQ(recv_on(me, out, sizeof out), -1);
    /* the device's knob: CHANGED 32 -> system volume 25, and a new registration */
    uint8_t regl = c->avrcp.reg_label;
    uint8_t chg[15] = { (uint8_t)(regl << 4 | 2), 0x11, 0x0E, 0x0D, 0x48, 0x00, 0x00, 0x19, 0x58, 0x31, 0, 0, 2, 0x0D, 32 };
    fx_l2cap_in(&F, HANDLE, hc, chg, 15);
    CHECK(audio_event(BT_AUDIO_VOLUME, 25));
    CHECK(fx_noted(&F, "volume 00:1F:20:AA:BB:01 25"));
    n = recv_on(me, out, sizeof out);
    CHECK(n == 18 && out[9] == 0x31 && out[13] == 0x0D);
    /* a CHANGED for a label we never used is ignored */
    int before = F.naudio;
    chg[0] = (uint8_t)(((regl + 7) & 15) << 4 | 2);
    chg[14] = 100;
    fx_l2cap_in(&F, HANDLE, hc, chg, 15);
    CHECK_EQ(F.naudio, before);
}

TEST(avrcp_buttons_and_misc)
{
    uint16_t me, hc;
    struct bt_conn *c = stream_with_avrcp(&me, &hc, false);
    if (!c)
        return;
    CHECK(!c->avrcp.abs_vol && audio_event(BT_AUDIO_ABSVOL, 0));
    CHECK_EQ(bt_host_audio_volume(&F.h, 50), -1); /* no absolute volume: the mixer scales */
    uint8_t out[1100];
    /* PASS THROUGH play pressed: ACCEPTED, key event; released: ACCEPTED, no event */
    uint8_t pt[8] = { 0x50, 0x11, 0x0E, 0x00, 0x48, 0x7C, 0x44, 0x00 };
    fx_l2cap_in(&F, HANDLE, hc, pt, 8);
    int n = recv_on(me, out, sizeof out);
    CHECK(n == 8 && out[0] == 0x52 && out[3] == 0x09 && out[6] == 0x44);
    CHECK(audio_event(BT_AUDIO_KEY, 0x44));
    CHECK(fx_noted(&F, "key 00:1F:20:AA:BB:01 play"));
    int before = F.naudio;
    pt[0] = 0x60;
    pt[6] = 0x44 | 0x80;
    fx_l2cap_in(&F, HANDLE, hc, pt, 8);
    n = recv_on(me, out, sizeof out);
    CHECK(n == 8 && out[3] == 0x09);
    CHECK_EQ(F.naudio, before);
    /* next, previous, volume up */
    static const uint8_t ops[3] = { 0x4B, 0x4C, 0x41 };
    for (int i = 0; i < 3; i++) {
        pt[0] = (uint8_t)((7 + i) << 4);
        pt[6] = ops[i];
        fx_l2cap_in(&F, HANDLE, hc, pt, 8);
        recv_on(me, out, sizeof out);
        CHECK(audio_event(BT_AUDIO_KEY, ops[i]));
    }
    /* an unknown operation: NOT IMPLEMENTED and no event */
    before = F.naudio;
    pt[0] = 0xA0;
    pt[6] = 0x7E;
    fx_l2cap_in(&F, HANDLE, hc, pt, 8);
    n = recv_on(me, out, sizeof out);
    CHECK(n == 8 && out[3] == 0x08);
    CHECK_EQ(F.naudio, before);
    /* UNIT INFO: STABLE */
    uint8_t ui[11] = { 0xB0, 0x11, 0x0E, 0x01, 0xFF, 0x30, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    fx_l2cap_in(&F, HANDLE, hc, ui, 11);
    n = recv_on(me, out, sizeof out);
    CHECK(n == 11 && out[3] == 0x0C && out[5] == 0x30);
    /* GetCapabilities(company id) */
    uint8_t gc[14] = { 0xC0, 0x11, 0x0E, 0x01, 0x48, 0x00, 0x00, 0x19, 0x58, 0x10, 0x00, 0x00, 0x01, 0x02 };
    fx_l2cap_in(&F, HANDLE, hc, gc, 14);
    n = recv_on(me, out, sizeof out);
    CHECK(n == 18 && out[3] == 0x0C && out[13] == 0x02 && out[14] == 1 && out[17] == 0x58);
    /* a vendor command with a lying length: REJECTED */
    uint8_t lie[13] = { 0xD0, 0x11, 0x0E, 0x01, 0x48, 0x00, 0x00, 0x19, 0x58, 0x30, 0x00, 0x00, 0x40 };
    fx_l2cap_in(&F, HANDLE, hc, lie, 13);
    n = recv_on(me, out, sizeof out);
    CHECK(n >= 4 && out[3] == 0x0A);
    /* a command for another profile id: answered with IPID set and nothing else */
    uint8_t other[6] = { 0xE0, 0x11, 0x0F, 0x00, 0x48, 0x7C };
    fx_l2cap_in(&F, HANDLE, hc, other, 6);
    n = recv_on(me, out, sizeof out);
    CHECK(n == 3 && out[0] == 0xE3);
    /* truncated packets are dropped silently */
    static const uint8_t trunc[4] = { 0xF0, 0x11, 0x0E, 0x00 };
    fx_l2cap_in(&F, HANDLE, hc, trunc, 2);
    fx_l2cap_in(&F, HANDLE, hc, trunc, 4);
    CHECK_EQ(recv_on(me, out, sizeof out), -1);
}

/* ---- SDP -------------------------------------------------------------------------------- */

TEST(sdp_server_records)
{
    uint8_t out[700];
    /* ServiceSearch for A2DP source (0x110A): our record 0x00010001 */
    static const uint8_t ss[] = { 0x02, 0x00, 0x01, 0x00, 0x08, 0x35, 0x03, 0x19, 0x11, 0x0A, 0x00, 0x10, 0x00 };
    size_t n = sdp_server_respond(ss, sizeof ss, 600, out, sizeof out);
    CHECK(n == 14 && out[0] == 0x03 && out[8] == 1 && out[9] == 0x00 && out[10] == 0x01 && out[12] == 0x01);
    /* ServiceSearchAttribute for AVRCP (0x110E), all attributes: the controller record, category 2 */
    static const uint8_t ssa[] = { 0x06, 0x00, 0x02, 0x00, 0x0F, 0x35, 0x03, 0x19, 0x11, 0x0E, 0x02, 0x00,
                                   0x35, 0x05, 0x0A, 0x00, 0x00, 0xFF, 0xFF, 0x00 };
    n = sdp_server_respond(ssa, sizeof ssa, 600, out, sizeof out);
    CHECK(n > 40 && out[0] == 0x07 && out[n - 1] == 0x00);
    struct bt_sdp_audio info;
    uint16_t cnt = (uint16_t)(out[5] << 8 | out[6]);
    CHECK_EQ(sdp_audio_info(out + 7, cnt, &info), 0);
    CHECK(info.avrcp_ct && info.avrcp_tg && !info.a2dp_sink); /* both AVRCP records name 0x110E in their profiles */
    /* the same with a 20-byte limit: continuation states until the end, same bytes */
    uint8_t whole[700];
    memcpy(whole, out + 7, cnt);
    size_t total = 0, got = 0;
    uint8_t req[24];
    memcpy(req, ssa, sizeof ssa);
    req[10] = 0x00;
    req[11] = 20;
    size_t rl = sizeof ssa;
    uint8_t acc[700];
    for (int i = 0; i < 50; i++) {
        n = sdp_server_respond(req, rl, 600, out, sizeof out);
        CHECK(n > 7 && out[0] == 0x07);
        uint16_t part = (uint16_t)(out[5] << 8 | out[6]);
        CHECK(part <= 20);
        memcpy(acc + got, out + 7, part);
        got += part;
        uint8_t cl = out[7 + part];
        if (!cl)
            break;
        CHECK_EQ(cl, 2);
        memcpy(req, ssa, sizeof ssa - 1);
        req[10] = 0x00;
        req[11] = 20;
        req[sizeof ssa - 1] = 2;
        req[sizeof ssa] = out[8 + part];
        req[sizeof ssa + 1] = out[9 + part];
        req[4] = (uint8_t)(sizeof ssa - 5 + 2);
        rl = sizeof ssa + 2;
        total++;
    }
    CHECK(total > 1 && got == cnt && memcmp(acc, whole, cnt) == 0);
    /* ServiceAttribute of the target record: SupportedFeatures = category 1 */
    static const uint8_t sa[] = { 0x04, 0x00, 0x03, 0x00, 0x0C, 0x00, 0x01, 0x00, 0x03, 0x00, 0x40,
                                  0x35, 0x03, 0x09, 0x03, 0x11, 0x00 };
    n = sdp_server_respond(sa, sizeof sa, 600, out, sizeof out);
    static const uint8_t feat[] = { 0x35, 0x06, 0x09, 0x03, 0x11, 0x09, 0x00, 0x01 };
    CHECK(n == 7 + sizeof feat + 1 && out[0] == 0x05 && memcmp(out + 7, feat, sizeof feat) == 0);
    /* errors: unknown handle, lying length, bad continuation, unknown PDU */
    uint8_t bad[sizeof sa];
    memcpy(bad, sa, sizeof sa);
    bad[8] = 0x09;
    n = sdp_server_respond(bad, sizeof bad, 600, out, sizeof out);
    CHECK(n == 7 && out[0] == 0x01 && out[6] == 0x02);
    memcpy(bad, sa, sizeof sa);
    bad[4] = 0x30;
    n = sdp_server_respond(bad, sizeof bad, 600, out, sizeof out);
    CHECK(n == 7 && out[0] == 0x01);
    static const uint8_t cont[] = { 0x06, 0x00, 0x02, 0x00, 0x11, 0x35, 0x03, 0x19, 0x11, 0x0E, 0x02, 0x00,
                                    0x35, 0x05, 0x0A, 0x00, 0x00, 0xFF, 0xFF, 0x02, 0x7F, 0xFF };
    n = sdp_server_respond(cont, sizeof cont, 600, out, sizeof out);
    CHECK(n == 7 && out[0] == 0x01 && out[6] == 0x05);
    static const uint8_t unk[] = { 0x09, 0x00, 0x02, 0x00, 0x00 };
    n = sdp_server_respond(unk, sizeof unk, 600, out, sizeof out);
    CHECK(n == 7 && out[0] == 0x01 && out[6] == 0x03);
}

TEST(sdp_sink_records)
{
    /* what tools/btsim.py's ClassicAudioSink serves: A2DP sink + AVRCP target (category 2) + controller */
    static const uint8_t rsp[] = {
        0x35, 0x96,
        0x35, 0x32, 0x09, 0x00, 0x00, 0x0A, 0x00, 0x01, 0x00, 0x01, 0x09, 0x00, 0x01, 0x35, 0x03, 0x19, 0x11, 0x0B,
        0x09, 0x00, 0x04, 0x35, 0x10, 0x35, 0x06, 0x19, 0x01, 0x00, 0x09, 0x00, 0x19, 0x35, 0x06, 0x19, 0x00, 0x19,
        0x09, 0x01, 0x03, 0x09, 0x00, 0x09, 0x35, 0x08, 0x35, 0x06, 0x19, 0x11, 0x0D, 0x09, 0x01, 0x03,
        0x35, 0x38, 0x09, 0x00, 0x00, 0x0A, 0x00, 0x01, 0x00, 0x02, 0x09, 0x00, 0x01, 0x35, 0x03, 0x19, 0x11, 0x0C,
        0x09, 0x00, 0x04, 0x35, 0x10, 0x35, 0x06, 0x19, 0x01, 0x00, 0x09, 0x00, 0x17, 0x35, 0x06, 0x19, 0x00, 0x17,
        0x09, 0x01, 0x04, 0x09, 0x00, 0x09, 0x35, 0x08, 0x35, 0x06, 0x19, 0x11, 0x0E, 0x09, 0x01, 0x06,
        0x09, 0x03, 0x11, 0x09, 0x00, 0x02,
        0x35, 0x26, 0x09, 0x00, 0x00, 0x0A, 0x00, 0x01, 0x00, 0x03, 0x09, 0x00, 0x01, 0x35, 0x06, 0x19, 0x11, 0x0E,
        0x19, 0x11, 0x0F, 0x09, 0x00, 0x09, 0x35, 0x08, 0x35, 0x06, 0x19, 0x11, 0x0E, 0x09, 0x01, 0x06, 0x09, 0x03,
        0x11, 0x09, 0x00, 0x01,
    };
    struct bt_sdp_audio a;
    CHECK_EQ(sdp_audio_info(rsp, sizeof rsp, &a), 0);
    CHECK(a.a2dp_sink && a.avdtp_psm == 0x19 && a.avdtp_ver == 0x0103 && a.a2dp_ver == 0x0103);
    CHECK(a.avrcp_tg && a.avrcp_ver == 0x0106 && a.tg_features == 2 && a.avrcp_ct);
    /* truncated or lying: refused */
    CHECK_EQ(sdp_audio_info(rsp, sizeof rsp - 3, &a), -1);
    uint8_t lie[sizeof rsp];
    memcpy(lie, rsp, sizeof rsp);
    lie[3] = 0x7F;
    CHECK_EQ(sdp_audio_info(lie, sizeof lie, &a), -1);
}

const char *t_suite = "btaudio";

void run_tests(void)
{
    (void)fx_le_connect; /* shared fixture helper, unused here */
    RUN(sbc_lengths_and_crc);
    RUN(sbc_matches_reference);
    RUN(sbc_bit_allocation);
    RUN(a2dp_capability_parsing);
    RUN(avdtp_source_initiator);
    RUN(avdtp_source_acceptor);
    RUN(avrcp_absolute_volume);
    RUN(avrcp_buttons_and_misc);
    RUN(sdp_server_records);
    RUN(sdp_sink_records);
}
