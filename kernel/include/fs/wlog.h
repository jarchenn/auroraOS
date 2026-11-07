#ifndef AURORA_WLOG_H
#define AURORA_WLOG_H
#include "types.h"

/* 0.9e block-layer write log (test builds). When QEMU provides an ISA
 * debug console on port 0xE9 (`-debugcon file:...`), every block write and
 * flush that PFS sends to the data disk is also streamed there, in order,
 * with its data and result. tools/crashcheck replays any prefix of the log
 * onto a copy of the disk taken before boot, so each cut point models a
 * power loss at that moment without real power loss.
 *
 * Stream: "AWLOG1\0\0", then records
 *   'W' u64 seq, u64 block, u8 result, 4096 data bytes
 *   'F' u64 seq, u8 result
 *   'M' u64 seq, u16 len, len bytes of text (a mark from user space)
 * All integers little-endian. */
struct pfs_blockdev;
struct pfs_blockdev *wlog_wrap(struct pfs_blockdev *inner); /* inner if logging is off */
bool wlog_active(void);
bool wlog_mark(const char *text);

#endif
