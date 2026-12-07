/* Fuzz the WAV header parser `play` uses (user/bin/wav.h, 0.8h). The input
 * is the file. Checks: no read outside the input, the parser stops (chunk
 * count bounded, skips never wrap), and on success the stream position is
 * inside or at the end of the file. */
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "../../../user/bin/wav.h"

struct mem {
    const uint8_t *d;
    size_t len;
    uint64_t pos;
};

static size_t m_read(void *ctx, void *buf, size_t n)
{
    struct mem *m = ctx;
    if (m->pos >= m->len)
        return 0;
    size_t k = m->len - (size_t)m->pos < n ? m->len - (size_t)m->pos : n;
    memcpy(buf, m->d + m->pos, k);
    m->pos += k;
    return k;
}

static int m_skip(void *ctx, uint64_t n)
{
    struct mem *m = ctx;
    if (n > UINT64_MAX - m->pos)
        abort(); /* a skip that wraps the position */
    m->pos += n; /* like fseek: past the end is allowed, reads then return 0 */
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    uint8_t *copy = malloc(size ? size : 1);
    if (!copy)
        return 0;
    memcpy(copy, data, size);
    struct mem m = { copy, size, 0 };
    struct wav_info wi;
    if (wav_parse_header(m_read, m_skip, &m, &wi) == WAV_OK) {
        if (m.pos > size)
            abort(); /* "data" was found, so its header was read from the file */
        uint8_t pcm[256];
        while (m_read(&m, pcm, sizeof pcm))
            ;
    }
    free(copy);
    return 0;
}
