#ifndef AURORA_BOOTSTATE_H
#define AURORA_BOOTSTATE_H
#include "types.h"

/* 2.3: the boot-state record of an installed system (D-2.3-5..7). Two
 * copies, in sectors BS_LBA and BS_LBA + 1 of the disk the system booted
 * from: the unused gap between the GPT's partition array (LBA 2-33) and the
 * first partition (LBA 2048 on every Aurora install). Not in any
 * filesystem, so a single-sector write changes it and nothing else; the
 * copy with the higher sequence number and a good CRC wins, and each write
 * goes over the other copy, so a torn write leaves the previous record.
 *
 * It holds the update trial (boot counting and automatic rollback), the
 * anti-replay state of the release feed (highest serial accepted) and the
 * anti-rollback floor (highest release that booted to the desktop). The
 * kernel is its only writer (core/bootcount.c, /dev/bootstate); this file
 * is the portable logic, host-tested in tests/host/test_update.c. */

#define BS_LBA 40
#define BS_MAGIC "AURBST01"
#define BS_MAX_FAILURES 2 /* boots that did not reach the desktop before a rollback */

enum { BS_NONE = 0, BS_GOOD = 1, BS_TRIAL = 2, BS_ROLLED_BACK = 3 };

struct bootstate {
    uint64_t seq;
    uint64_t feed_serial;    /* highest feed serial accepted (replay protection) */
    uint32_t state;
    uint32_t trial_gen, good_gen;  /* ESP generations (fs/espboot.h) */
    uint32_t failures;       /* starts of the trial generation without a desktop */
    uint32_t trial_release, good_release;
    uint32_t floor_release;  /* highest release that reached the desktop here */
    uint32_t failed_release; /* last release rolled back here */
    uint32_t rollbacks;      /* automatic rollbacks so far */
    uint32_t notice;         /* 1: a rollback the user has not been shown yet */
    char trial_version[40], good_version[40];
};

enum { BS_LOAD_OK = 0, BS_LOAD_EMPTY = 1, BS_LOAD_FOREIGN = -1 };
enum { BS_ACT_NONE = 0, BS_ACT_TRIAL = 1, BS_ACT_ROLLBACK = 2 };

void bs_encode(const struct bootstate *s, uint8_t sec[512]);
/* Picks the newest valid copy. *slot = the copy (0 or 1) to write next.
 * EMPTY: both copies all zero (never written; out is zeroed). FOREIGN: a
 * copy holds data that is not a boot-state record: never write. */
int bs_load(const uint8_t a[512], const uint8_t b[512], struct bootstate *out, int *slot);
/* At boot, for the generation that booted (0 = unknown). TRIAL: counted
 * (s changed, write it). ROLLBACK: switch the menu, then bs_rolled_back. */
int bs_on_boot(struct bootstate *s, uint32_t booted_gen);
void bs_rolled_back(struct bootstate *s);
/* /dev/bootstate commands: "ok" (the desktop is up), "ack" (the rollback
 * was shown), "feed serial=N", "trial gen= release= version= good=
 * good_release= good_version=". 0 when applied (s changed), -1 if invalid. */
int bs_command(struct bootstate *s, const char *cmd, size_t n, uint32_t booted_gen);
/* key=value text for /dev/bootstate readers. */
size_t bs_format(const struct bootstate *s, bool area, uint32_t booted_gen, char *out, size_t cap);
const char *bs_state_name(uint32_t state);

#endif
