# Filesystem

## Namespace and persistence

| Mount | Backend | Writable | Lifetime |
|---|---|---|---|
| `/` | synthetic directory | no | — |
| `/system` | initramfs (boot module), data read in place | no | image contents |
| `/home` | PFS on the VirtIO data disk, if one is attached | yes | **survives restarts and power loss** |
| `/home` (no data disk) | RAM filesystem (kernel heap) | yes | until restart |
| `/media/<name>` (1.7) | a USB stick: FAT32 or exFAT, ext2 read-only | yes (ext2: no) | on the stick; eject before unplugging |
| `/snapshots/<name>` (1.7) | a PFS snapshot of `/home`, when mounted | no | as long as the snapshot |

`make run` attaches a 32 MiB data disk (`build/run/data.img`, created when
missing) and a NIC. `--no-disk` boots without the disk. Without a disk,
**files are stored in memory and reset when Aurora restarts**. Notes, Files,
Settings and the Welcome window say which mode is active
(`app_storage_note()`). `df` in Terminal prints it too.

At boot, the archive's `home/` entries are loaded into RAM first. If a data
disk is found:

* **blank disk** (no PFS superblock in either slot, and no other magic): it
  is formatted, and the seeded files are written to it;
* **valid PFS**: the seeded files are dropped and the disk's files are
  loaded;
* **anything else** (bad CRCs in both slots, an unknown magic, an I/O error):
  the disk is **not touched and not reformatted**. `/home` stays in RAM, and
  the log and `df` say why. Test: `damaged_disk_is_not_reformatted`.

Notes, Files, Terminal and the Welcome window all go through the same VFS
API; there are no app-private file lists.

## Data disk: VirtIO block (`drivers/virtio_blk.c`)

Legacy VirtIO over PCI (I/O BAR0) with split virtqueues in physically
contiguous DMA memory. Requests are polled with a 5-second timeout. On a
timeout or device error, the disk is taken offline and later writes return
`EIO`; nothing hangs. Every commit ends with a FLUSH request.

## PFS on-disk format (`fs/pfs.c`, portable)

4 KiB blocks. Blocks 0 and 1 are two superblock slots, each CRC-protected and
carrying a generation number. Everything else is the data area. A catalog
lists every directory and file: path, type, size, extent start, CRC-32 of the
content. Every file is one contiguous extent.

A commit runs after every mutation (write on close, create, mkdir, remove,
rename, truncate):

1. Write changed files into blocks the committed state does not use (shadow
   paging / copy-on-write). Unchanged files keep their extents.
2. Write a new catalog the same way.
3. Flush, write the superblock with generation + 1 into the *other* slot,
   then flush again.

A crash before step 3 completes leaves the old superblock, catalog and data
intact. A torn superblock fails its CRC, so mount picks the valid slot with
the highest generation. Mount checks the catalog's CRC and magic and each
extent's bounds, then reads every file into memory and checks it against its
CRC. A damaged file is skipped and counted, and the rest are kept.

Tests:

* host `pfs`: simulated power loss after *every* block write of a commit,
  plus torn writes, then remount and compare;
* host `vfs_disk`: the VFS on top of PFS;
* guest `storage_test.py`: reboot persistence, killing QEMU right after a
  Notes save, and 4 hard kills (QEMU process killed) during a stress loop.
  After each kill every file is either the old or the new version, never a
  mix.

### Format version (1.0e)

The superblock's version field (offset 8) is the format version
(`PFS_VERSION`, D-1.0-52):

| Version | Written by | Catalog |
|---|---|---|
| 1 | 0.3-0.8 | per-entry mode/owner/mtime only when flagged (0.6 and later set the flag) |
| 2 | 1.0 | the same layout; every entry carries metadata |
| 3 | 1.7 | the same catalog; superblock offsets 52/56 name an aux table (quotas, snapshots) |

A version-1 or version-2 disk mounts, and the VFS commits once right after
mounting it, so it is version 3 from then on (`vfs: PFS format version 1 migrated to 2`
in the log; files keep their extents). A disk whose superblock, in either
slot, has a valid CRC and a version above `PFS_VERSION` is refused with
`PFS_E_VERSION` and left untouched: not mounted, not formatted, not
written. Tests: host `pfs` `format_versions` (a hand-built 0.3-era disk, a
0.6-era disk, newer versions in each slot, no write); guest
`upgrade_test.py pfs-v1-migration`.

Limits: 512 entries, 64 KiB per file, paths ≤ 255 bytes, disk ≥ 64 blocks.
The whole catalog is rewritten on each commit, so a commit costs O(number of
files). There is no journal replay or defragmentation; a disk with too much
free-space fragmentation reports `ENOSPC` even when the total free space
would fit.

## 0.9: fsck and crash-consistency replay

`pfs_fsck` (portable, host-tested) reads the committed superblock, catalog
and every extent and reports structural problems — a bad superblock, a
catalog whose CRC/magic/count is wrong, an entry out of range, two extents
that overlap, or a file whose content fails its CRC — without changing the
disk. The host tool `tools/crashcheck/pfscheck.c` runs it over an image file.

In test builds the data-disk block device is wrapped (`kernel/fs/wlog.c`) so
every block write and flush is streamed to QEMU's ISA debug console.
`tools/crashcheck.py` replays any prefix of that log onto a blank image and,
for 1,000 random cut points, checks that `pfs_fsck` is clean, every file the
guest reported `fsync`ed is present and intact, and no file holds another
file's data. Because PFS commits by writing the new superblock last (shadow
paging), a replayed prefix always shows either the old or the new committed
state, never a mix. This models power loss at any instant without real power
loss. NVMe FLUSH/FUA is pending the 0.8 NVMe driver; the virtio-blk flush
path is covered (D-0.9-12). The crash-consistency claim in `STATUS.md` is
limited to what these replays and the earlier QEMU-kill tests cover.
## 1.7: snapshots, quotas, encryption, fsck (PFS)

**Snapshots** (D-1.7-4). `snapshot create NAME` (root) freezes `/home`:
PFS keeps that commit's catalog and every extent it names out of the
allocator's reach, so unchanged files are shared and only later changes
cost space. `snapshot` lists them (time, files, generation);
`snapshot mount NAME` shows one read-only at `/snapshots/NAME`;
`snapshot restore NAME PATH` copies a file (below `/home`) back with its
mode and owner; `snapshot delete NAME` frees what only it used. At most 32;
names `[A-Za-z0-9._-]`, 1-31 characters. Deleting files does not free
space that a snapshot still holds.

**Quotas** (D-1.7-3). `quota set UID BYTES` (root; `K`/`M` suffixes, 0
removes) limits a user's file data on `/home`, counted in whole 4 KiB
blocks; `quota [UID]` shows use and limit. A write, truncation or
replacement that would cross the limit fails with `EDQUOT` and leaves the
file as it was. The limits are stored on the disk. For 1.3's accounts the
VFS interface is `vfs_quota_set` / `vfs_quota_get`.

**Aux table** (format 3): `u32 "AUX3"`, `u32 crc`, `u32 nquota`,
`u32 nsnap`, `u32 next id`, then `{uid, limit}` and
`{id, generation, time, catalog start/blocks/bytes/crc/count, name[32]}`
records. It is written copy-on-write like the catalog, only when it
changes. A damaged aux table makes its superblock unusable; mount falls
back to the other slot.

**fsck** (`pfs_fsck`, the interface of branch `roadmap-0.9`; host tool
`tools/crashcheck/pfscheck.c`): superblocks, the catalog, every extent's
CRC and bounds, the aux table, every snapshot's catalog; a block may be
in several catalogs only as the same extent. It never writes.

**Encryption** (D-1.7-6, D-1.7-7). Optional: the `/home` device becomes
`AURCRYPT` header + copy (blocks 0 and 1) and XTS-AES-256 data (PFS
inside). The passphrase is asked at boot, before the desktop, three
attempts; a wrong one leaves the disk untouched and `/home` in RAM. A new
encrypted volume is created only with `crypt=new` on the kernel command
line, and only on a blank device. Key derivation: Argon2id, t=3, 32 MiB,
one lane.

## 1.7: removable media (`/media`)

A USB stick is mounted when it is plugged in (at boot or later):
`/media/<label>` (`media` lists them). Supported: FAT32 and exFAT
read-write, ext2 read-only (D-1.7-1, D-1.7-2), on MBR or GPT partitions or
a stick without a partition table. Contents are read when a file is
opened and written to the stick when it is closed. **Eject before
unplugging:** `eject NAME` (or `media eject NAME`, or the Eject button
next to the stick under Devices in Files) writes everything back, flushes
the stick's cache and unmounts it; it refuses while a file on the stick
is open. A stick pulled without eject disappears from `/media` at once;
open files on it give `EIO`; the write in progress may be lost; nothing
else is affected. Names on sticks may contain spaces and UTF-8; `A.txt`
and `a.txt` are the same name there.

| Limit | Value |
|---|---|
| file size through the VFS | 16 MiB (`EFBIG`) |
| file contents cached for all sticks | 48 MiB |
| entries per stick | 4096 (more are not shown; `media` says so) |
| name length | 63 bytes (longer names are not shown) |
| sticks at once | 2 USB mass-storage devices, 8 mounts |

## Paths

* Absolute paths start at `/`; Terminal resolves relative paths against its
  current directory, Notes' Save As against `/home/notes`.
* `.` is dropped, `..` removes a component, `..` at `/` stays at `/`;
  repeated and trailing slashes are ignored.
* Components: 1–63 characters from `[A-Za-z0-9._-]`, not `.`/`..`. Spaces are
  not allowed in names. Normalised paths are at most 255 bytes.
* 1.7: below `/media` and `/snapshots`, components may hold any bytes from
  0x20 up (spaces, UTF-8) except `/ \ : * ? " < > |` and DEL.

## Operations (`fs/vfs.h`)

`vfs_open/close/read/write/seek`, `vfs_stat`, `vfs_readdir` (index-based,
sorted by name), `vfs_create`, `vfs_mkdir`, `vfs_truncate`, and whole-file
`vfs_read_file` / `vfs_write_file`. Open flags: READ, WRITE, CREATE, TRUNC.
Offsets start at 0, advance by the bytes transferred; writing past the end
zero-fills the gap. Up to 32 open handles.

`vfs_write_file` replaces content atomically: new storage is allocated before
the old buffer is released, so on any error (read-only, too large, out of
space, out of memory) the previous content is unchanged. Notes relies on this
and also keeps its own buffer, so a failed save never loses edits.

`vfs_remove` deletes a file or an empty directory (`ENOTEMPTY` otherwise;
`EBUSY` if the file is open). `vfs_rename` moves a file or directory within
one filesystem. Since 0.6 it follows POSIX: an existing file (or empty
directory) at the target is replaced, and the removal and the move are one
PFS commit, so the rename is atomic on disk; file over directory is
`EISDIR`, directory over file `ENOTDIR`, an open target `EBUSY`, and moves
between `/home`, `/tmp` and `/` are `EXDEV`. Every node also has a mode, owner,
group and mtime (0.6, persisted in the PFS catalog; see
[userland.md](userland.md) for the permission checks). `vfs_sync`
forces a flush. Terminal exposes these as `rm`, `mv` and `sync`.

## Errors

| Code | Meaning |
|---|---|
| `ENOENT` | no such file or directory |
| `EEXIST` | file already exists |
| `ENOTDIR` | a path component is not a directory |
| `EISDIR` | directory opened/read as a file |
| `EROFS` | write to `/system` or `/` |
| `ENOSPC` | RAM storage full (2 MiB total or 512 nodes) |
| `EFBIG` | file over 64 KiB (or larger than the caller's buffer) |
| `EINVAL` | empty path, bad characters, relative path without cwd, bad flags |
| `ENAMETOOLONG` | component > 63 or path > 255 bytes |
| `EBADF` / `EMFILE` | invalid handle / more than 32 open files |
| `ENOMEM` | heap exhausted |
| `EBADARCHIVE` | invalid initramfs |
| `EBUSY` | file is open (remove/rename) |
| `ENOTEMPTY` | directory not empty (remove) |
| `EIO` | data disk error or offline; a stick that was pulled |
| `EDQUOT` | 1.7: the owner's quota on `/home` is reached |
| `ENOTSUP` | 1.7: snapshots or quotas without a data disk |

## Limits

RAM files: 64 KiB per file, 2 MiB total reserved capacity, 512 nodes. Disk
files: 64 KiB per file and 512 entries, total limited by the disk size.
Notes edits at most 16 KiB; larger files are refused with a clear message.

## Initramfs format (AURFS v1)

Produced by `tools/make_initramfs.py` (format documented there): a 32-byte
header (magic `AURFS01\0`, version 1, entry count, total size, CRC-32 of the
payload) followed by 8-byte-aligned entries `{type, path_len, data_len, path,
data}`. The kernel parser (`fs/initramfs.c`) does not trust the module: it
checks the magic, version, declared size against the module size, the CRC,
every entry header against the remaining bytes, padding, entry type, that
directories carry no data, that paths are relative with valid non-dot
components, that parents exist before children, rejects duplicates, and
rejects trailing bytes. Host tests feed it truncated, corrupted, oversized and
path-traversal archives.
