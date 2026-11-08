/* play: plays a PCM WAV file through the mixer service (0.8h).
 *
 *   play [-v VOLUME] [-m MASTER] FILE.wav
 *   play -s            prints the mixer's and the device's statistics
 *
 * 16-bit PCM at 48 kHz, mono (duplicated to both channels) or stereo.
 * Other rates are refused: there is no resampler. Waits until the sound
 * has played. */
#include <aurora.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "wav.h"

#define WINDOW 3
#define CHUNK (16 * 1024)

static int conn = -1;
static char b[512]; /* last reply */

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

int main(int argc, char **argv)
{
    int vol = -1, master = -1;
    bool stats = false;
    const char *path = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v") && i + 1 < argc)
            vol = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-m") && i + 1 < argc)
            master = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-s"))
            stats = true;
        else
            path = argv[i];
    }
    for (int tries = 0; tries < 50 && conn < 0; tries++) {
        conn = aurora_local_connect("system.audio", O_CLOEXEC);
        if (conn < 0)
            usleep(100000); /* the service may still be starting */
    }
    if (conn < 0) {
        fprintf(stderr, "play: no audio service (%s)\n", strerror(errno));
        return 1;
    }
    if (stats) {
        write(conn, "S", 1);
        int n = wait_reply('s');
        struct aurora_audioinfo ai;
        uint64_t w, p, mx;
        if (n < (int)(1 + sizeof ai + 24))
            return 1;
        memcpy(&ai, b + 1, sizeof ai);
        memcpy(&w, b + 1 + sizeof ai, 8);
        memcpy(&p, b + 1 + sizeof ai + 8, 8);
        memcpy(&mx, b + 1 + sizeof ai + 16, 8);
        printf("audio: codec %s, %u Hz %u-bit %u ch, device written %llu played %llu bytes, %llu underruns, "
               "%llu interrupts; mixer wrote %llu bytes in %llu periods, at most %llu clients mixed\n",
               ai.codec, ai.rate, ai.bits, ai.channels, (unsigned long long)ai.written, (unsigned long long)ai.played,
               (unsigned long long)ai.underruns, (unsigned long long)ai.interrupts, (unsigned long long)w,
               (unsigned long long)p, (unsigned long long)mx);
        return 0;
    }
    if (!path) {
        fprintf(stderr, "usage: play [-v VOLUME] [-m MASTER] FILE.wav | play -s\n");
        return 2;
    }
    if (master >= 0) {
        uint8_t m[2] = { 'M', (uint8_t)(master > 100 ? 100 : master) };
        write(conn, m, 2);
    }
    if (vol >= 0) {
        uint8_t m[2] = { 'V', (uint8_t)(vol > 100 ? 100 : vol) };
        write(conn, m, 2);
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        return 1;
    }
    struct wav_info wi;
    int wr = wav_parse_header(file_read, file_skip, f, &wi);
    if (wr == WAV_E_NOTWAV) {
        fprintf(stderr, "play: %s is not a WAV file\n", path);
        return 1;
    }
    if (wr != WAV_OK) {
        fprintf(stderr, "play: %s: %s\n", path, wr == WAV_E_FMT ? "bad or missing fmt chunk" : "no data chunk");
        return 1;
    }
    uint16_t fmt = wi.format, ch = wi.channels, bits = wi.bits;
    uint32_t rate = wi.rate, data_len = wi.data_len;
    if (fmt != 1 || bits != 16 || (ch != 1 && ch != 2) || rate != 48000) {
        fprintf(stderr, "play: need 16-bit PCM at 48000 Hz, mono or stereo (have format %u, %u-bit, %u ch, %u Hz)\n",
               fmt, bits, ch, rate);
        return 1;
    }
    static uint8_t in[CHUNK], msg[CHUNK + 1];
    uint32_t crc = 0;
    uint64_t frames = 0;
    int outstanding = 0;
    uint32_t left = data_len;
    size_t per = ch == 2 ? CHUNK : CHUNK / 2;
    while (left) {
        size_t want = left < per ? left : per;
        size_t n = fread(in, 1, want, f);
        if (!n)
            break;
        left -= (uint32_t)n;
        size_t out;
        if (ch == 2) {
            n &= ~(size_t)3;
            memcpy(msg + 1, in, n);
            out = n;
        } else {
            n &= ~(size_t)1;
            for (size_t i = 0; i < n / 2; i++) {
                memcpy(msg + 1 + i * 4, in + i * 2, 2);
                memcpy(msg + 3 + i * 4, in + i * 2, 2);
            }
            out = n * 2;
        }
        msg[0] = 'P';
        crc = crc32_update(crc, msg + 1, out);
        frames += out / 4;
        if (outstanding >= WINDOW) {
            wait_reply('A');
            outstanding--;
        }
        if (write(conn, msg, out + 1) != (ssize_t)(out + 1)) {
            perror("play: write");
            return 1;
        }
        outstanding++;
    }
    fclose(f);
    while (outstanding-- > 0)
        wait_reply('A');
    write(conn, "D", 1);
    wait_reply('d');
    printf("play: %llu frames (%.2f s) played, crc %08x\n", (unsigned long long)frames, frames / 48000.0, crc);
    aurora_test_event("PLAY frames=%llu crc=%08x", (unsigned long long)frames, crc);
    return 0;
}
