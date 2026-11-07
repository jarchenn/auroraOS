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

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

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
    uint8_t h[12];
    if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) {
        fprintf(stderr, "play: %s is not a WAV file\n", path);
        return 1;
    }
    uint16_t fmt = 0, ch = 0, bits = 0;
    uint32_t rate = 0, data_len = 0;
    for (;;) {
        uint8_t c[8];
        if (fread(c, 1, 8, f) != 8) {
            fprintf(stderr, "play: no data chunk\n");
            return 1;
        }
        uint32_t sz = le32(c + 4);
        if (!memcmp(c, "fmt ", 4)) {
            uint8_t b[40];
            if (sz < 16 || sz > sizeof b || fread(b, 1, sz, f) != sz)
                return 1;
            fmt = le16(b);
            ch = le16(b + 2);
            rate = le32(b + 4);
            bits = le16(b + 14);
            if (sz & 1)
                fgetc(f);
        } else if (!memcmp(c, "data", 4)) {
            data_len = sz;
            break;
        } else {
            fseek(f, (long)(sz + (sz & 1)), SEEK_CUR);
        }
    }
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
