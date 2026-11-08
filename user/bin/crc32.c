/* crc32 FILE...: prints "<crc32> <size> <file>" (the CRC-32 of zlib, as
 * Python's zlib.crc32). Used to compare files with the host (1.7). */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

static uint32_t table[256];

static void init(void)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        table[i] = c;
    }
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: crc32 FILE...\n");
        return 2;
    }
    init();
    int status = 0;
    static unsigned char buf[16384];
    for (int i = 1; i < argc; i++) {
        int fd = open(argv[i], O_RDONLY);
        if (fd < 0) {
            perror(argv[i]);
            status = 1;
            continue;
        }
        uint32_t c = 0xFFFFFFFFu;
        unsigned long long size = 0;
        long n;
        while ((n = read(fd, buf, sizeof buf)) > 0) {
            for (long k = 0; k < n; k++)
                c = table[(c ^ buf[k]) & 0xFF] ^ (c >> 8);
            size += (unsigned long long)n;
        }
        if (n < 0) {
            perror(argv[i]);
            status = 1;
        }
        close(fd);
        printf("%08x %llu %s\n", c ^ 0xFFFFFFFFu, size, argv[i]);
    }
    return status;
}
