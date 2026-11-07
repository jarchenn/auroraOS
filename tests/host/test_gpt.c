/* GPT parse/build (kernel/fs/gpt.c): round trip, CRC checks, backup
 * header fallback, overlap and range refusal, damaged tables. */
#include "harness.h"
#include "fs/gpt.h"
#include <stdlib.h>

const char *t_suite = "gpt";

#define DISK (64 * 2048) /* 64 MiB */
static uint8_t *disk;

static int rd(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    (void)ctx;
    if (lba + count > DISK)
        return -1;
    memcpy(buf, disk + lba * 512, (size_t)count * 512);
    return 0;
}

static struct gpt_part mk(const uint8_t type[16], uint8_t id, uint64_t a, uint64_t b, const char *name)
{
    struct gpt_part p;
    memset(&p, 0, sizeof p);
    memcpy(p.type, type, 16);
    memset(p.guid, id, 16);
    p.first_lba = a;
    p.last_lba = b;
    strcpy(p.name, name);
    return p;
}

static void write_table(const struct gpt_part *parts, int n)
{
    uint8_t pri[34 * 512], bak[33 * 512], guid[16];
    memset(guid, 0xAB, 16);
    CHECK_EQ(gpt_build(DISK, guid, parts, n, pri, bak), GPT_OK);
    memcpy(disk, pri, sizeof pri);
    memcpy(disk + (uint64_t)(DISK - 33) * 512, bak, sizeof bak);
}

TEST(round_trip)
{
    memset(disk, 0, (size_t)DISK * 512);
    struct gpt_part p[2] = { mk(GPT_TYPE_ESP, 1, 2048, 2048 + 65535, "EFI system"),
                             mk(GPT_TYPE_AURORA, 2, 2048 + 65536, DISK - 34, "Aurora") };
    write_table(p, 2);
    struct gpt_info gi;
    CHECK_EQ(gpt_parse(rd, NULL, DISK, &gi), GPT_OK);
    CHECK_EQ(gi.nparts, 2);
    CHECK(!gi.used_backup);
    CHECK(gpt_guid_eq(gi.parts[0].type, GPT_TYPE_ESP));
    CHECK(gpt_guid_eq(gi.parts[1].type, GPT_TYPE_AURORA));
    CHECK_EQ(gi.parts[0].first_lba, 2048);
    CHECK_EQ(gi.parts[1].last_lba, DISK - 34);
    CHECK_STR(gi.parts[0].name, "EFI system");
    CHECK_STR(gi.parts[1].name, "Aurora");
    CHECK_EQ(gi.first_usable, 34);
    CHECK_EQ(gi.last_usable, DISK - 34);
    CHECK_EQ(disk[510], 0x55);
    CHECK_EQ(disk[446 + 4], 0xEE);
    char s[37];
    gpt_guid_format(GPT_TYPE_ESP, s);
    CHECK_STR(s, "C12A7328-F81F-11D2-BA4B-00A0C93EC93B");
    gpt_guid_format(GPT_TYPE_AURORA, s);
    CHECK_STR(s, "6A5B3C2D-8E1F-4A7B-9C0D-41555230524F");
}

TEST(backup_used_when_primary_damaged)
{
    memset(disk, 0, (size_t)DISK * 512);
    struct gpt_part p[1] = { mk(GPT_TYPE_AURORA, 3, 100, 5000, "x") };
    write_table(p, 1);
    disk[512 + 30] ^= 1; /* primary header CRC now wrong */
    struct gpt_info gi;
    CHECK_EQ(gpt_parse(rd, NULL, DISK, &gi), GPT_OK);
    CHECK(gi.used_backup);
    CHECK_EQ(gi.nparts, 1);
    CHECK_EQ(gi.parts[0].first_lba, 100);
    /* damaged primary entries: also falls back */
    write_table(p, 1);
    disk[2 * 512 + 40] ^= 0xFF;
    CHECK_EQ(gpt_parse(rd, NULL, DISK, &gi), GPT_OK);
    CHECK(gi.used_backup);
    CHECK_EQ(gi.parts[0].last_lba, 5000);
    /* both damaged: refused */
    disk[(uint64_t)(DISK - 1) * 512 + 20] ^= 1;
    CHECK_EQ(gpt_parse(rd, NULL, DISK, &gi), GPT_E_CORRUPT);
}

TEST(no_gpt)
{
    memset(disk, 0, (size_t)DISK * 512);
    struct gpt_info gi;
    CHECK_EQ(gpt_parse(rd, NULL, DISK, &gi), GPT_E_NONE);
    /* an MBR disk (FAT partition) is not a GPT */
    disk[510] = 0x55;
    disk[511] = 0xAA;
    disk[446 + 4] = 0x0C;
    CHECK_EQ(gpt_parse(rd, NULL, DISK, &gi), GPT_E_NONE);
    /* protective MBR without valid headers: corrupt */
    disk[446 + 4] = 0xEE;
    CHECK_EQ(gpt_parse(rd, NULL, DISK, &gi), GPT_E_CORRUPT);
    CHECK_EQ(gpt_parse(rd, NULL, 10, &gi), GPT_E_NONE);
}

TEST(build_refuses_bad_layouts)
{
    uint8_t pri[34 * 512], bak[33 * 512], guid[16] = { 0 };
    struct gpt_part over[2] = { mk(GPT_TYPE_ESP, 1, 100, 200, "a"), mk(GPT_TYPE_AURORA, 2, 200, 300, "b") };
    CHECK_EQ(gpt_build(DISK, guid, over, 2, pri, bak), GPT_E_ARGS);
    struct gpt_part low[1] = { mk(GPT_TYPE_ESP, 1, 10, 200, "a") };
    CHECK_EQ(gpt_build(DISK, guid, low, 1, pri, bak), GPT_E_ARGS);
    struct gpt_part high[1] = { mk(GPT_TYPE_ESP, 1, 100, DISK - 33, "a") };
    CHECK_EQ(gpt_build(DISK, guid, high, 1, pri, bak), GPT_E_ARGS);
    struct gpt_part inv[1] = { mk(GPT_TYPE_ESP, 1, 500, 400, "a") };
    CHECK_EQ(gpt_build(DISK, guid, inv, 1, pri, bak), GPT_E_ARGS);
    CHECK_EQ(gpt_build(40, guid, NULL, 0, pri, bak), GPT_E_ARGS);
}

TEST(entries_out_of_range_are_dropped)
{
    memset(disk, 0, (size_t)DISK * 512);
    struct gpt_part p[2] = { mk(GPT_TYPE_ESP, 1, 100, 200, "a"), mk(GPT_TYPE_AURORA, 2, 300, 400, "b") };
    write_table(p, 2);
    /* a disk that shrank: header ranges now invalid -> refused */
    struct gpt_info gi;
    CHECK(gpt_parse(rd, NULL, 350, &gi) != GPT_OK);
}

/* 1.7: MBR tables of USB sticks */
TEST(mbr_tables)
{
    uint8_t s[512];
    struct mbr_part p[4];
    memset(s, 0, sizeof s);
    CHECK_EQ(mbr_parse(s, 100000, p), -1); /* no signature */
    s[510] = 0x55;
    s[511] = 0xAA;
    CHECK_EQ(mbr_parse(s, 100000, p), 0);  /* a table without partitions */
    uint8_t *e = s + 446;
    e[0] = 0x80;
    e[4] = 0x0C; /* FAT32 LBA */
    e[8] = 0x00; e[9] = 0x08; /* first 2048 */
    e[12] = 0x00; e[13] = 0x00; e[14] = 0x01; /* 65536 sectors */
    e = s + 446 + 16;
    e[4] = 0x83;
    e[8] = 0x00; e[9] = 0x08; e[10] = 0x01; /* 67584 */
    e[12] = 0x00; e[13] = 0x40; /* 16384 */
    CHECK_EQ(mbr_parse(s, 100000, p), 2);
    CHECK_EQ(p[0].type, 0x0C);
    CHECK_EQ(p[0].first_lba, 2048);
    CHECK_EQ(p[0].sectors, 65536);
    CHECK_EQ(p[1].index, 2);
    CHECK_EQ(mbr_parse(s, 70000, p), -1); /* beyond the disk */
    e[9] = 0x09; e[10] = 0x00;            /* 2304: overlaps the first */
    CHECK_EQ(mbr_parse(s, 100000, p), -1);
    e[9] = 0x08; e[10] = 0x01;
    s[446 + 32] = 0x7F; /* bad status byte: boot code, not a table */
    CHECK_EQ(mbr_parse(s, 100000, p), -1);
    s[446 + 32] = 0;
    memcpy(s + 82, "FAT32   ", 8); /* a superfloppy FAT32 volume */
    CHECK_EQ(mbr_parse(s, 100000, p), -1);
    memset(s + 82, 0, 8);
    s[446 + 4] = 0xEE; /* protective MBR */
    CHECK_EQ(mbr_parse(s, 100000, p), -1);
}

void run_tests(void)
{
    RUN(mbr_tables);
    disk = calloc(DISK, 512);
    RUN(round_trip);
    RUN(backup_used_when_primary_damaged);
    RUN(no_gpt);
    RUN(build_refuses_bad_layouts);
    RUN(entries_out_of_range_are_dropped);
    free(disk);
}
