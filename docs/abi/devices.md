# Device nodes 1.0

Device nodes live under `/dev` (not in any file system; `SYS_STAT` reports
`S_IFCHR` or, for disks, `S_IFBLK`). Their ioctl numbers and structures are
part of ABI 1.0 (`kernel/include/abi/aurora_abi.h`, frozen in
`tests/abi/abi-1.0.h`). Nodes marked "text" are line-oriented interfaces:
1.x may add lines and append `key=value` fields to a line; readers must
ignore lines and fields they do not know.

| Node | Access | Interface |
|---|---|---|
| `/dev/null`, `/dev/zero`, `/dev/random`, `/dev/urandom` | everyone | as on POSIX systems; `random`/`urandom` read the kernel CSPRNG (never block after the seed) |
| `/dev/tty`, `/dev/ptmx` | everyone | controlling terminal; `ptmx` opens a pseudo-terminal master (`AURORA_TIOCOPENSLAVE`, `AURORA_TIOCTAKEUNREAD`); termios ioctls `TCGETS/TCSETS*`, `TIOCGWINSZ/TIOCSWINSZ`, `TIOCGPGRP/TIOCSPGRP`, `TIOCSCTTY`, `FIONREAD` |
| `/dev/console` | root | kernel console |
| `/dev/display` | one opener (the display server) | `AURORA_DISP_INFO`, `_SET_MODE`, `_ATTACH` (a shared-memory XRGB8888 back buffer; `spare` must be zero), `_PRESENT` (damage rectangles), `_OUTPUTS` (1.6) |
| `/dev/input` | one opener (the display server) | reads of 16-byte `struct aurora_input_event` records (keys: PS/2 set 1 scan codes, E0 codes as `0x100 \| code`; mouse deltas, wheel, buttons); `AURORA_INPUT_SET_LEDS`, `AURORA_INPUT_HAS_WHEEL` |
| `/dev/audio` | one opener (the mixer) | writes of signed 16-bit stereo PCM at 48 kHz (block while full); `AURORA_AUDIO_GETINFO`, `AURORA_AUDIO_DRAIN` |
| `/dev/audioin` | root | reads of the same PCM format from the capture path (1.6) |
| `/dev/power` | read: everyone; write: root | text: events (`suspend`, `resume cycle=N`, `suspend-failed`, `button power`, `lid open\|closed`, `battery ... pct=N`, `ac online=N`, `policy ...`), one per line; writes set policies (`button=`, `lid=`, `backlight=`, `cpufreq=`, `suspend`) |
| `/dev/powerinfo` | everyone | text: the current battery, AC, lid, backlight, idle and frequency state |
| `/dev/disks`, `/dev/hwinfo` | everyone | text: block devices; PCI devices and drivers |
| `/dev/disk/<name>` | root | raw 512-byte sectors at offsets that are multiples of 512; `AURORA_BLK_GETINFO`, `_FLUSH`, `_RESCAN` |
| `/dev/boot/*` | root | the boot medium's ESP files (installer, 1.0e) |
| `/dev/pstore` | root | text: the panic log kept across a warm reboot |
| `/dev/crashdump` | root | the ELF crash dump on the crash-dump partition (1.8) |
| `/dev/kdebug` | root | test builds only |
| `/dev/fsevents` (2.4) | everyone (8 openers) | text: file changes after the open, `seq TAB op TAB path [TAB path2]` with op `create`, `mkdir`, `write`, `remove`, `rename`, `rescan`, or `seq TAB dropped TAB count` after an overflow; blocking reads and poll(); a non-root reader sees only events in directories it may list (D-2.4-4) |
| `/dev/crashlog` (2.4) | everyone (4 openers) | text: one line per process that died of a core signal after the open: `seq pid= uid= sig= name= bias= rip= rsp= frames=HEX,... reason=`; a non-root reader sees its own uid's (D-2.4-10) |

Which device paths a sandboxed process may open is listed in its
`struct aurora_sandbox.devs` (D-1.3-7).
