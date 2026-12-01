# On-disk formats 1.0

Every format Aurora writes that outlives a boot. Rule (D-1.0-20): a newer
Aurora reads every older version and migrates it forward; an older Aurora
refuses a newer version without writing to it. A 1.x release that changes
a format raises its version, migrates forward on first use and adds the
migration to the host tests.

| Format | Where | Version at 1.0 | Identified by | Older versions read | Reference |
|---|---|---|---|---|---|
| PFS (the `/home` file system) | the Aurora GPT partition (type `6A5B3C2D-8E1F-4A7B-9C0D-41555230524F`), or a whole data disk | **3** | superblock magic `AURPFS01`, version at offset 8 (`PFS_VERSION`) | 1 (0.3-0.8) and 2 (1.0e): mounted, then upgraded to 3 by the commit right after mounting | `kernel/include/fs/pfs.h`, D-1.0-52, D-1.7-5; host `pfs` (a hand-built 0.3-era and a 0.6-era disk; newer version refused untouched) |
| Encrypted `/home` | the same partition, below PFS | header **1** | `AURCRYPT`, version at offset 8; two CRC-protected copies | - | `kernel/include/fs/crypt.h`, D-1.7-6/7; host `crypt` |
| ESP layout and boot menu | the EFI system partition (FAT32) | **1** (the 1.0e layout) | `# aurora-entry: gen=N version=V kernel=... initramfs=...` lines in `/boot/limine/limine.conf` | the 0.8 layout (no entry lines, `/boot/aurora/kernel.elf`) as generation 0 | `kernel/include/fs/espboot.h`, D-1.0-50/51; host `espboot`; `make upgrade` |
| Accounts | `/home/.aurora/accounts` (root, 0600) | **1** (the 1.3 format) | text, `name:uid:gid:flags:home:hash` per line, `#` comments | - | `kernel/core/accounts.c`, D-1.3-2; host `users` |
| Audit log | `/home/.aurora/audit.log`, `audit.log.1` | **1** (the 1.3 format) | text, `<unix time> seq=<n> <event>` per line | - | `kernel/core/audit.c`, D-1.3-9 |
| Quotas and snapshots | inside PFS 3 (the aux table, superblock offsets 52/56) | part of PFS 3 | `AUX3` magic | PFS 2 disks have none | D-1.7-3/4 |
| Crash dump | GPT partition of type `6A5B3C2D-8E1F-4A7B-9C0D-43524153484B` | header **1** | `AURDUMP1` + version, ELF core file from byte 4096 | - | `kernel/include/core/crashdump.h`, D-1.8-4 |
| Desktop settings | `/home/.display.conf` (display server) | **1** (0.7-1.6 keys `dark`, `keymap`, `repeat_delay`, `repeat_rate`, `ime`) | text, `key=value` per line | unknown keys are ignored, missing keys take defaults | `user/gui/server/main.c` |

The two text formats without a version field in the file (accounts, audit
log) are frozen as their 1.3 formats ("version 1"). A 1.x release that
needs a different format writes it under a new file name and converts the
old file on first use, so a 1.0 system never misreads a newer file.

Formats inside the boot image (the initramfs archive, `AZIP` compression,
Limine's configuration other than the Aurora entry lines) are not
interfaces: the image is replaced as a whole by the installer and the
upgrade (1.0e).

Removable media (FAT32, exFAT, ext2 read-only; 1.7) are standard formats
written as their specifications say; Aurora adds nothing to them.
