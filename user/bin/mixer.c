/* mixer: the user-space audio service (0.8h). Started by init when
 * /dev/audio exists; it is the device's only opener. Clients connect to
 * the local socket "system.audio" and send messages. Since 1.0 every
 * message in both directions starts with the tag and a version byte
 * (mixproto.h, docs/abi/audio-protocol.md); the payloads follow:
 *
 *   'P' + PCM      signed 16-bit LE stereo frames at 48 kHz (<= 16 KiB);
 *                  answered with 'A' once consumed (clients keep at most
 *                  MIX_WINDOW messages outstanding)
 *   'V' + uint8    this client's volume, 0-100 (default 100)
 *   'M' + uint8    master volume, 0-100 (default 100)
 *   'D'            answered with 'd' when everything this client sent has
 *                  been mixed and has played
 *   'S'            answered with 's' + struct aurora_audioinfo + mixer stats
 *
 * Mixing: per period of 1024 frames, each client's samples are scaled by
 * its volume and the master volume, summed in 32 bits and saturated to
 * 16 bits. With one client at 100/100 the output equals the input. When
 * no client has data, nothing is written and the device plays silence.
 *
 * 1.4: the mixer reads /dev/power. On "suspend" it stops feeding the
 * device (queued client data waits); on "resume" it carries on, and the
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
#include <unistd.h>
#include "mixproto.h"

#define SOCKET_NAME MIX_SOCKET
#define MAX_CLIENTS 8
#define PERIOD 1024 /* frames */
#define QBYTES (64 * 1024)

struct client {
    int fd;
    uint8_t q[QBYTES];
    size_t head, len;   /* queued PCM bytes */
    int volume;
    size_t msg_left[8]; /* bytes left of each queued message */
    int nmsg;
    bool want_drain;
    bool mark_set;
    uint64_t drain_mark; /* the device's `written` count when its data ended */
};

static struct client *clients[MAX_CLIENTS];
static int master = 100;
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

static void drop(int i)
{
    close(clients[i]->fd);
    free(clients[i]);
    clients[i] = NULL;
}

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
            master = buf[MIX_HDR] > 100 ? 100 : buf[MIX_HDR];
        break;
    case 'D':
        c->want_drain = true;
        break;
    case 'S': {
        struct aurora_audioinfo ai;
        memset(&ai, 0, sizeof ai);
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

static void mix_period(void)
{
    static int32_t acc[PERIOD * 2];
    static int16_t out[PERIOD * 2];
    size_t frames = 0;
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (clients[i] && clients[i]->len / 4 > frames)
            frames = clients[i]->len / 4;
    if (frames > PERIOD)
        frames = PERIOD;
    if (!frames)
        return;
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
        if (!c || !c->len)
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
    for (size_t f = 0; f < frames * 2; f++) {
        int32_t v = master == 100 ? acc[f] : acc[f] * master / 100;
        out[f] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
    ssize_t w = write(dev, out, frames * 4);
    if (w > 0)
        written_total += (uint64_t)w;
    periods++;
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (clients[i] && clients[i]->want_drain && !clients[i]->len && !clients[i]->mark_set) {
            struct aurora_audioinfo ai;
            if (ioctl(dev, AURORA_AUDIO_GETINFO, &ai) == 0) {
                clients[i]->drain_mark = ai.written;
                clients[i]->mark_set = true;
            }
        }
}

static void check_drains(void)
{
    struct aurora_audioinfo ai;
    if (ioctl(dev, AURORA_AUDIO_GETINFO, &ai) < 0)
        return;
    for (int i = 0; i < MAX_CLIENTS; i++) {
        struct client *c = clients[i];
        if (!c || !c->want_drain || c->len)
            continue;
        if (!c->mark_set) {
            c->drain_mark = ai.written;
            c->mark_set = true;
        }
        if (ai.played >= c->drain_mark) {
            send_byte(c, 'd', NULL, 0);
            c->want_drain = false;
            c->mark_set = false;
        }
    }
}

int main(void)
{
    dev = open("/dev/audio", O_WRONLY);
    if (dev < 0) {
        printf("mixer: /dev/audio: %s\n", strerror(errno));
        return 1;
    }
    struct aurora_audioinfo ai;
    ioctl(dev, AURORA_AUDIO_GETINFO, &ai);
    int lfd = aurora_local_listen(SOCKET_NAME, 8, O_CLOEXEC | O_NONBLOCK);
    if (lfd < 0) {
        printf("mixer: cannot listen on %s: %s\n", SOCKET_NAME, strerror(errno));
        return 1;
    }
    printf("mixer: %u Hz %u-bit %u channels on codec %s, %u-byte device buffer; listening on %s\n", ai.rate, ai.bits,
           ai.channels, ai.codec, ai.buffer_bytes, SOCKET_NAME);
    power_fd = open("/dev/power", O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    aurora_test_event("MIXER_READY rate=%u codec=%s", ai.rate, ai.codec);
    for (;;) {
        struct pollfd pf[MAX_CLIENTS + 3];
        int map[MAX_CLIENTS + 3], n = 0;
        bool have_data = false, draining = false;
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
            have_data |= clients[i]->len > 0;
            draining |= clients[i]->want_drain;
            pf[n].fd = clients[i]->fd;
            pf[n].events = POLLIN;
            map[n++] = i;
        }
        if (have_data && !suspended) {
            pf[n].fd = dev;
            pf[n].events = POLLOUT;
            map[n++] = -2;
        }
        poll(pf, (nfds_t)n, draining ? 20 : (have_data ? 50 : 1000));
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
        /* Mix while the device has room (writes block when it is full). */
        for (int rounds = 0; rounds < 4 && !suspended; rounds++) {
            bool any = false;
            for (int i = 0; i < MAX_CLIENTS; i++)
                any |= clients[i] && clients[i]->len > 0;
            if (!any)
                break;
            mix_period();
        }
        check_drains();
    }
}
