/* record (1.6): captures audio from /dev/audioin (48 kHz, 16-bit,
 * stereo) for a number of seconds into a WAV file and reports what
 * arrived:
 *
 *   record SECONDS FILE.wav
 *
 * Output: "record: N frames in M ms (R Hz), peak P, nonzero Z, crc C,
 * overruns O, interrupts I", after "record: capturing S s". The capture
 * runs from open to close; the reported rate is frames over the elapsed
 * guest-clock time, which runs slow when QEMU's host is busy. */
#include <aurora.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static void le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

int main(int argc, char **argv)
{
    if (argc != 3 || atoi(argv[1]) <= 0 || atoi(argv[1]) > 60) {
        fprintf(stderr, "usage: record SECONDS(1-60) FILE.wav\n");
        return 2;
    }
    int secs = atoi(argv[1]);
    int fd = open("/dev/audioin", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "record: /dev/audioin: %s\n", strerror(errno));
        return 1;
    }
    FILE *out = fopen(argv[2], "wb");
    if (!out) {
        perror(argv[2]);
        return 1;
    }
    uint8_t hdr[44] = "RIFF\0\0\0\0WAVEfmt ";
    le32(hdr + 16, 16);
    hdr[20] = 1; /* PCM */
    hdr[22] = 2; /* channels */
    le32(hdr + 24, 48000);
    le32(hdr + 28, 48000 * 4);
    hdr[32] = 4;
    hdr[34] = 16;
    memcpy(hdr + 36, "data", 4);
    fwrite(hdr, 1, sizeof hdr, out);
    /* the test times the capture on the host from this line to the result
     * (the guest clock loses PIT ticks when the host is busy) */
    printf("record: capturing %d s\n", secs);
    fflush(stdout);
    uint64_t t0 = now_ms(), want = (uint64_t)secs * 48000 * 4, got = 0, nonzero = 0;
    int peak = 0;
    uint32_t crc = 0;
    static uint8_t buf[16384];
    while (got < want) {
        size_t ask = (size_t)(want - got < sizeof buf ? want - got : sizeof buf);
        ssize_t n = read(fd, buf, ask);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "record: read: %s\n", strerror(errno));
            return 1;
        }
        if (n == 0)
            break;
        for (ssize_t i = 0; i + 1 < n; i += 2) {
            int16_t v = (int16_t)(buf[i] | buf[i + 1] << 8);
            int a = v < 0 ? -v : v;
            if (a > peak)
                peak = a;
            nonzero += v != 0;
        }
        crc = crc32_update(crc, buf, (size_t)n);
        fwrite(buf, 1, (size_t)n, out);
        got += (uint64_t)n;
    }
    uint64_t ms = now_ms() - t0;
    struct aurora_audioinfo ai;
    memset(&ai, 0, sizeof ai);
    ioctl(fd, AURORA_AUDIO_GETINFO, &ai);
    close(fd);
    le32(hdr + 4, (uint32_t)(36 + got));
    le32(hdr + 40, (uint32_t)got);
    fseek(out, 0, SEEK_SET);
    fwrite(hdr, 1, sizeof hdr, out);
    fclose(out);
    uint64_t frames = got / 4;
    printf("record: %llu frames in %llu ms (%llu Hz), peak %d, nonzero %llu, crc %08x, overruns %llu, "
           "interrupts %llu\n",
           (unsigned long long)frames, (unsigned long long)ms,
           (unsigned long long)(ms ? frames * 1000 / ms : 0), peak, (unsigned long long)nonzero, crc,
           (unsigned long long)ai.underruns, (unsigned long long)ai.interrupts);
    return 0;
}
