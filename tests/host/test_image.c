/* 1.6: image decoding with limits (user/gui/common/image.c, stb_image
 * 2.30): a hand-built PNG decodes to exact pixels, a JPEG (written by
 * tools/mediagen.py's baseline encoder, 16x16, 4:2:0, quality 95) decodes
 * within a small error of its source, and damaged, truncated or oversized
 * inputs are refused (oversized ones from the header, before any pixel
 * memory is allocated). */
#include "harness.h"
#include "gui/image.h"
#include <stdlib.h>

const char *t_suite = "image";

static uint32_t crc_tab(uint32_t c, const uint8_t *p, size_t n)
{
    c = ~c;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}

static void be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

/* A PNG with one stored (uncompressed) deflate block; RGB, filter 0. The
 * header may claim another size than the data has. */
static size_t make_png(uint8_t *out, uint32_t w, uint32_t h, const uint8_t *rgb, uint32_t claim_w, uint32_t claim_h)
{
    size_t o = 8;
    memcpy(out, "\x89PNG\r\n\x1a\n", 8);
    uint8_t ihdr[13] = { 0 };
    be32(ihdr, claim_w);
    be32(ihdr + 4, claim_h);
    ihdr[8] = 8;
    ihdr[9] = 2;
    be32(out + o, 13);
    memcpy(out + o + 4, "IHDR", 4);
    memcpy(out + o + 8, ihdr, 13);
    be32(out + o + 21, crc_tab(0, out + o + 4, 17));
    o += 25;
    size_t raw = (size_t)h * (1 + 3 * w);
    uint8_t *z = malloc(raw + 11);
    size_t zo = 0;
    z[zo++] = 0x78;
    z[zo++] = 0x01;
    z[zo++] = 1; /* final stored block */
    z[zo++] = (uint8_t)raw;
    z[zo++] = (uint8_t)(raw >> 8);
    z[zo++] = (uint8_t)~raw;
    z[zo++] = (uint8_t)(~raw >> 8);
    uint32_t a = 1, b = 0;
    for (uint32_t y = 0; y < h; y++) {
        z[zo++] = 0;
        b = (b + a) % 65521;
        for (uint32_t i = 0; i < 3 * w; i++) {
            uint8_t v = rgb[y * 3 * w + i];
            z[zo++] = v;
            a = (a + v) % 65521;
            b = (b + a) % 65521;
        }
    }
    be32(z + zo, (b << 16) | a);
    zo += 4;
    be32(out + o, (uint32_t)zo);
    memcpy(out + o + 4, "IDAT", 4);
    memcpy(out + o + 8, z, zo);
    be32(out + o + 8 + zo, crc_tab(0, out + o + 4, 4 + zo));
    o += 12 + zo;
    be32(out + o, 0);
    memcpy(out + o + 4, "IEND", 4);
    be32(out + o + 8, crc_tab(0, out + o + 4, 4));
    o += 12;
    free(z);
    return o;
}

TEST(png_exact)
{
    enum { W = 7, H = 5 };
    uint8_t rgb[W * H * 3];
    for (int i = 0; i < W * H * 3; i++)
        rgb[i] = (uint8_t)(i * 37 + 11);
    static uint8_t png[4096];
    size_t n = make_png(png, W, H, rgb, W, H);
    CHECK_EQ(image_format_of(png, n), IMAGE_PNG);
    struct image img;
    CHECK_EQ(image_decode(png, n, &img), IMAGE_OK);
    CHECK_EQ(img.w, W);
    CHECK_EQ(img.h, H);
    int bad = 0;
    for (int i = 0; i < W * H && img.rgba; i++)
        bad += img.rgba[i * 4] != rgb[i * 3] || img.rgba[i * 4 + 1] != rgb[i * 3 + 1] ||
               img.rgba[i * 4 + 2] != rgb[i * 3 + 2] || img.rgba[i * 4 + 3] != 255;
    CHECK_EQ(bad, 0);
    CHECK_EQ(image_crc(&img), crc_tab(0, img.rgba, (size_t)W * H * 4));
    image_free(&img);
    CHECK(img.rgba == NULL);
    /* Every truncation before the end of the image data is refused (and
     * must not crash); only the 12-byte IEND chunk is optional. */
    long refused = 0;
    for (size_t k = 0; k < n - 12; k++) {
        struct image t;
        int r = image_decode(png, k, &t);
        refused += r != IMAGE_OK;
        if (r == IMAGE_OK)
            image_free(&t);
    }
    CHECK_EQ(refused, (long long)(n - 12));
}

TEST(png_limits)
{
    uint8_t rgb[3] = { 1, 2, 3 };
    static uint8_t png[256];
    struct image img;
    size_t n = make_png(png, 1, 1, rgb, 100000, 100000); /* refused from the header */
    CHECK_EQ(image_decode(png, n, &img), IMAGE_ETOOBIG);
    n = make_png(png, 1, 1, rgb, 8192, 8192); /* 64 Mpixels > IMAGE_MAX_PIXELS */
    CHECK_EQ(image_decode(png, n, &img), IMAGE_ETOOBIG);
    n = make_png(png, 1, 1, rgb, 0, 1);
    CHECK(image_decode(png, n, &img) != IMAGE_OK);
    n = make_png(png, 1, 1, rgb, 2, 2); /* claims more pixels than the data holds */
    CHECK(image_decode(png, n, &img) != IMAGE_OK);
    CHECK_EQ(image_decode((const uint8_t *)"GIF89a....", 10, &img), IMAGE_EFORMAT);
    CHECK_EQ(image_decode(NULL, 0, &img), IMAGE_ETOOBIG);
    CHECK_EQ(image_decode(png, (size_t)IMAGE_MAX_FILE + 1, &img), IMAGE_ETOOBIG);
    CHECK_STR(image_strerror(IMAGE_ETOOBIG), "image too large");
}

static const uint8_t jpeg16[] = {
#include "jpeg16.inc"
};

TEST(jpeg_within_tolerance)
{
    struct image img;
    CHECK_EQ(image_format_of(jpeg16, sizeof jpeg16), IMAGE_JPEG);
    CHECK_EQ(image_decode(jpeg16, sizeof jpeg16, &img), IMAGE_OK);
    CHECK_EQ(img.w, 16);
    CHECK_EQ(img.h, 16);
    int worst = 0;
    long total = 0;
    for (int y = 0; y < 16 && img.rgba; y++)
        for (int x = 0; x < 16; x++) {
            int want[3] = { x * 16, y * 16, (x + y) * 8 };
            for (int c = 0; c < 3; c++) {
                int d = abs(img.rgba[(y * 16 + x) * 4 + c] - want[c]);
                worst = d > worst ? d : worst;
                total += d;
            }
        }
    CHECK(worst <= 24);
    CHECK(total / (16 * 16 * 3) <= 4);
    printf("  jpeg 16x16 4:2:0 q95: max error %d, mean %.2f\n", worst, total / 768.0);
    image_free(&img);
    /* Truncations and single-byte corruptions are handled (no crash under
     * ASan/UBSan); most are refused. */
    static uint8_t buf[sizeof jpeg16];
    for (size_t k = 0; k < sizeof jpeg16; k += 3) {
        struct image t;
        if (image_decode(jpeg16, k, &t) == IMAGE_OK)
            image_free(&t);
        memcpy(buf, jpeg16, sizeof buf);
        buf[k] ^= 0x5A;
        if (image_decode(buf, sizeof buf, &t) == IMAGE_OK)
            image_free(&t);
    }
    CHECK(1);
}

void run_tests(void)
{
    RUN(png_exact);
    RUN(png_limits);
    RUN(jpeg_within_tolerance);
}
