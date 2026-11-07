/* PNG/JPEG decoding with limits (gui/image.h). */
#include "gui/image.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_ASSERT(x) ((void)0)
#define STBI_MAX_DIMENSIONS IMAGE_MAX_DIM
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wunused-parameter"
#pragma clang diagnostic ignored "-Wsign-compare"
#pragma clang diagnostic ignored "-Wimplicit-fallthrough"
#include "stb_image.h"
#pragma clang diagnostic pop

int image_format_of(const uint8_t *d, size_t n)
{
    if (n >= 8 && !memcmp(d, "\x89PNG\r\n\x1a\n", 8))
        return IMAGE_PNG;
    if (n >= 3 && d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF)
        return IMAGE_JPEG;
    return IMAGE_UNKNOWN;
}

int image_decode(const uint8_t *data, size_t len, struct image *img)
{
    memset(img, 0, sizeof *img);
    if (!data || len > IMAGE_MAX_FILE || len > 0x7FFFFFFF)
        return IMAGE_ETOOBIG;
    int fmt = image_format_of(data, len);
    if (fmt == IMAGE_UNKNOWN)
        return IMAGE_EFORMAT;
    int w = 0, h = 0, n = 0;
    if (fmt == IMAGE_PNG && len >= 24) { /* IHDR width/height, big-endian */
        uint32_t pw = (uint32_t)data[16] << 24 | (uint32_t)data[17] << 16 | (uint32_t)data[18] << 8 | data[19];
        uint32_t ph = (uint32_t)data[20] << 24 | (uint32_t)data[21] << 16 | (uint32_t)data[22] << 8 | data[23];
        if (pw > IMAGE_MAX_DIM || ph > IMAGE_MAX_DIM)
            return IMAGE_ETOOBIG;
    }
    /* The header first: refuse huge images before allocating pixels. */
    if (!stbi_info_from_memory(data, (int)len, &w, &h, &n))
        return IMAGE_ECORRUPT;
    if (w <= 0 || h <= 0 || w > IMAGE_MAX_DIM || h > IMAGE_MAX_DIM || (uint64_t)w * (uint64_t)h > IMAGE_MAX_PIXELS)
        return IMAGE_ETOOBIG;
    int w2, h2, n2;
    uint8_t *px = stbi_load_from_memory(data, (int)len, &w2, &h2, &n2, 4);
    if (!px)
        return IMAGE_ECORRUPT;
    if (w2 != w || h2 != h) {
        stbi_image_free(px);
        return IMAGE_ECORRUPT;
    }
    img->w = w;
    img->h = h;
    img->rgba = px;
    img->format = fmt;
    img->channels = n2;
    return IMAGE_OK;
}

int image_load(const char *path, struct image *img)
{
    memset(img, 0, sizeof *img);
    FILE *f = fopen(path, "rb");
    if (!f)
        return IMAGE_EIO;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return IMAGE_EIO;
    }
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0) {
        fclose(f);
        return IMAGE_EIO;
    }
    if ((unsigned long)n > IMAGE_MAX_FILE) {
        fclose(f);
        return IMAGE_ETOOBIG;
    }
    uint8_t *buf = malloc((size_t)n ? (size_t)n : 1);
    if (!buf) {
        fclose(f);
        return IMAGE_ENOMEM;
    }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    int r = got == (size_t)n ? image_decode(buf, got, img) : IMAGE_EIO;
    free(buf);
    return r;
}

void image_free(struct image *img)
{
    if (img->rgba)
        stbi_image_free(img->rgba);
    memset(img, 0, sizeof *img);
}

const char *image_strerror(int err)
{
    switch (err) {
    case IMAGE_OK: return "ok";
    case IMAGE_EFORMAT: return "not a PNG or JPEG file";
    case IMAGE_ETOOBIG: return "image too large";
    case IMAGE_ECORRUPT: return "damaged or unsupported image";
    case IMAGE_ENOMEM: return "out of memory";
    default: return "cannot read the file";
    }
}

uint32_t image_crc(const struct image *img)
{
    uint32_t c = 0xFFFFFFFFu;
    size_t n = (size_t)img->w * (size_t)img->h * 4;
    for (size_t i = 0; i < n; i++) {
        c ^= img->rgba[i];
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}
