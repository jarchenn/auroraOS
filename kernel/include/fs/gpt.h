#ifndef AURORA_GPT_H
#define AURORA_GPT_H
#include "types.h"

/* GUID Partition Table (UEFI 2.x chapter 5): parsing with header and entry
 * CRC checks and a fallback to the backup header, and building a table
 * (the installer). Portable: no hardware access; host-tested. GUIDs are
 * kept in their on-disk byte order. Sectors are 512 bytes. */

#define GPT_MAX_PARTS 16
#define GPT_ENTRIES 128        /* entries written by gpt_build */
#define GPT_ENTRY_SIZE 128
#define GPT_ENTRY_SECTORS 32   /* 128 * 128 / 512 */

enum {
    GPT_OK = 0,
    GPT_E_NONE = -1,     /* no GPT (no protective MBR or no signature) */
    GPT_E_CORRUPT = -2,  /* both headers or both entry arrays bad */
    GPT_E_IO = -3,
    GPT_E_ARGS = -4,
};

struct gpt_part {
    uint8_t type[16];
    uint8_t guid[16];
    uint64_t first_lba, last_lba; /* inclusive */
    uint64_t attrs;
    char name[37];                /* UTF-16LE name reduced to ASCII */
};

struct gpt_info {
    uint8_t disk_guid[16];
    uint64_t first_usable, last_usable;
    bool used_backup;   /* primary header was damaged */
    int nparts;
    struct gpt_part parts[GPT_MAX_PARTS];
};

typedef int (*gpt_read_fn)(void *ctx, uint64_t lba, uint32_t count, void *buf);

extern const uint8_t GPT_TYPE_ESP[16];    /* C12A7328-F81F-11D2-BA4B-00A0C93EC93B */
extern const uint8_t GPT_TYPE_AURORA[16]; /* 6A5B3C2D-8E1F-4A7B-9C0D-41555230524F: Aurora PFS */

int gpt_parse(gpt_read_fn rd, void *ctx, uint64_t disk_sectors, struct gpt_info *out);

/* Builds a protective MBR + primary header + entries (34 sectors, into
 * `primary`) and the backup entries + header (33 sectors, into `backup`,
 * written at disk_sectors - 33). Partition ranges are checked. */
int gpt_build(uint64_t disk_sectors, const uint8_t disk_guid[16], const struct gpt_part *parts, int n,
              uint8_t *primary, uint8_t *backup);

bool gpt_guid_eq(const uint8_t a[16], const uint8_t b[16]);

/* 1.7: a classic MBR partition table (USB sticks). Primary entries only
 * (extended partitions are not followed); a FAT/exFAT/NTFS boot sector or
 * a GPT protective MBR is not an MBR table. Returns the number of
 * partitions (0..4) or -1. */
struct mbr_part {
    uint8_t type;
    int index;              /* 1..4: the entry it came from */
    uint64_t first_lba, sectors;
};
int mbr_parse(const uint8_t sec[512], uint64_t disk_sectors, struct mbr_part out[4]);
void gpt_guid_format(const uint8_t g[16], char out[37]);

#endif
