/* storetest: workloads for tools/storage2_test.py (1.7). Results are test
 * events (@@...) on the serial line of test builds.
 *
 *   storetest quota DIR      as uid 1000 (started by root): fill DIR until
 *                            the quota refuses a write, check that nothing
 *                            beyond it was stored, then that freeing space
 *                            lets writing continue.
 *   storetest hotpull HOMEDIR MEDIADIR ROUNDS
 *                            alternate small files on /home (each durable
 *                            when close returns) and 64 KiB files on a
 *                            stick; keep going when the stick disappears;
 *                            stop ROUNDS rounds after the first failure.
 *   storetest waitfor PATH SECONDS
 *                            wait until PATH exists (a stick plugged in). */
#include <aurora.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static uint32_t table[256];
static uint32_t crc(const uint8_t *p, size_t n)
{
    if (!table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++)
        c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

/* Deterministic content: the host recomputes it. */
static void fill(uint8_t *p, size_t n, uint32_t seed)
{
    for (size_t i = 0; i < n; i++) {
        seed = seed * 1103515245u + 12345u;
        p[i] = (uint8_t)(seed >> 16);
    }
}

static int write_file(const char *path, const uint8_t *data, size_t n)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return -errno;
    ssize_t w = write(fd, data, n);
    int werr = w < 0 ? errno : 0;
    int c = close(fd);
    if (w < 0)
        return -werr;
    if ((size_t)w != n)
        return -EIO;
    return c < 0 ? -errno : 0;
}

static int quota(const char *dir)
{
    if (chown(dir, 1000, 1000) != 0) {
        aurora_test_event("QUOTATEST ok=0 step=chown errno=%d", errno);
        return 1;
    }
    if (setuid(1000) != 0) {
        aurora_test_event("QUOTATEST ok=0 step=setuid errno=%d", errno);
        return 1;
    }
    char path[256];
    snprintf(path, sizeof path, "%s/fill.bin", dir);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        aurora_test_event("QUOTATEST ok=0 step=open errno=%d", errno);
        return 1;
    }
    static uint8_t chunk[4096];
    memset(chunk, 'Q', sizeof chunk);
    long written = 0;
    int err = 0;
    for (int i = 0; i < 1000; i++) {
        ssize_t w = write(fd, chunk, sizeof chunk);
        if (w < 0) {
            err = errno;
            break;
        }
        written += w;
    }
    int cl = close(fd);
    struct stat st;
    stat(path, &st);
    /* a second file cannot take more space either */
    char other[256];
    snprintf(other, sizeof other, "%s/other.bin", dir);
    int e2 = write_file(other, chunk, 100);
    /* freeing space lets writing continue */
    unlink(path);
    int e3 = write_file(other, chunk, sizeof chunk);
    struct aurora_quota q;
    aurora_quota_get(1000, &q);
    bool ok = err == EDQUOT && cl == 0 && st.st_size == written && e2 == -EDQUOT && e3 == 0;
    aurora_test_event("QUOTATEST ok=%d written=%ld errno=%d size=%ld second=%d after_free=%d used=%llu limit=%llu",
                      ok ? 1 : 0, written, err, (long)st.st_size, e2, e3, (unsigned long long)q.used,
                      (unsigned long long)q.limit);
    printf("quota test: wrote %ld bytes, then %s\n", written, strerror(err));
    return ok ? 0 : 1;
}

static int hotpull(const char *home, const char *media, int rounds_after)
{
    static uint8_t small[3000], big[65536];
    int failed_at = -1;
    for (int i = 0; i < 10000; i++) {
        char path[300];
        snprintf(path, sizeof path, "%s/f%04d.txt", home, i);
        fill(small, sizeof small, (uint32_t)i);
        int r = write_file(path, small, sizeof small);
        aurora_test_event("HP home i=%d r=%d crc=%08x", i, r, crc(small, sizeof small));
        snprintf(path, sizeof path, "%s/big%04d.bin", media, i);
        fill(big, sizeof big, 0x10000u + (uint32_t)i);
        r = write_file(path, big, sizeof big);
        aurora_test_event("HP media i=%d r=%d", i, r);
        if (r != 0 && failed_at < 0)
            failed_at = i;
        if (failed_at >= 0 && i - failed_at >= rounds_after)
            break;
    }
    sync();
    aurora_test_event("HP done failed_at=%d", failed_at);
    return 0;
}

static int waitfor(const char *path, int seconds)
{
    struct stat st;
    for (int i = 0; i < seconds * 10; i++) {
        if (stat(path, &st) == 0) {
            aurora_test_event("WAITFOR path=%s ok=1", path);
            return 0;
        }
        usleep(100000);
    }
    aurora_test_event("WAITFOR path=%s ok=0", path);
    return 1;
}

int main(int argc, char **argv)
{
    if (argc == 4 && !strcmp(argv[1], "waitfor"))
        return waitfor(argv[2], atoi(argv[3]));
    if (argc == 3 && !strcmp(argv[1], "quota"))
        return quota(argv[2]);
    if (argc == 5 && !strcmp(argv[1], "hotpull"))
        return hotpull(argv[2], argv[3], atoi(argv[4]));
    fprintf(stderr, "usage: storetest quota DIR | hotpull HOMEDIR MEDIADIR ROUNDS\n");
    return 2;
}
