/* play: plays PCM WAV files through the mixer service (0.8h; 2.2 adds the
 * media keys, several files, looping, and volume/output commands).
 *
 *   play [-v VOLUME] [-m SYSTEM_VOLUME] [-t SECONDS] FILE.wav [FILE.wav ...]
 *   play -m N          sets the system volume (0-100) and exits
 *   play -q            prints the output (speakers, a Bluetooth headset), volume, pause state
 *   play -s            prints the mixer's and the device's statistics and the output
 *   play -k KEY        sends a media key: play, pause, playpause, next, prev, volup, voldown, mute
 *
 * 16-bit PCM at 48 kHz, mono (duplicated to both channels) or stereo.
 * Other rates are refused: there is no resampler. Waits until the sound
 * has played. With -t the file list repeats until SECONDS of audio have
 * been sent (the last file is cut exactly there). The media keys of a
 * Bluetooth headset reach here through the mixer: "next" skips to the next
 * file, "previous" restarts the current one; play/pause pause the mixer. */
#include <aurora.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "mixproto.h"
#include "audioproto.h"
#include "wav.h"

#define WINDOW 3
#define CHUNK (16 * 1024)

static int conn = -1;
static char b[512]; /* last reply */
static int skip_to; /* 2.2: 0 none, 1 next file, -1 restart this file */

static void on_key(uint8_t op)
{
    printf("play: media key %#x\n", op);
    aurora_test_event("PLAY_KEY op=%#x", op);
    if (op == AUDIO_KEY_NEXT)
        skip_to = 1;
    else if (op == AUDIO_KEY_PREV)
        skip_to = -1;
}

/* 1.0b: every message is [tag, MIX_PROTO_VERSION, payload] */
static void send_msg(char tag, const void *payload, size_t n)
{
    uint8_t m[MIX_HDR + 8] = { (uint8_t)tag, MIX_PROTO_VERSION };
    if (n > 8)
        n = 8;
    if (n)
        memcpy(m + MIX_HDR, payload, n);
    write(conn, m, MIX_HDR + n);
}

static int wait_reply(char want)
{
    for (;;) {
        ssize_t n = read(conn, b, sizeof b);
        if (n <= 0) {
            fprintf(stderr, "play: the mixer closed the connection\n");
            exit(1);
        }
        if (b[0] == want)
            return (int)n;
        if (b[0] == 'k' && n >= MIX_HDR + 1) {
            on_key((uint8_t)b[MIX_HDR]);
            continue;
        }
        if (b[0] == 'E') {
            fprintf(stderr, "play: the mixer refused data\n");
            exit(1);
        }
    }
}

static size_t file_read(void *ctx, void *buf, size_t n) { return fread(buf, 1, n, ctx); }

static int file_skip(void *ctx, uint64_t n)
{
    /* fseek takes a long; step in pieces so a 4 GiB chunk size cannot wrap. */
    while (n) {
        long step = n > 0x40000000u ? 0x40000000L : (long)n;
        if (fseek(ctx, step, SEEK_CUR))
            return -1;
        n -= (uint64_t)step;
    }
    return 0;
}

static int key_code(const char *k)
{
    static const struct {
        const char *name;
        int op;
    } keys[] = { { "play", AUDIO_KEY_PLAY },       { "pause", AUDIO_KEY_PAUSE },     { "playpause", AUDIO_KEY_PLAYPAUSE },
                 { "next", AUDIO_KEY_NEXT },       { "prev", AUDIO_KEY_PREV },       { "volup", AUDIO_KEY_VOLUP },
                 { "voldown", AUDIO_KEY_VOLDOWN }, { "mute", AUDIO_KEY_MUTE },       { "stop", AUDIO_KEY_STOP } };
    for (size_t i = 0; i < sizeof keys / sizeof *keys; i++)
        if (!strcmp(k, keys[i].name))
            return keys[i].op;
    return -1;
}

static int outstanding;
static uint32_t crc;
static uint64_t frames, limit_frames;

/* Streams one file; returns 0 at its end (or a skip), 1 when the -t limit was reached, -1 on error. */
static int play_file(const char *path, int index)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        return -1;
    }
    struct wav_info wi;
    int wr = wav_parse_header(file_read, file_skip, f, &wi);
    if (wr == WAV_E_NOTWAV) {
        fprintf(stderr, "play: %s is not a WAV file\n", path);
        fclose(f);
        return -1;
    }
    if (wr != WAV_OK) {
        fprintf(stderr, "play: %s: %s\n", path, wr == WAV_E_FMT ? "bad or missing fmt chunk" : "no data chunk");
        fclose(f);
        return -1;
    }
    uint16_t fmt = wi.format, ch = wi.channels, bits = wi.bits;
    uint32_t rate = wi.rate, data_len = wi.data_len;
    if (fmt != 1 || bits != 16 || (ch != 1 && ch != 2) || rate != 48000) {
        fprintf(stderr, "play: need 16-bit PCM at 48000 Hz, mono or stereo (have format %u, %u-bit, %u ch, %u Hz)\n",
                fmt, bits, ch, rate);
        fclose(f);
        return -1;
    }
    long data_start = ftell(f);
    aurora_test_event("PLAY_FILE i=%d path=%s", index, path);
    static uint8_t in[CHUNK], msg[CHUNK + MIX_HDR];
    uint32_t left = data_len;
    size_t per = ch == 2 ? CHUNK : CHUNK / 2;
    int ret = 0;
    while (left) {
        if (skip_to) {
            int s = skip_to;
            skip_to = 0;
            if (s > 0)
                break; /* next file */
            fseek(f, data_start, SEEK_SET); /* previous: from the start */
            left = data_len;
            aurora_test_event("PLAY_FILE i=%d path=%s restarted=1", index, path);
        }
        size_t want = left < per ? left : per;
        size_t n = fread(in, 1, want, f);
        if (!n)
            break;
        left -= (uint32_t)n;
        size_t out;
        if (ch == 2) {
            n &= ~(size_t)3;
            memcpy(msg + MIX_HDR, in, n);
            out = n;
        } else {
            n &= ~(size_t)1;
            for (size_t i = 0; i < n / 2; i++) {
                memcpy(msg + MIX_HDR + i * 4, in + i * 2, 2);
                memcpy(msg + MIX_HDR + 2 + i * 4, in + i * 2, 2);
            }
            out = n * 2;
        }
        if (limit_frames && frames + out / 4 >= limit_frames) {
            out = (size_t)(limit_frames - frames) * 4;
            ret = 1;
        }
        msg[0] = 'P';
        msg[1] = MIX_PROTO_VERSION;
        crc = crc32_update(crc, msg + MIX_HDR, out);
        frames += out / 4;
        if (outstanding >= WINDOW) {
            wait_reply('A');
            outstanding--;
        }
        if (out && write(conn, msg, out + MIX_HDR) != (ssize_t)(out + MIX_HDR)) {
            perror("play: write");
            fclose(f);
            return -1;
        }
        if (out)
            outstanding++;
        if (ret)
            break;
    }
    fclose(f);
    return ret;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    int vol = -1, master = -1;
    bool stats = false, q = false;
    const char *key = NULL;
    double seconds = 0;
    const char *paths[32];
    int npaths = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v") && i + 1 < argc)
            vol = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-m") && i + 1 < argc)
            master = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-t") && i + 1 < argc)
            seconds = atof(argv[++i]);
        else if (!strcmp(argv[i], "-k") && i + 1 < argc)
            key = argv[++i];
        else if (!strcmp(argv[i], "-s"))
            stats = true;
        else if (!strcmp(argv[i], "-q"))
            q = true;
        else if (npaths < 32)
            paths[npaths++] = argv[i];
    }
    for (int tries = 0; tries < 50 && conn < 0; tries++) {
        conn = aurora_local_connect(AUDIO_SOCKET, O_CLOEXEC);
        if (conn < 0)
            usleep(100000); /* the service may still be starting */
    }
    if (conn < 0) {
        fprintf(stderr, "play: no audio service (%s)\n", strerror(errno));
        return 1;
    }
    if (stats || q) {
        if (stats) {
            send_msg('S', NULL, 0);
            int n = wait_reply('s');
            struct aurora_audioinfo ai;
            uint64_t w, p, mx;
            if (n < (int)(MIX_HDR + sizeof ai + 24))
                return 1;
            memcpy(&ai, b + MIX_HDR, sizeof ai);
            memcpy(&w, b + MIX_HDR + sizeof ai, 8);
            memcpy(&p, b + MIX_HDR + sizeof ai + 8, 8);
            memcpy(&mx, b + MIX_HDR + sizeof ai + 16, 8);
            printf("audio: codec %s, %u Hz %u-bit %u ch, device written %llu played %llu bytes, %llu underruns, "
                   "%llu interrupts; mixer wrote %llu bytes in %llu periods, at most %llu clients mixed\n",
                   ai.codec[0] ? ai.codec : "none", ai.rate, ai.bits, ai.channels, (unsigned long long)ai.written,
                   (unsigned long long)ai.played, (unsigned long long)ai.underruns,
                   (unsigned long long)ai.interrupts, (unsigned long long)w, (unsigned long long)p,
                   (unsigned long long)mx);
        }
        send_msg('Q', NULL, 0);
        int n = wait_reply('q');
        b[n < (int)sizeof b ? n : (int)sizeof b - 1] = 0;
        printf("audio: %s\n", b + MIX_HDR);
        aurora_test_event("PLAY_QUERY %s", b + MIX_HDR);
        return 0;
    }
    if (key) {
        int op = key_code(key);
        if (op < 0) {
            fprintf(stderr, "play: unknown key %s\n", key);
            return 2;
        }
        uint8_t k = (uint8_t)op;
        send_msg('K', &k, 1);
        return 0;
    }
    if (master >= 0) {
        uint8_t m = (uint8_t)(master > 100 ? 100 : master);
        send_msg('M', &m, 1);
        if (!npaths) {
            send_msg('Q', NULL, 0); /* a round trip: the mixer has applied it when this returns */
            wait_reply('q');
            printf("play: system volume %d\n", master > 100 ? 100 : master);
            return 0;
        }
    }
    if (!npaths) {
        fprintf(stderr, "usage: play [-v VOLUME] [-m MASTER] [-t SECONDS] FILE.wav... | play -m N | play -q | "
                        "play -s | play -k KEY\n");
        return 2;
    }
    if (vol >= 0) {
        uint8_t v = (uint8_t)(vol > 100 ? 100 : vol);
        send_msg('V', &v, 1);
    }
    limit_frames = seconds > 0 ? (uint64_t)(seconds * 48000.0) : 0;
    int r = 0;
    for (;;) {
        for (int i = 0; i < npaths && r == 0; i++)
            r = play_file(paths[i], i);
        if (r || !limit_frames)
            break;
    }
    while (outstanding-- > 0)
        wait_reply('A');
    send_msg('D', NULL, 0);
    wait_reply('d');
    printf("play: %llu frames (%.2f s) played, crc %08x\n", (unsigned long long)frames, frames / 48000.0, crc);
    aurora_test_event("PLAY frames=%llu crc=%08x", (unsigned long long)frames, crc);
    return r < 0 ? 1 : 0;
}
