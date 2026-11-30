/* mixer: the user-space audio service (0.8h; outputs and routing 2.2).
 * Started by init. Clients connect to the local socket "system.audio".
 * Since 1.0 every message in both directions starts with the tag and a
 * version byte (mixproto.h, docs/abi/audio-protocol.md); the tags and
 * payloads are in audioproto.h (2.2 added Q q K k and the sink's
 * O o p a F v m X, as 1.x may add tags).
 *
 * Mixing: per period of 1024 frames, each client's samples are scaled by
 * its volume and (without absolute volume) the system volume, summed in 32
 * bits and saturated to 16 bits. With one client at 100 % the output equals
 * the input. When no client has data, nothing is written.
 *
 * Outputs (2.2, D-2.2-1/2): a Bluetooth sink (btd, while a headset's A2DP
 * stream is open) has priority; otherwise /dev/audio (the speakers, HDA)
 * when present; otherwise nothing (audio is consumed at the real-time rate
 * and dropped, so players still finish). When the headset connects the
 * output switches to it at the next period; when it goes away the output
 * falls back to the speakers. Frames in flight to a sink that disappears
 * are lost (at most AUDIO_SINK_WINDOW, 171 ms).
 *
 * Volume: one system volume (master). With a sink that does AVRCP absolute
 * volume the PCM is not scaled; the volume goes to the device instead
 * ('m'), and the device's own volume changes come back ('v').
 *
 * 1.4: the mixer reads /dev/power. On "suspend" it stops feeding every
 * output (queued client data waits); on "resume" it carries on, and the
 * kernel restarts the stream with the first write (what was buffered in
 * the device at suspend, up to 64 KiB, is not played). */
#include <aurora.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include "mixproto.h"
#include "audioproto.h"
#define MAX_CLIENTS 8
#define PERIOD 1024 /* frames */
#define QBYTES (64 * 1024)
#define NULL_AHEAD 8192 /* frames the null output runs ahead of the clock */
#define VOL_STEP 5

struct client {
    int fd;
    uint8_t q[QBYTES];
    size_t head, len;   /* queued PCM bytes */
    int volume;
    size_t msg_left[8]; /* bytes left of each queued message */
    int nmsg;
    bool want_drain;
    bool mark_set;
    uint64_t drain_mark; /* the output's `written` count when this client's data ended */
    bool sink;           /* 2.2: this is the output sink (btd) */
};

enum { OUT_NONE = 0, OUT_SPEAKERS, OUT_SINK };
static const char *const out_names[] = { "none", "speakers", "bluetooth" };

static struct client *clients[MAX_CLIENTS];
static int master = 100, muted_master = -1;
static bool paused;
static int dev = -1;
static uint64_t written_total, periods, mixed_clients_max;
static int power_fd = -1;
static bool suspended;
static unsigned suspends;

static void power_events(void)
{
    char buf[1024];
    long n;
    while ((n = read(power_fd, buf, sizeof buf - 1)) > 0) {
        buf[n] = 0;
        for (char *line = strtok(buf, "\n"); line; line = strtok(NULL, "\n")) {
            if (!strcmp(line, "suspend")) {
                suspended = true;
                suspends++;
                aurora_test_event("MIXER_SUSPEND n=%u", suspends);
            } else if (!strncmp(line, "resume", 6) || !strncmp(line, "suspend-failed", 14)) {
                suspended = false;
                aurora_test_event("MIXER_RESUME n=%u", suspends);
            }
        }
    }
}
/* 2.2: the sink */
static int sink = -1; /* client slot */
static struct audio_sink_hello sink_info;
static uint64_t sink_sent, sink_acked; /* frames */
static uint32_t sink_switches;
/* the null output */
static uint64_t null_t0_ms, null_written;

static uint64_t now_ms(void) /* the null output's clock: the hardware counter (D-2.2-11) */
{
    struct timespec ts;
    if (clock_gettime((clockid_t)AURORA_CLOCK_MONOTONIC_RAW, &ts) != 0)
        clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static int output(void) { return sink >= 0 ? OUT_SINK : dev >= 0 ? OUT_SPEAKERS : OUT_NONE; }
static bool sink_absvol(void) { return sink >= 0 && sink_info.absvol; }

static void send_byte(struct client *c, char b, const void *extra, size_t n)
{
    char msg[512];
    msg[0] = b;
    msg[1] = MIX_PROTO_VERSION;
    if (n > sizeof msg - MIX_HDR)
        n = sizeof msg - MIX_HDR;
    if (n)
        memcpy(msg + MIX_HDR, extra, n);
    write(c->fd, msg, MIX_HDR + n);
}

/* The output's progress in bytes: written and played (for drains). */
static void out_counters(uint64_t *written, uint64_t *played)
{
    int o = output();
    if (o == OUT_SINK) {
        *written = sink_sent * 4;
        *played = sink_acked * 4;
    } else if (o == OUT_SPEAKERS) {
        struct aurora_audioinfo ai;
        if (ioctl(dev, AURORA_AUDIO_GETINFO, &ai) == 0) {
            *written = ai.written;
            *played = ai.played;
        } else {
            *written = *played = 0;
        }
    } else {
        uint64_t due = (now_ms() - null_t0_ms) * (AUDIO_RATE / 1000);
        *written = null_written * 4;
        *played = (due < null_written ? due : null_written) * 4;
    }
}

static void reset_drain_marks(void)
{
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (clients[i])
            clients[i]->mark_set = false;
}

static void set_output_event(const char *why)
{
    int o = output();
    printf("mixer: output %s%s%s (%s)\n", out_names[o], o == OUT_SINK ? ": " : "", o == OUT_SINK ? sink_info.name : "",
           why);
    aurora_test_event("MIXER_OUTPUT out=%s why=%s name=%s", out_names[o], why, o == OUT_SINK ? sink_info.name : "-");
    reset_drain_marks();
}

static void tell_sink_volume(void)
{
    if (sink >= 0) {
        uint8_t v = (uint8_t)master;
        send_byte(clients[sink], 'm', &v, 1);
    }
}

static void set_master(int v, const char *from)
{
    v = v < 0 ? 0 : v > 100 ? 100 : v;
    bool changed = v != master;
    master = v;
    if (changed || strcmp(from, "device"))
        aurora_test_event("MIXER_VOLUME master=%d from=%s", master, from);
    if (strcmp(from, "device")) /* the device already has it */
        tell_sink_volume();
}

static void drop(int i)
{
    if (i == sink) {
        sink = -1;
        set_output_event("the Bluetooth sink went away");
    }
    close(clients[i]->fd);
    free(clients[i]);
    clients[i] = NULL;
}

static void media_key(int op, const char *from)
{
    aurora_test_event("MIXER_KEY op=%#x from=%s", op, from);
    switch (op) {
    case AUDIO_KEY_PLAY:
        paused = false;
        break;
    case AUDIO_KEY_PAUSE:
    case AUDIO_KEY_STOP:
        paused = true;
        break;
    case AUDIO_KEY_PLAYPAUSE:
        paused = !paused;
        break;
    case AUDIO_KEY_VOLUP:
        set_master(master + VOL_STEP, "key");
        return;
    case AUDIO_KEY_VOLDOWN:
        set_master(master - VOL_STEP, "key");
        return;
    case AUDIO_KEY_MUTE:
        if (muted_master >= 0) {
            set_master(muted_master, "key");
            muted_master = -1;
        } else {
            muted_master = master;
            set_master(0, "key");
        }
        return;
    default:
        break;
    }
    if (op == AUDIO_KEY_PLAY || op == AUDIO_KEY_PAUSE || op == AUDIO_KEY_STOP || op == AUDIO_KEY_PLAYPAUSE)
        aurora_test_event("MIXER_PAUSED paused=%d", paused);
    uint8_t b = (uint8_t)op;
    for (int i = 0; i < MAX_CLIENTS; i++) /* players act on next/previous (and may show play/pause) */
        if (clients[i] && !clients[i]->sink)
            send_byte(clients[i], 'k', &b, 1);
}

static void query(struct client *c)
{
    char line[200];
    int o = output();
    snprintf(line, sizeof line,
             "output=%s name=%s master=%d absvol=%d paused=%d sink_sent=%llu sink_acked=%llu switches=%u",
             out_names[o], o == OUT_SINK ? sink_info.name : o == OUT_SPEAKERS ? "Speakers" : "-", master,
             sink_absvol(), paused, (unsigned long long)sink_sent, (unsigned long long)sink_acked,
             (unsigned)sink_switches);
    for (char *p = line; *p; p++)
        if (*p == '\n')
            *p = ' ';
    send_byte(c, 'q', line, strlen(line));
}

static void sink_message(int i, const uint8_t *buf, ssize_t n)
{
    struct client *c = clients[i];
    switch (buf[0]) {
    case 'O': {
        if (n < MIX_HDR + (ssize_t)sizeof sink_info)
            return;
        if (sink >= 0 && sink != i)
            clients[sink]->sink = false; /* a new sink replaces the old one */
        memcpy(&sink_info, buf + MIX_HDR, sizeof sink_info);
        sink_info.name[sizeof sink_info.name - 1] = 0;
        sink_info.addr[sizeof sink_info.addr - 1] = 0;
        c->sink = true;
        sink = i;
        sink_sent = sink_acked = 0;
        sink_switches++;
        uint8_t v = (uint8_t)master;
        send_byte(c, 'o', &v, 1);
        set_output_event("a Bluetooth sink connected");
        return;
    }
    case 'a':
        if (n >= MIX_HDR + 8 && i == sink) {
            uint64_t a;
            memcpy(&a, buf + MIX_HDR, 8);
            if (a > sink_acked && a <= sink_sent)
                sink_acked = a;
        }
        return;
    case 'F':
        if (n >= MIX_HDR + 1 && i == sink) {
            sink_info.absvol = buf[MIX_HDR] != 0;
            aurora_test_event("MIXER_ABSVOL absvol=%d", sink_info.absvol);
        }
        return;
    case 'v':
        if (n >= MIX_HDR + 1 && i == sink)
            set_master(buf[MIX_HDR], "device");
        return;
    case 'X':
        if (i == sink) {
            sink = -1;
            c->sink = false;
            set_output_event("the Bluetooth sink closed its stream");
        }
        return;
    default:
        return;
    }
}

static void handle(int i)
{
    struct client *c = clients[i];
    static uint8_t buf[16 * 1024 + 16];
    ssize_t n = read(c->fd, buf, sizeof buf);
    if (n <= 0) {
        if (n == 0 || (errno != EAGAIN && errno != EINTR))
            drop(i);
        return;
    }
    if (n < MIX_HDR || buf[1] != MIX_PROTO_VERSION) { /* 1.0b */
        uint8_t e = MIX_E_VERSION;
        send_byte(c, 'E', &e, 1);
        aurora_test_event("MIXER_PROTO_DROP tag=%u version=%u", buf[0], n >= MIX_HDR ? buf[1] : 0);
        return;
    }
    switch (buf[0]) {
    case 'P': {
        size_t bytes = ((size_t)n - MIX_HDR) & ~(size_t)3;
        if (bytes > QBYTES - c->len || c->nmsg >= 8) {
            uint8_t e = MIX_E_WINDOW;
            send_byte(c, 'E', &e, 1); /* window exceeded */
            return;
        }
        if (!bytes) { /* nothing to queue: acknowledge once, keep no entry (an
                         empty entry was acknowledged a second time by consume) */
            send_byte(c, 'A', NULL, 0);
            break;
        }
        for (size_t k = 0; k < bytes; k++)
            c->q[(c->head + c->len + k) % QBYTES] = buf[MIX_HDR + k];
        c->len += bytes;
        c->msg_left[c->nmsg++] = bytes;
        break;
    }
    case 'V':
        if (n >= MIX_HDR + 1)
            c->volume = buf[MIX_HDR] > 100 ? 100 : buf[MIX_HDR];
        break;
    case 'M':
        if (n >= MIX_HDR + 1)
            set_master(buf[MIX_HDR], "client");
        break;
    case 'D':
        c->want_drain = true;
        break;
    case 'K':
        if (n >= MIX_HDR + 1)
            media_key(buf[MIX_HDR], c->sink ? "device" : "client");
        break;
    case 'Q':
        query(c);
        break;
    case 'S': {
        struct aurora_audioinfo ai;
        memset(&ai, 0, sizeof ai);
        if (dev >= 0)
            ioctl(dev, AURORA_AUDIO_GETINFO, &ai);
        uint8_t out[sizeof ai + 24];
        memcpy(out, &ai, sizeof ai);
        memcpy(out + sizeof ai, &written_total, 8);
        memcpy(out + sizeof ai + 8, &periods, 8);
        memcpy(out + sizeof ai + 16, &mixed_clients_max, 8);
        send_byte(c, 's', out, sizeof out);
        break;
    }
    default:
        sink_message(i, buf, n);
        break;
    }
}

/* Consumes `bytes` from client c's queue, acknowledging finished messages. */
static void consume(struct client *c, size_t bytes)
{
    c->head = (c->head + bytes) % QBYTES;
    c->len -= bytes;
    while (bytes && c->nmsg) {
        size_t t = bytes < c->msg_left[0] ? bytes : c->msg_left[0];
        c->msg_left[0] -= t;
        bytes -= t;
        if (!c->msg_left[0]) {
            memmove(c->msg_left, c->msg_left + 1, sizeof c->msg_left[0] * 7);
            c->nmsg--;
            send_byte(c, 'A', NULL, 0);
        }
    }
}

/* Frames the current output can take now without blocking. */
static size_t out_room(void)
{
    int o = output();
    if (o == OUT_SINK) {
        uint64_t inflight = sink_sent - sink_acked;
        return inflight >= AUDIO_SINK_WINDOW ? 0 : (size_t)(AUDIO_SINK_WINDOW - inflight);
    }
    if (o == OUT_NONE) {
        uint64_t due = (now_ms() - null_t0_ms) * (AUDIO_RATE / 1000) + NULL_AHEAD;
        return null_written >= due ? 0 : (size_t)(due - null_written);
    }
    return PERIOD; /* /dev/audio: the write blocks while the device buffer is full (poll says when) */
}

static bool any_data(void)
{
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (clients[i] && !clients[i]->sink && clients[i]->len > 0)
            return true;
    return false;
}

static bool mix_period(void)
{
    static int32_t acc[PERIOD * 2];
    static int16_t out[PERIOD * 2];
    if (paused)
        return false;
    size_t frames = 0;
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (clients[i] && !clients[i]->sink && clients[i]->len / 4 > frames)
            frames = clients[i]->len / 4;
    if (frames > PERIOD)
        frames = PERIOD;
    size_t room = out_room();
    if (frames > room)
        frames = room;
    if (!frames)
        return false;
    memset(acc, 0, frames * 8);
    uint64_t users = 0;
    /* Test builds log what each period took from each client slot, so a
     * test can rebuild the exact output stream (media audio-mix): a client
     * that is behind contributes fewer frames, which shifts it against the
     * others. */
    char took[160];
    size_t tl = (size_t)snprintf(took, sizeof took, "MIXP n=%zu", frames);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        struct client *c = clients[i];
        if (!c || c->sink || !c->len)
            continue;
        users++;
        size_t have = c->len / 4 < frames ? c->len / 4 : frames;
        if (tl < sizeof took - 24)
            tl += (size_t)snprintf(took + tl, sizeof took - tl, " s%d=%zu", i, have);
        for (size_t f = 0; f < have * 2; f++) {
            size_t at = (c->head + f * 2) % QBYTES;
            int16_t s = (int16_t)(c->q[at] | c->q[(at + 1) % QBYTES] << 8);
            acc[f] += c->volume == 100 ? s : s * c->volume / 100;
        }
        consume(c, have * 4);
    }
    if (users > mixed_clients_max)
        mixed_clients_max = users;
    aurora_test_event("%s", took);
    int m = sink_absvol() ? 100 : master; /* absolute volume: the device scales */
    for (size_t f = 0; f < frames * 2; f++) {
        int32_t v = m == 100 ? acc[f] : acc[f] * m / 100;
        out[f] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
    int o = output();
    if (o == OUT_SINK) {
        static uint8_t msg[MIX_HDR + PERIOD * 4];
        msg[0] = 'p';
        msg[1] = MIX_PROTO_VERSION;
        memcpy(msg + MIX_HDR, out, frames * 4);
        if (write(clients[sink]->fd, msg, MIX_HDR + frames * 4) == (ssize_t)(MIX_HDR + frames * 4)) {
            sink_sent += frames;
            written_total += frames * 4;
        }
    } else if (o == OUT_SPEAKERS) {
        ssize_t w = write(dev, out, frames * 4);
        if (w > 0)
            written_total += (uint64_t)w;
    } else {
        null_written += frames;
        written_total += frames * 4;
    }
    periods++;
    uint64_t wr, pl;
    out_counters(&wr, &pl);
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (clients[i] && clients[i]->want_drain && !clients[i]->len && !clients[i]->mark_set) {
            clients[i]->drain_mark = wr;
            clients[i]->mark_set = true;
        }
    return true;
}

static void check_drains(void)
{
    uint64_t wr, pl;
    out_counters(&wr, &pl);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        struct client *c = clients[i];
        if (!c || !c->want_drain || c->len)
            continue;
        if (!c->mark_set) {
            c->drain_mark = wr;
            c->mark_set = true;
        }
        if (pl >= c->drain_mark) {
            send_byte(c, 'd', NULL, 0);
            c->want_drain = false;
            c->mark_set = false;
        }
    }
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    dev = open("/dev/audio", O_WRONLY);
    struct aurora_audioinfo ai;
    memset(&ai, 0, sizeof ai);
    if (dev >= 0)
        ioctl(dev, AURORA_AUDIO_GETINFO, &ai);
    int lfd = aurora_local_listen(AUDIO_SOCKET, 8, O_CLOEXEC | O_NONBLOCK);
    if (lfd < 0) {
        printf("mixer: cannot listen on %s: %s\n", AUDIO_SOCKET, strerror(errno));
        return 1;
    }
    null_t0_ms = now_ms();
    power_fd = open("/dev/power", O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (dev >= 0)
        printf("mixer: %u Hz %u-bit %u channels on codec %s, %u-byte device buffer; listening on %s\n", ai.rate,
               ai.bits, ai.channels, ai.codec, ai.buffer_bytes, AUDIO_SOCKET);
    else
        printf("mixer: no /dev/audio (%s); waiting for a Bluetooth output; listening on %s\n", strerror(errno),
               AUDIO_SOCKET);
    aurora_test_event("MIXER_READY rate=%u codec=%s", dev >= 0 ? ai.rate : AUDIO_RATE, dev >= 0 ? ai.codec : "none");
    int last_out = -1;
    for (;;) {
        struct pollfd pf[MAX_CLIENTS + 3]; /* listen, /dev/power, clients, /dev/audio */
        int map[MAX_CLIENTS + 3], n = 0;
        bool have_data = any_data() && !paused && !suspended, draining = false; /* 1.4: nothing while suspended */
        pf[n].fd = lfd;
        pf[n].events = POLLIN;
        map[n++] = -1;
        if (power_fd >= 0) {
            pf[n].fd = power_fd;
            pf[n].events = POLLIN;
            map[n++] = -3;
        }
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (!clients[i])
                continue;
            draining |= clients[i]->want_drain;
            pf[n].fd = clients[i]->fd;
            pf[n].events = POLLIN;
            map[n++] = i;
        }
        int o = output();
        if (o != last_out && o == OUT_NONE && last_out >= 0) {
            null_t0_ms = now_ms(); /* the null clock restarts from here */
            null_written = 0;
        }
        last_out = o;
        if (have_data && o == OUT_SPEAKERS) {
            pf[n].fd = dev;
            pf[n].events = POLLOUT;
            map[n++] = -2;
        }
        /* the sink and the null output have no descriptor to wait on for room: poll briefly */
        int timeout = draining ? 20 : have_data ? (o == OUT_SPEAKERS ? 50 : 10) : 1000;
        poll(pf, (nfds_t)n, timeout);
        for (int k = 0; k < n; k++) {
            if (!pf[k].revents)
                continue;
            if (map[k] == -1) {
                int fd;
                while ((fd = aurora_accept(lfd, O_CLOEXEC)) >= 0) {
                    int slot = -1;
                    for (int i = 0; i < MAX_CLIENTS; i++)
                        if (!clients[i]) {
                            slot = i;
                            break;
                        }
                    if (slot < 0) {
                        close(fd);
                        continue;
                    }
                    clients[slot] = calloc(1, sizeof(struct client));
                    if (!clients[slot]) {
                        close(fd);
                        continue;
                    }
                    clients[slot]->fd = fd;
                    clients[slot]->volume = 100;
                }
            } else if (map[k] == -3) {
                power_events();
            } else if (map[k] >= 0) {
                if (clients[map[k]])
                    handle(map[k]);
            }
        }
        /* Mix while the output has room (writes to /dev/audio block when it is full). */
        for (int rounds = 0; rounds < 4 && !suspended; rounds++)
            if (!any_data() || !mix_period())
                break;
        check_drains();
    }
}
