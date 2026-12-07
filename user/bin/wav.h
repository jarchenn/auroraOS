/* RIFF/WAVE header parser for `play` (header-only, portable: the host-side
 * fuzz target tools/fuzz/harness/fuzz_wav.c includes it too). The file is
 * untrusted: every chunk size comes from it. Reads through callbacks so
 * `play` can stream from a FILE and the fuzzer from memory. Factored out of
 * play.c when 0.8 and 0.9 were merged. */
#ifndef AURORA_WAV_H
#define AURORA_WAV_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct wav_info {
    uint16_t format, channels, bits;
    uint32_t rate;
    uint32_t data_len; /* as stored in the data chunk header (may exceed the file) */
};

/* read: up to n bytes into buf, returns the count (short = end of file).
 * skip: advance n bytes, returns 0 on success. */
typedef size_t (*wav_read_fn)(void *ctx, void *buf, size_t n);
typedef int (*wav_skip_fn)(void *ctx, uint64_t n);

enum { WAV_OK = 0, WAV_E_NOTWAV = -1, WAV_E_NODATA = -2, WAV_E_FMT = -3 };

#define WAV_MAX_CHUNKS 4096 /* chunks skipped before the data chunk */

static inline uint32_t wav_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static inline uint16_t wav_le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

/* Leaves the stream at the first byte of the data chunk's payload. */
static inline int wav_parse_header(wav_read_fn rd, wav_skip_fn skip, void *ctx, struct wav_info *out)
{
    memset(out, 0, sizeof *out);
    uint8_t h[12];
    if (rd(ctx, h, 12) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4))
        return WAV_E_NOTWAV;
    int have_fmt = 0;
    for (int n = 0; n < WAV_MAX_CHUNKS; n++) {
        uint8_t c[8];
        if (rd(ctx, c, 8) != 8)
            return WAV_E_NODATA;
        uint32_t sz = wav_le32(c + 4);
        if (!memcmp(c, "fmt ", 4)) {
            uint8_t b[40];
            if (sz < 16 || sz > sizeof b || rd(ctx, b, sz) != sz)
                return WAV_E_FMT;
            out->format = wav_le16(b);
            out->channels = wav_le16(b + 2);
            out->rate = wav_le32(b + 4);
            out->bits = wav_le16(b + 14);
            have_fmt = 1;
            if ((sz & 1) && skip(ctx, 1))
                return WAV_E_FMT;
        } else if (!memcmp(c, "data", 4)) {
            if (!have_fmt)
                return WAV_E_FMT; /* fmt must come first */
            out->data_len = sz;
            return WAV_OK;
        } else if (skip(ctx, (uint64_t)sz + (sz & 1))) { /* 64-bit: sz + pad never wraps */
            return WAV_E_NODATA;
        }
    }
    return WAV_E_NODATA;
}

#endif
