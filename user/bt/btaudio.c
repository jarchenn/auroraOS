/* btd's audio output (2.2, D-2.2-2): the bridge between the mixer and an
 * A2DP stream.
 *
 * While a headset's stream is open btd is the mixer's output sink: it
 * connects to "system.audio", announces itself ('O'), receives mixed PCM
 * ('p', at most 1024 frames a message, at most AUDIO_SINK_WINDOW = 8192
 * frames unacknowledged), and acknowledges what it consumed ('a', a
 * cumulative count). The PCM goes into a ring here; the stream is paced by
 * the hardware counter (CLOCK_MONOTONIC_RAW, D-2.2-11): every SBC frame (128 PCM frames, 2.67 ms) is encoded
 * when it is due, a media packet carries as many frames as the sink's MTU
 * allows (7 with a 895-byte MTU: 18.7 ms), and packets go out up to
 * LEAD_MS ahead of their time so a late wake-up does not starve the sink.
 *
 * Buffering and latency (docs/bluetooth.md, "Audio"): mixer -> btd at most
 * 171 ms; btd waits for PREBUFFER_MS of audio before the first packet of a
 * stream; then each frame leaves btd at most LEAD_MS early; the
 * controller's buffers and the sink's own jitter buffer (reported by AVDTP
 * delay reporting when the sink supports it) come on top.
 *
 * When the mixer has nothing the stream continues with silence for
 * IDLE_SUSPEND_MS, then btd suspends it (AVDTP SUSPEND); new audio starts
 * it again (START) and the encoder restarts from a clean state. */
#include "host.h"
#include "../bin/mixproto.h"
#include "../bin/audioproto.h"
#include <aurora.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define RING_FRAMES 16384      /* 341 ms: room for the mixer's whole window plus slack */
#define PREBUFFER_MS 100
#define PREBUFFER_IDLE_MS 60   /* start with less if no more audio comes for this long (a short sound) */
#define LEAD_MS 20
#define IDLE_SUSPEND_MS 3000
#define RESYNC_MS 500          /* further behind than this (a stall): skip ahead instead of bursting */

static struct bt_host *H;
static int mix_fd = -1;
static bool ready;             /* a stream is open (BT_AUDIO_READY seen, no GONE since) */
static bool absvol;
static char dev_addr[18], dev_name[40];
static uint64_t connect_retry_ms;

static int16_t ring[RING_FRAMES * 2];
static uint32_t ring_r, ring_n;       /* read position, frames held */
static uint64_t consumed, received;   /* frames */
static uint64_t last_pcm_ms, idle_since_ms;

static struct sbc_enc enc;
static bool playing;                  /* sending packets (the stream is started and primed) */
static bool start_sent;
static uint64_t t0_ms, sent_frames;   /* pacing: frames sent since t0 */
static uint64_t stat_packets, stat_silence_frames, stat_underruns, stat_late, stat_overflow, stat_streams;
static uint64_t stat_max_lag_ms, stat_enc_us, stat_enc_frames;

static uint64_t now_us(void)
{
    struct timespec ts;
    if (clock_gettime((clockid_t)AURORA_CLOCK_MONOTONIC_RAW, &ts) != 0)
        clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

/* The stream's clock: the hardware counter (D-2.2-11). CLOCK_MONOTONIC
 * counts timer interrupts; in QEMU under load it ran 3-4x slower than real
 * time, and a stream paced by it starves the headset. */
static uint64_t now_ms(void)
{
    struct timespec ts;
    if (clock_gettime((clockid_t)AURORA_CLOCK_MONOTONIC_RAW, &ts) != 0)
        clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void mix_send(const void *m, size_t n)
{
    if (mix_fd >= 0 && write(mix_fd, m, n) < 0 && errno != EAGAIN) {
        close(mix_fd);
        mix_fd = -1;
    }
}

static void mix_byte(char type, uint8_t v)
{
    uint8_t m[MIX_HDR + 1] = { (uint8_t)type, MIX_PROTO_VERSION, v };
    mix_send(m, sizeof m);
}

static void ring_reset(void)
{
    ring_r = ring_n = 0;
    consumed = received = 0;
}

static void mix_connect(void)
{
    if (mix_fd >= 0 || !ready)
        return;
    mix_fd = aurora_local_connect(AUDIO_SOCKET, O_CLOEXEC | O_NONBLOCK);
    if (mix_fd < 0) {
        connect_retry_ms = now_ms() + 1000;
        return;
    }
    uint8_t m[MIX_HDR + sizeof(struct audio_sink_hello)];
    struct audio_sink_hello hello;
    memset(&hello, 0, sizeof hello);
    hello.rate = AUDIO_RATE;
    hello.channels = 2;
    hello.absvol = absvol;
    snprintf(hello.name, sizeof hello.name, "%s", dev_name);
    snprintf(hello.addr, sizeof hello.addr, "%s", dev_addr);
    m[0] = 'O';
    m[1] = MIX_PROTO_VERSION;
    memcpy(m + MIX_HDR, &hello, sizeof hello);
    ring_reset();
    mix_send(m, sizeof m);
    printf("btd: audio: %s (%s) is the audio output\n", dev_name, dev_addr);
}

static void mix_disconnect(void)
{
    if (mix_fd >= 0) {
        static const uint8_t x[MIX_HDR] = { 'X', MIX_PROTO_VERSION };
        mix_send(x, sizeof x);
        close(mix_fd);
        mix_fd = -1;
    }
    ring_reset();
    playing = start_sent = false;
}

void btaudio_init(struct bt_host *h) { H = h; }

void btaudio_event(void *ctx, int ev, int arg, const char *addr, const char *name)
{
    (void)ctx;
    switch (ev) {
    case BT_AUDIO_READY:
        ready = true;
        absvol = arg != 0;
        snprintf(dev_addr, sizeof dev_addr, "%s", addr);
        snprintf(dev_name, sizeof dev_name, "%s", name);
        playing = start_sent = false;
        mix_connect();
        break;
    case BT_AUDIO_GONE:
        if (ready)
            printf("btd: audio: %s is gone; the mixer falls back to the speakers\n", dev_name);
        ready = false;
        mix_disconnect();
        break;
    case BT_AUDIO_STARTED:
        start_sent = false;
        break;
    case BT_AUDIO_SUSPENDED:
        playing = start_sent = false;
        break;
    case BT_AUDIO_VOLUME:
        mix_byte('v', (uint8_t)arg);
        break;
    case BT_AUDIO_KEY:
        mix_byte('K', (uint8_t)arg);
        break;
    case BT_AUDIO_ABSVOL:
        absvol = arg != 0;
        mix_byte('F', (uint8_t)absvol);
        break;
    default:
        break;
    }
}

static void ack(void)
{
    uint8_t m[MIX_HDR + 8];
    m[0] = 'a';
    m[1] = MIX_PROTO_VERSION;
    memcpy(m + MIX_HDR, &consumed, 8);
    mix_send(m, sizeof m);
}

static void on_pcm(const uint8_t *p, size_t bytes)
{
    size_t frames = bytes / 4;
    for (size_t i = 0; i < frames; i++) {
        if (ring_n >= RING_FRAMES) { /* cannot happen with the mixer's window; drop the oldest */
            ring_r = (ring_r + 1) % RING_FRAMES;
            ring_n--;
            consumed++;
            stat_overflow++;
        }
        uint32_t w = (ring_r + ring_n) % RING_FRAMES;
        memcpy(&ring[w * 2], p + i * 4, 4);
        ring_n++;
    }
    received += frames;
    last_pcm_ms = now_ms();
}

void btaudio_mixer_ready(void)
{
    static uint8_t buf[MIX_HDR + AUDIO_SINK_PERIOD * 4 + 16];
    for (int k = 0; k < 16 && mix_fd >= 0; k++) {
        ssize_t n = read(mix_fd, buf, sizeof buf);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
            printf("btd: audio: the mixer closed the connection\n");
            close(mix_fd);
            mix_fd = -1;
            connect_retry_ms = now_ms() + 1000;
            ring_reset();
            return;
        }
        if (n <= 0)
            return;
        if (n < MIX_HDR || buf[1] != MIX_PROTO_VERSION)
            continue; /* 1.0b: not this protocol version */
        switch (buf[0]) {
        case 'o':
        case 'm':
            if (n >= MIX_HDR + 1)
                bt_host_audio_volume(H, buf[MIX_HDR]);
            break;
        case 'p':
            on_pcm(buf + MIX_HDR, (size_t)n - MIX_HDR);
            break;
        default:
            break;
        }
    }
}

/* One media packet of fpp SBC frames from the ring (silence where it runs dry). */
static void send_packet(int fpp)
{
    static uint8_t frames[15 * SBC_MAX_FRAME];
    static int16_t pcm[128 * 2 * 2];
    int fs = sbc_frame_samples(&enc.cfg), fl = sbc_frame_length(&enc.cfg);
    size_t off = 0;
    bool short_of_data = false;
    uint64_t t_start = now_us();
    for (int k = 0; k < fpp; k++) {
        for (int i = 0; i < fs; i++) {
            if (ring_n) {
                memcpy(&pcm[i * 2], &ring[ring_r * 2], 4);
                ring_r = (ring_r + 1) % RING_FRAMES;
                ring_n--;
                consumed++;
            } else {
                pcm[i * 2] = pcm[i * 2 + 1] = 0;
                stat_silence_frames++;
                short_of_data = true;
            }
        }
        int n = sbc_encode(&enc, pcm, frames + off, sizeof frames - off);
        if (n <= 0)
            return;
        off += (size_t)n;
    }
    stat_enc_us += now_us() - t_start;
    stat_enc_frames += (uint64_t)fpp;
    if (short_of_data && now_ms() - last_pcm_ms < 30)
        stat_underruns++; /* audio was arriving but not in time */
    if (bt_host_audio_send(H, frames, fpp, fl, fs) == 0)
        stat_packets++;
    sent_frames += (uint64_t)(fpp * fs);
    ack();
}

void btaudio_tick(void)
{
    uint64_t now = now_ms();
    if (ready && mix_fd < 0 && now >= connect_retry_ms)
        mix_connect();
    struct bt_conn *c = bt_host_audio_conn(H);
    if (!ready || !c) {
        playing = false;
        return;
    }
    bool streaming = bt_host_audio_streaming(H);
    if (!streaming) {
        playing = false;
        if (ring_n && !start_sent) {
            if (bt_host_audio_start(H) == 0)
                start_sent = true;
        }
        return;
    }
    if (!playing) {
        /* primed: enough audio, or a short sound that will not get longer */
        if (!ring_n) {
            if (!idle_since_ms)
                idle_since_ms = now;
            if (now - idle_since_ms > IDLE_SUSPEND_MS) {
                bt_host_audio_suspend(H);
                idle_since_ms = 0;
            }
            return;
        }
        if (ring_n < AUDIO_RATE / 1000 * PREBUFFER_MS && now - last_pcm_ms < PREBUFFER_IDLE_MS)
            return;
        sbc_enc_init(&enc, &c->a2dp.cfg);
        playing = true;
        t0_ms = now;
        sent_frames = 0;
        idle_since_ms = 0;
        stat_streams++;
        aurora_test_event("BTAUDIO_STREAM n=%llu buffered=%u", (unsigned long long)stat_streams, ring_n);
    }
    int fpp = bt_host_audio_frames_per_packet(H);
    int fs = sbc_frame_samples(&enc.cfg);
    if (fpp < 1 || fs < 1)
        return;
    uint64_t due = (now - t0_ms + LEAD_MS) * (AUDIO_RATE / 1000);
    if (due > sent_frames + (uint64_t)AUDIO_RATE / 1000 * RESYNC_MS) {
        /* we were not scheduled for a long time: the sink has played what
         * it had; continue from now rather than bursting the backlog */
        uint64_t lag = (due - sent_frames) / (AUDIO_RATE / 1000);
        if (lag > stat_max_lag_ms)
            stat_max_lag_ms = lag;
        stat_late++;
        t0_ms = now - sent_frames / (AUDIO_RATE / 1000);
        due = (now - t0_ms + LEAD_MS) * (AUDIO_RATE / 1000);
    }
    int sent = 0;
    while (sent_frames + (uint64_t)(fpp * fs) <= due && sent < 8 && bt_host_audio_room(H) > 0) {
        send_packet(fpp);
        sent++;
    }
    if (ring_n) {
        idle_since_ms = 0;
    } else {
        if (!idle_since_ms)
            idle_since_ms = now;
        if (now - idle_since_ms > IDLE_SUSPEND_MS) {
            playing = false;
            idle_since_ms = 0;
            bt_host_audio_suspend(H);
        }
    }
}

int btaudio_fd(void) { return mix_fd; }

int btaudio_timeout_ms(void) { return ready ? (playing || ring_n ? 5 : 20) : 50; }

size_t btaudio_status(char *out, size_t cap)
{
    int n = snprintf(out, cap,
                     "audio-out ready=%d mixer=%d playing=%d ring=%u received=%llu consumed=%llu packets=%llu "
                     "silence_frames=%llu underruns=%llu late=%llu max_lag_ms=%llu overflow=%llu streams=%llu "
                     "joint_bands=%llu sbc_frames=%u enc_us_per_frame=%llu\n",
                     ready, mix_fd >= 0, playing, ring_n, (unsigned long long)received, (unsigned long long)consumed,
                     (unsigned long long)stat_packets, (unsigned long long)stat_silence_frames,
                     (unsigned long long)stat_underruns, (unsigned long long)stat_late,
                     (unsigned long long)stat_max_lag_ms, (unsigned long long)stat_overflow,
                     (unsigned long long)stat_streams, (unsigned long long)enc.joint_bands, enc.frames,
                     (unsigned long long)(stat_enc_frames ? stat_enc_us / stat_enc_frames : 0));
    return n < 0 ? 0 : (size_t)n < cap ? (size_t)n : cap - 1;
}
