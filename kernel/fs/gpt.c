/* GPT parsing and building (see fs/gpt.h). Portable. */
#include "fs/gpt.h"
#include "lib.h"

const uint8_t GPT_TYPE_ESP[16] = { 0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
                                   0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B };
const uint8_t GPT_TYPE_AURORA[16] = { 0x2D, 0x3C, 0x5B, 0x6A, 0x1F, 0x8E, 0x7B, 0x4A,
                                      0x9C, 0x0D, 0x41, 0x55, 0x52, 0x30, 0x52, 0x4F };

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t *p) { return rd32(p) | (uint64_t)rd32(p + 4) << 32; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void wr64(uint8_t *p, uint64_t v) { wr32(p, (uint32_t)v); wr32(p + 4, (uint32_t)(v >> 32)); }

bool gpt_guid_eq(const uint8_t a[16], const uint8_t b[16]) { return !memcmp(a, b, 16); }

void gpt_guid_format(const uint8_t g[16], char out[37])
{
    static const char hx[] = "0123456789ABCDEF";
    /* data1..3 little endian, the rest big endian */
    static const int order[16] = { 3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15 };
    int o = 0;
    for (int i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            out[o++] = '-';
        out[o++] = hx[g[order[i]] >> 4];
        out[o++] = hx[g[order[i]] & 15];
    }
    out[o] = 0;
}

static bool zero_guid(const uint8_t *g)
{
    for (int i = 0; i < 16; i++)
        if (g[i])
            return false;
    return true;
}

/* Checks one header at `lba`; fills entry location on success. */
static bool header_ok(const uint8_t *h, uint64_t lba, uint64_t disk_sectors)
{
    if (memcmp(h, "EFI PART", 8))
        return false;
    uint32_t hsize = rd32(h + 12);
    if (hsize < 92 || hsize > 512)
        return false;
    uint8_t tmp[512];
    memcpy(tmp, h, hsize);
    wr32(tmp + 16, 0);
    if (crc32(tmp, hsize) != rd32(h + 16))
        return false;
    if (rd64(h + 24) != lba)
        return false;
    uint64_t first = rd64(h + 40), last = rd64(h + 48);
    uint32_t nent = rd32(h + 80), esz = rd32(h + 84);
    if (first > last || last >= disk_sectors || esz < 128 || esz > 512 || (esz & 7) || nent == 0 || nent > 1024)
        return false;
    uint64_t ent = rd64(h + 72);
    uint64_t ent_sectors = ((uint64_t)nent * esz + 511) / 512;
    if (ent < 2 || ent + ent_sectors > disk_sectors)
        return false;
    return true;
}

static int load(gpt_read_fn rd, void *ctx, const uint8_t *h, uint64_t disk_sectors, struct gpt_info *out)
{
    uint32_t nent = rd32(h + 80), esz = rd32(h + 84);
    uint64_t ent = rd64(h + 72);
    uint64_t bytes = (uint64_t)nent * esz;
    uint32_t crc = 0;
    uint8_t sec[512];
    out->nparts = 0;
    uint64_t done = 0;
    /* Stream the entries sector by sector (an entry never spans sectors
     * because esz divides 512 or is a multiple of it for valid tables; we
     * reassemble with a small buffer to be safe). */
    uint8_t entbuf[512];
    uint32_t have = 0;
    for (uint64_t s = 0; done < bytes; s++) {
        if (rd(ctx, ent + s, 1, sec))
            return GPT_E_IO;
        uint32_t take = (uint32_t)MIN((uint64_t)512, bytes - done);
        crc = crc32_update(crc, sec, take);
        for (uint32_t i = 0; i < take; i++) {
            entbuf[have++] = sec[i];
            if (have == esz) {
                have = 0;
                if (!zero_guid(entbuf) && out->nparts < GPT_MAX_PARTS) {
                    struct gpt_part *p = &out->parts[out->nparts];
                    memcpy(p->type, entbuf, 16);
                    memcpy(p->guid, entbuf + 16, 16);
                    p->first_lba = rd64(entbuf + 32);
                    p->last_lba = rd64(entbuf + 40);
                    p->attrs = rd64(entbuf + 48);
                    int k = 0;
                    for (int c = 0; c < 36; c++) {
                        uint16_t ch = (uint16_t)(entbuf[56 + 2 * c] | entbuf[57 + 2 * c] << 8);
                        if (!ch)
                            break;
                        p->name[k++] = ch < 128 && ch >= 32 ? (char)ch : '?';
                    }
                    p->name[k] = 0;
                    if (p->first_lba <= p->last_lba && p->last_lba < disk_sectors && p->first_lba >= 2)
                        out->nparts++;
                }
            }
        }
        done += take;
    }
    if (crc != rd32(h + 88))
        return GPT_E_CORRUPT;
    memcpy(out->disk_guid, h + 56, 16);
    out->first_usable = rd64(h + 40);
    out->last_usable = rd64(h + 48);
    return GPT_OK;
}

int gpt_parse(gpt_read_fn rd, void *ctx, uint64_t disk_sectors, struct gpt_info *out)
{
    memset(out, 0, sizeof *out);
    if (disk_sectors < 68)
        return GPT_E_NONE;
    uint8_t mbr[512], h[512];
    if (rd(ctx, 0, 1, mbr))
        return GPT_E_IO;
    bool protective = mbr[510] == 0x55 && mbr[511] == 0xAA;
    if (protective) {
        protective = false;
        for (int i = 0; i < 4; i++)
            if (mbr[446 + 16 * i + 4] == 0xEE)
                protective = true;
    }
    if (rd(ctx, 1, 1, h))
        return GPT_E_IO;
    bool primary = header_ok(h, 1, disk_sectors);
    if (!protective && !primary)
        return GPT_E_NONE;
    if (primary && load(rd, ctx, h, disk_sectors, out) == GPT_OK)
        return GPT_OK;
    /* Backup header: in the last sector (or where the primary says). */
    uint64_t alt = primary ? rd64(h + 32) : disk_sectors - 1;
    if (alt >= disk_sectors)
        alt = disk_sectors - 1;
    if (rd(ctx, alt, 1, h))
        return GPT_E_IO;
    if (!header_ok(h, alt, disk_sectors)) {
        if (!primary && memcmp(h, "EFI PART", 8))
            return protective ? GPT_E_CORRUPT : GPT_E_NONE;
        return GPT_E_CORRUPT;
    }
    int r = load(rd, ctx, h, disk_sectors, out);
    if (r == GPT_OK)
        out->used_backup = true;
    return r;
}

static void make_header(uint8_t *h, uint64_t my_lba, uint64_t alt_lba, uint64_t first, uint64_t last,
                        const uint8_t guid[16], uint64_t ent_lba, uint32_t ent_crc)
{
    memset(h, 0, 512);
    memcpy(h, "EFI PART", 8);
    wr32(h + 8, 0x00010000);
    wr32(h + 12, 92);
    wr64(h + 24, my_lba);
    wr64(h + 32, alt_lba);
    wr64(h + 40, first);
    wr64(h + 48, last);
    memcpy(h + 56, guid, 16);
    wr64(h + 72, ent_lba);
    wr32(h + 80, GPT_ENTRIES);
    wr32(h + 84, GPT_ENTRY_SIZE);
    wr32(h + 88, ent_crc);
    wr32(h + 16, crc32(h, 92));
}

int gpt_build(uint64_t disk_sectors, const uint8_t disk_guid[16], const struct gpt_part *parts, int n,
              uint8_t *primary, uint8_t *backup)
{
    if (disk_sectors < 2 + 2 * GPT_ENTRY_SECTORS + 2 || n < 0 || n > GPT_ENTRIES)
        return GPT_E_ARGS;
    uint64_t first = 2 + GPT_ENTRY_SECTORS, last = disk_sectors - 2 - GPT_ENTRY_SECTORS;
    for (int i = 0; i < n; i++) {
        if (parts[i].first_lba < first || parts[i].last_lba > last || parts[i].first_lba > parts[i].last_lba)
            return GPT_E_ARGS;
        for (int j = 0; j < i; j++)
            if (parts[i].first_lba <= parts[j].last_lba && parts[j].first_lba <= parts[i].last_lba)
                return GPT_E_ARGS; /* overlap */
    }
    memset(primary, 0, 34 * 512);
    uint8_t *ents = primary + 2 * 512;
    for (int i = 0; i < n; i++) {
        uint8_t *e = ents + i * GPT_ENTRY_SIZE;
        memcpy(e, parts[i].type, 16);
        memcpy(e + 16, parts[i].guid, 16);
        wr64(e + 32, parts[i].first_lba);
        wr64(e + 40, parts[i].last_lba);
        wr64(e + 48, parts[i].attrs);
        for (int c = 0; c < 36 && parts[i].name[c]; c++)
            e[56 + 2 * c] = (uint8_t)parts[i].name[c];
    }
    uint32_t ecrc = crc32(ents, GPT_ENTRIES * GPT_ENTRY_SIZE);
    /* Protective MBR: one 0xEE partition covering the disk (capped). */
    uint8_t *mbr = primary;
    uint8_t *pe = mbr + 446;
    pe[1] = 0x00; pe[2] = 0x02; pe[3] = 0x00; /* CHS of LBA 1 */
    pe[4] = 0xEE;
    pe[5] = 0xFF; pe[6] = 0xFF; pe[7] = 0xFF;
    wr32(pe + 8, 1);
    wr32(pe + 12, disk_sectors - 1 > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)(disk_sectors - 1));
    mbr[510] = 0x55;
    mbr[511] = 0xAA;
    make_header(primary + 512, 1, disk_sectors - 1, first, last, disk_guid, 2, ecrc);
    memset(backup, 0, 33 * 512);
    memcpy(backup, ents, GPT_ENTRY_SECTORS * 512);
    make_header(backup + GPT_ENTRY_SECTORS * 512, disk_sectors - 1, 1, first, last, disk_guid,
                disk_sectors - 1 - GPT_ENTRY_SECTORS, ecrc);
    return GPT_OK;
}

/* ---- 1.7: MBR partition tables (USB sticks) ------------------------------------------ */

int mbr_parse(const uint8_t sec[512], uint64_t disk_sectors, struct mbr_part out[4])
{
    if (sec[510] != 0x55 || sec[511] != 0xAA)
        return -1;
    /* A volume boot sector (a stick formatted without a partition table)
     * also ends in 55 AA; its bytes 446..509 are boot code. */
    if (!memcmp(sec + 82, "FAT32   ", 8) || !memcmp(sec + 54, "FAT16   ", 8) || !memcmp(sec + 54, "FAT12   ", 8) ||
        !memcmp(sec + 3, "EXFAT   ", 8) || !memcmp(sec + 3, "NTFS    ", 8))
        return -1;
    int n = 0;
    for (int i = 0; i < 4; i++) {
        const uint8_t *e = sec + 446 + 16 * i;
        uint8_t status = e[0], type = e[4];
        uint32_t first = rd32(e + 8), count = rd32(e + 12);
        if (status != 0x00 && status != 0x80)
            return -1; /* not a partition table */
        if (type == 0 || count == 0)
            continue;
        if (type == 0xEE)
            return -1; /* a GPT's protective MBR: gpt_parse's job */
        if (type == 0x05 || type == 0x0F || type == 0x85)
            continue; /* extended partitions are not followed */
        if (first == 0 || (uint64_t)first + count > disk_sectors)
            return -1;
        out[n].type = type;
        out[n].first_lba = first;
        out[n].sectors = count;
        out[n].index = i + 1;
        n++;
    }
    /* overlapping entries: not a table Aurora trusts */
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if (out[i].first_lba < out[j].first_lba + out[j].sectors &&
                out[j].first_lba < out[i].first_lba + out[i].sectors)
                return -1;
    return n;
}
