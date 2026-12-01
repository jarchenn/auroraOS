#ifndef AURORA_GUI_IMAGE_H
#define AURORA_GUI_IMAGE_H
/* 1.6: PNG and JPEG decoding (stb_image 2.30, pinned) behind limits that
 * hold for untrusted files: at most IMAGE_MAX_FILE bytes of input and
 * IMAGE_MAX_PIXELS pixels (checked from the header before any pixel
 * memory is allocated), PNG and JPEG only. Output is RGBA, 8 bits per
 * channel, rows top to bottom. Fuzzed by tools/fuzz/harness/fuzz_png.c and
 * fuzz_jpeg.c through image_decode() itself. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define IMAGE_MAX_FILE (16u << 20)
#define IMAGE_MAX_DIM 8192
#define IMAGE_MAX_PIXELS (16u << 20)

enum image_format { IMAGE_UNKNOWN = 0, IMAGE_PNG, IMAGE_JPEG };
enum image_error { IMAGE_OK = 0, IMAGE_EFORMAT, IMAGE_ETOOBIG, IMAGE_ECORRUPT, IMAGE_ENOMEM, IMAGE_EIO };

struct image {
    int32_t w, h;
    uint8_t *rgba;       /* w * h * 4 bytes (malloc'd) */
    int format;          /* enum image_format */
    int channels;        /* in the file: 1..4 */
};

int image_format_of(const uint8_t *data, size_t len);
/* Decodes from memory; on success img->rgba must be freed with image_free. */
int image_decode(const uint8_t *data, size_t len, struct image *img);
int image_load(const char *path, struct image *img);
void image_free(struct image *img);
const char *image_strerror(int err);
uint32_t image_crc(const struct image *img); /* CRC-32 of the RGBA pixels */

#endif
