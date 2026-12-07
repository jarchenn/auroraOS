/* 0.9e: crash-consistency workload. Writes a series of files into /home,
 * fsyncs each, and after every successful fsync emits a write-log mark
 *   FSYNCED path=<p> crc=<hex> len=<n>
 * (through SYS_HARDEN, which the block write log carries). The host harness
 * (tools/crashcheck.py) replays prefixes of the write log and checks that
 * every file the guest reported fsynced is present and intact at each cut.
 * Usage: crashgen <rounds> [files] [maxbytes] */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <aurora.h>
#include <aurora09.h>

/* CRC-32 (same polynomial as the kernel's) so the host can match. */
static uint32_t crc32(const uint8_t *d, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= d[i];
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(c & 1)));
    }
    return ~c;
}

static uint8_t buf[60 * 1024];

static int write_file(const char *path, const uint8_t *data, size_t n)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return -1;
    size_t off = 0;
    while (off < n) {
        long w = write(fd, data + off, n - off);
        if (w <= 0) {
            close(fd);
            return -1;
        }
        off += (size_t)w;
    }
    if (fsync(fd) != 0) {
        close(fd);
        return -1;
    }
    close(fd);
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    int rounds = argc > 1 ? atoi(argv[1]) : 40;
    int files = argc > 2 ? atoi(argv[2]) : 12;
    int maxb = argc > 3 ? atoi(argv[3]) : 20000;
    if (files > 64)
        files = 64;
    mkdir("/home/crash", 0755);
    uint32_t seed = 0x1234;
    for (int r = 0; r < rounds; r++) {
        int fi = r % files;
        char path[64];
        snprintf(path, sizeof path, "/home/crash/f%02d", fi);
        /* Deterministic pseudo-random content, size varies per round. */
        seed = seed * 1103515245u + 12345u + (uint32_t)r * 2654435761u;
        size_t n = 1 + (seed % (uint32_t)maxb);
        if (n > sizeof buf)
            n = sizeof buf;
        uint32_t s = seed ^ (uint32_t)(fi << 16);
        for (size_t i = 0; i < n; i++) {
            s = s * 1664525u + 1013904223u;
            buf[i] = (uint8_t)(s >> 24);
        }
        if (write_file(path, buf, n) != 0) {
            printf("crashgen: write %s failed: %s\n", path, strerror(errno));
            continue;
        }
        uint32_t c = crc32(buf, n);
        char mark[128];
        snprintf(mark, sizeof mark, "FSYNCED path=crash/%s crc=%08x len=%zu", path + 12, c, n);
        aurora_harden(AURORA_HARDEN_WLOG_MARK, (long)(uintptr_t)mark, NULL);
        printf("@@CRASHGEN path=crash/%s crc=%08x len=%zu\n", path + 12, c, n);
    }
    printf("@@CRASHGEN_DONE rounds=%d\n", rounds);
    return 0;
}
