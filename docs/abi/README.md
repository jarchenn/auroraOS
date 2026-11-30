# Aurora 1.0 stable interfaces

Release 1.0 freezes every interface that programs, files on disk and other
processes depend on (roadmap 1.0b, decisions D-1.0-20..23). This directory
is the reference; the machine-checked part is in `tests/abi/`.

| Interface | Version at 1.0 | Reference | Checked by |
|---|---|---|---|
| System calls: numbers, calling convention, structures, errno values, flags, process entry and auxiliary vector, signal frame, address-space layout | ABI 1.0 (`AURORA_ABI_VERSION` = `0x10000`) | [syscall-abi.md](syscall-abi.md), [../syscalls.md](../syscalls.md) (generated) | `tests/abi/abi-1.0.h` (1,021 checks) in the kernel, libc and host builds; `make conformance` |
| Device nodes and their ioctls (`/dev/display`, `/dev/input`, `/dev/audio`, `/dev/audioin`, `/dev/power`, `/dev/ptmx`, `/dev/disk/*`) | ABI 1.0 (same header) | [devices.md](devices.md) | the same table; `make conformance` |
| Display-server protocol: windows, surfaces (shared-memory buffers), input, clipboard, drag and drop, accessibility, login | protocol 1.0 (`PROTO_VERSION` = `0x100`) | [display-protocol.md](display-protocol.md) | `tests/abi/proto-1.0.h` (270 checks, with the audio protocol) in the display code and host tests; `make conformance` |
| Audio-service protocol (`system.audio`) | protocol 1 (`MIX_PROTO_VERSION`) | [audio-protocol.md](audio-protocol.md) | the same table; `make conformance` |
| On-disk formats: PFS (`/home`), encrypted `/home`, the ESP and its boot menu, accounts file, audit log, crash-dump partition | PFS format 3, crypt header 1, boot menu 1, accounts 1, audit 1, crash dump 1 | [on-disk.md](on-disk.md) | host tests `pfs`, `crypt`, `espboot`, `users`; `make upgrade` |

What changed in the interfaces at the freeze (for branches that were
started before it): [changes-1.0.md](changes-1.0.md).

What 2.0 slices supersede, and what the 2.0e compatibility layer must keep
doing for 1.x binaries: [deprecations.md](deprecations.md). ABI 1.3 (2.0c: user-space drivers, calls 311-315, [../drivers.md](../drivers.md)); ABI 1.2 (2.0b)
adds capability handles, calls 300-310 ([../capabilities.md](../capabilities.md)).

## The rules (D-1.0-20)

1. **1.x may only add.** A 1.x release may add system calls (new numbers),
   constants, flags, structures, ioctls, device nodes, protocol messages
   and fields appended to protocol payloads, and may give a meaning to the
   `spare` words of a structure. It may not renumber, remove, resize or
   reorder anything a frozen table lists, and may not change what an
   existing call, flag or message means.
2. **Removal only through deprecation.** Something that should go is first
   marked deprecated in the header and in these documents (it keeps
   working); it can only be removed in 2.0.
3. **On-disk formats migrate forward.** A newer Aurora reads every older
   format and upgrades it in place (PFS 1 and 2 are upgraded to 3 by the
   first commit after mounting); an older Aurora refuses a newer format
   without writing to it (PFS: `PFS_E_VERSION`, the disk is left
   untouched). A 1.x release that needs a new format raises its version
   number and carries the forward migration and its test.
4. **2.0 is the only release that may break the ABI**, and does so through
   a compatibility layer: 1.x binaries keep running on 2.0 (D-1.0-20).

The 1.x features (1.3-1.8) were built in parallel before the freeze, so the
1.0 freeze covers the ABI as of the integrated tree it was made on
(`integration-1.6-1.8`, tagged `1.0-rc1`): their calls (140-145, 180-182,
200-202, 220, 240-253, 260-263) are part of ABI 1.0. Branches merged after
the freeze (1.1's calls 280-299, 2.0d's 320-322, 2.1) are additions and
raise the minor version (ABI 1.1, ...); see [changes-1.0.md](changes-1.0.md).

## Versions

* **System calls**: `AURORA_ABI_MAJOR` (1) and `AURORA_ABI_MINOR` (0 in
  1.0, raised by every 1.x release that adds). The running kernel reports
  `(major << 16) | minor` in `struct aurora_sysinfo.abi_version` and in the
  auxiliary vector entry `AURORA_AT_ABI_VERSION` (64). A program built
  against minor version *m* runs on any kernel with the same major version
  and a minor version >= *m*.
* **Display protocol**: every message header carries `PROTO_VERSION`
  (`major << 8 | minor`, 1.0 = `0x100`). Receivers drop messages of another
  major version (the server answers `S_ERROR` "version").
* **Audio protocol**: every message starts with its tag and the version
  byte `MIX_PROTO_VERSION` (1); additions do not change it.
* **On-disk formats**: each has its own version number (table above).

## How the freeze is checked

* `tools/abi_freeze.py --write 1.0` wrote `tests/abi/abi-1.0.h` and
  `tests/abi/proto-1.0.h` once, at the freeze: the size, alignment and every
  member's offset and size of every structure (members of nested structures
  included), and the value of every enum constant and integer macro of
  `aurora_abi.h`, `gui/proto.h` and `mixproto.h`, except end-of-range
  markers (`SYS_COUNT*`, `*_COUNT`, `A11Y_NROLES`) and the minor version
  numbers, which grow. These files are never regenerated or edited.
* Each line is a `_Static_assert` in the kernel (`kernel/core/abi_frozen.c`),
  libc (`user/libc/src/abi_check.c`), the display protocol code
  (`user/gui/common/proto.c`) and the host test `tests/host/test_abi.c`
  (which also counts them at run time): changing or removing a frozen item
  breaks the build.
* `tools/abi_freeze.py --check` (run by `make test`) compares a fresh probe
  of the headers with the tables and lists the additions since 1.0.
* `make conformance` (`tools/conformance_test.py`) runs `abitest`, which
  issues every system call of the ABI and every protocol message against a
  booted guest, and the binaries pinned at the freeze
  (`tests/pinned-1.0/`), which every later build must still run unchanged.

A 1.x release that adds an interface adds its own table
(`tests/abi/abi-1.1.h`, written by `abi_freeze.py --write 1.1`, which then
lists only what 1.0 did not; until then `--check -v` shows the additions),
documents it here and extends `abitest`.
