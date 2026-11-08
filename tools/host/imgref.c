/* 1.6: host-side image decoder for the media tests. Decodes a PNG or JPEG
 * with the same pinned stb_image the desktop links, and writes
 *
 *   imgref <in> <out.rgba>   ->  stdout "w h crc32", out = w*h RGBA bytes
 *
 * so tools/media_test.py can compare the decoder with the reference pixels
 * tools/mediagen.py encoded, and the guest's decode with this one. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#include "stb_image.h"

static uint32_t crc32(const uint8_t *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}

int main(int argc, char **argv)
{
    if (argc != 3)
        return 2;
    int w, h, n;
    uint8_t *px = stbi_load(argv[1], &w, &h, &n, 4);
    if (!px) {
        printf("error %s\n", stbi_failure_reason());
        return 1;
    }
    FILE *f = fopen(argv[2], "wb");
    fwrite(px, 1, (size_t)w * (size_t)h * 4, f);
    fclose(f);
    printf("%d %d %08x\n", w, h, crc32(px, (size_t)w * (size_t)h * 4));
    stbi_image_free(px);
    return 0;
}
