/* 1.6: fuzz the JPEG path of the desktop's image decoder (image_decode in
 * user/gui/common/image.c: format check, header limits, stb_image 2.30
 * baseline and progressive JPEG). Same entry point as fuzz_png.c; a
 * separate target so each keeps its own corpus. */
#include <stdint.h>
#include <stddef.h>
#include "gui/image.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    struct image img;
    if (image_decode(data, size, &img) == IMAGE_OK) {
        volatile uint32_t sum = 0;
        for (size_t i = 0; i < (size_t)img.w * (size_t)img.h * 4; i += 61)
            sum += img.rgba[i];
        image_free(&img);
    }
    return 0;
}
