/* Fuzz the GPT parser (kernel/fs/gpt.c, 0.8d). It reads the partition
 * table of every disk the kernel finds, before anything else trusts it.
 *
 * Input: byte 0 = flags, byte 1 = disk size (68 + 4*b sectors), then the
 * first bytes of the disk (protective MBR, primary header, entries). The
 * same bytes are mirrored at the end of the disk so the backup-header path
 * sees data too. Both headers carry CRC32s, which random mutation almost
 * never gets right, so flag bits make the harness repair them after
 * mutation (bit 0: the header at LBA 1, bit 1: the header in the last
 * sector; each fixes its entry-array CRC first, then its header CRC).
 * Contract checked: every sector the parser asks for lies inside the disk
 * (it is told the size), and every partition it reports lies inside too. */
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "fs/gpt.h"
#include "lib.h"

struct disk {
    uint8_t *img;
    uint64_t sectors;
};

static int rd(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    struct disk *d = ctx;
    if (count == 0 || lba >= d->sectors || count > d->sectors - lba)
        abort(); /* the parser asked for a sector outside the disk */
    memcpy(buf, d->img + lba * 512, (size_t)count * 512);
    return 0;
}

static uint32_t g32(const uint8_t *p) { return (uint32_t)p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t g64(const uint8_t *p) { return g32(p) | (uint64_t)g32(p + 4) << 32; }
static void p32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static void fix_header(struct disk *d, uint64_t lba)
{
    uint8_t *h = d->img + lba * 512;
    uint32_t hsize = g32(h + 12);
    uint64_t ent = g64(h + 72);
    uint64_t bytes = (uint64_t)g32(h + 80) * g32(h + 84);
    if (ent < d->sectors && bytes <= (d->sectors - ent) * 512)
        p32(h + 88, crc32(d->img + ent * 512, (size_t)bytes));
    if (hsize >= 20 && hsize <= 512) {
        p32(h + 16, 0);
        p32(h + 16, crc32(h, hsize));
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 2)
        return 0;
    uint8_t flags = data[0];
    uint64_t sectors = 68 + 4 * (uint64_t)data[1];
    const uint8_t *in = data + 2;
    size_t len = size - 2;
    if (len > sectors * 512)
        len = sectors * 512;
    struct disk d = { calloc(sectors, 512), sectors };
    if (!d.img)
        return 0;
    memcpy(d.img, in, len);
    /* mirror the input's sectors at the end of the disk (backup header + entries) */
    size_t tail = (len + 511) / 512;
    if (tail < sectors) {
        size_t start = (size_t)(sectors - tail) * 512;
        for (size_t i = 0; i < len && start + i < sectors * 512; i++)
            if (start + i >= tail * 512)
                d.img[start + i] = in[i];
    }
    if (flags & 1)
        fix_header(&d, 1);
    if (flags & 2)
        fix_header(&d, sectors - 1);
    struct gpt_info info;
    if (gpt_parse(rd, &d, sectors, &info) == GPT_OK) {
        if (info.nparts < 0 || info.nparts > GPT_MAX_PARTS)
            abort();
        for (int i = 0; i < info.nparts; i++) {
            const struct gpt_part *p = &info.parts[i];
            if (p->first_lba > p->last_lba || p->last_lba >= sectors)
                abort(); /* a partition outside the disk was accepted */
            if (strlen(p->name) > 36)
                abort();
            char g[37];
            gpt_guid_format(p->guid, g);
        }
    }
    free(d.img);
    return 0;
}
