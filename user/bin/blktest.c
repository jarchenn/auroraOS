/* blktest: raw block-device check for the 0.8 hardware suite.
 *
 *   blktest info DEV                 prints the device's AURORA_BLK_GETINFO
 *   blktest write DEV LBA SECTORS SEED   writes a pattern in mixed request
 *                                    sizes (1, 3, 8, 24, 128 sectors), flushes
 *   blktest verify DEV LBA SECTORS SEED  reads it back (other sizes) and checks
 *
 * DEV is a name from /dev/disks (e.g. nvme0). Output: one "BLKTEST ..."
 * line (and the same as a test event). Only for scratch disks. */
#include <aurora.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static uint32_t rng(uint32_t *s)
{
    *s ^= *s << 13;
    *s ^= *s >> 17;
    *s ^= *s << 5;
    return *s;
}

static void pattern(uint8_t *buf, uint64_t lba, uint32_t n, uint32_t seed)
{
    for (uint32_t s = 0; s < n; s++) {
        uint32_t st = seed ^ (uint32_t)((lba + s) * 2654435761u) ^ 0x9E3779B9u;
        if (!st)
            st = 1;
        for (int i = 0; i < 512; i += 4) {
            uint32_t v = rng(&st);
            memcpy(buf + s * 512 + i, &v, 4);
        }
    }
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: blktest info|write|verify DEV [LBA SECTORS SEED]\n");
        return 2;
    }
    char path[64];
    snprintf(path, sizeof path, "/dev/disk/%s", argv[2]);
    int fd = open(path, strcmp(argv[1], "write") ? O_RDONLY : O_RDWR);
    if (fd < 0) {
        perror(path);
        return 1;
    }
    struct aurora_blkinfo bi;
    if (ioctl(fd, AURORA_BLK_GETINFO, &bi) < 0) {
        perror("ioctl");
        return 1;
    }
    if (!strcmp(argv[1], "info")) {
        printf("BLKTEST info name=%s sectors=%llu flags=%u parent=%s first=%llu model=%s\n", bi.name,
               (unsigned long long)bi.sectors, bi.flags, bi.parent[0] ? bi.parent : "-",
               (unsigned long long)bi.first_lba, bi.model);
        return 0;
    }
    if (argc < 6)
        return 2;
    uint64_t lba = strtoull(argv[3], NULL, 0), total = strtoull(argv[4], NULL, 0);
    uint32_t seed = (uint32_t)strtoul(argv[5], NULL, 0);
    if (lba + total > bi.sectors) {
        fprintf(stderr, "blktest: range beyond the device\n");
        return 1;
    }
    bool wr = !strcmp(argv[1], "write");
    static const uint32_t wsizes[] = { 1, 3, 8, 24, 128, 7, 64 };
    static const uint32_t rsizes[] = { 128, 5, 2, 31, 16, 1, 100 };
    const uint32_t *sizes = wr ? wsizes : rsizes;
    uint8_t *buf = malloc(128 * 512), *want = malloc(128 * 512);
    uint32_t crc = 0;
    uint64_t done = 0, t0 = aurora_uptime_ms();
    int bad = 0, k = 0;
    while (done < total) {
        uint32_t n = sizes[k++ % 7];
        if (n > total - done)
            n = (uint32_t)(total - done);
        uint64_t at = lba + done;
        if (lseek(fd, (off_t)(at * 512), SEEK_SET) < 0) {
            perror("lseek");
            return 1;
        }
        pattern(want, at, n, seed);
        if (wr) {
            if (write(fd, want, n * 512) != (ssize_t)(n * 512)) {
                perror("write");
                return 1;
            }
        } else {
            if (read(fd, buf, n * 512) != (ssize_t)(n * 512)) {
                perror("read");
                return 1;
            }
            if (memcmp(buf, want, n * 512))
                bad++;
        }
        crc = crc32_update(crc, want, n * 512);
        done += n;
    }
    if (wr && ioctl(fd, AURORA_BLK_FLUSH, 0) < 0) {
        perror("flush");
        return 1;
    }
    uint64_t ms = aurora_uptime_ms() - t0;
    printf("BLKTEST %s dev=%s sectors=%llu bad=%d crc=%08x ms=%llu\n", argv[1], bi.name,
           (unsigned long long)total, bad, crc, (unsigned long long)ms);
    aurora_test_event("BLKTEST op=%s dev=%s sectors=%llu bad=%d crc=%08x ms=%llu", argv[1], bi.name,
                      (unsigned long long)total, bad, crc, (unsigned long long)ms);
    close(fd);
    return bad ? 1 : 0;
}
