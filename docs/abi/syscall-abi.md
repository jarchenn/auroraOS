# System-call ABI 1.0

The definition is `kernel/include/abi/aurora_abi.h` (installed into the
sysroot as `<aurora_abi.h>`); [../syscalls.md](../syscalls.md) is the
generated per-call reference; `tests/abi/abi-1.0.h` is the frozen,
machine-checked layout. This page states the rules that are not visible in
a structure definition. Aurora's ABI is its own (D-0.6-2): not Linux's.

## Version

ABI 1.0: `AURORA_ABI_MAJOR` 1, `AURORA_ABI_MINOR` 0,
`AURORA_ABI_VERSION` = `(1 << 16) | 0`. The running kernel reports its
version in `struct aurora_sysinfo.abi_version` (`SYS_SYSINFO`) and in the
auxiliary vector (`AURORA_AT_ABI_VERSION`). A program may rely on what its
minor version documents when the kernel's major number equals its own and
the kernel's minor number is at least its own.

## Calling convention

* `int $0x80`, call number in `rax`, arguments in `rdi`, `rsi`, `rdx`,
  `r10`, `r8`, `r9` (at most six). Pointers are user virtual addresses.
* The result is in `rax`. Values in [-4095, -1] are negated errno values;
  everything else is a success value (a descriptor, a count, an address,
  or 0). Every other general register, `rflags` and the x87/SSE state are
  preserved. The user stack is not touched.
* Unknown call numbers (including negative ones and the unused ranges)
  return `-ENOSYS`. Every number in the table is dispatched in every
  build; the test-build operations (`SYS_TESTOP`, the `SYS_HARDEN`
  self-tests) and fuzz-build coverage (`SYS_KCOV`) report their absence as
  documented per call.
* Integer arguments are 64-bit; where the header names a narrower type the
  kernel uses that many low bits (and documents if it rejects the rest).
* A bad user pointer gives `-EFAULT`, never a signal. The kernel never
  writes outside the length it was given.

## Numbers

| Range | Release | Calls |
|---|---|---|
| 0-30 | 0.6 | processes, threads, signals, ids, clocks, `getrandom`, `alarm` |
| 32-35 | 0.6 | memory |
| 40-67 | 0.6 | files and directories |
| 80-89 | 0.4 | IPv4 sockets (still supported) |
| 96-98 | 0.2 | system information |
| 99-111 | 0.7-0.8 | shared memory, local message sockets, test markers, power, statistics |
| 140-145 | 0.9 | hardening, resource limits, `clock_settime` |
| 180-182 | 1.8 | tracing and profiling |
| 200-202 | 1.7 | removable media, snapshots, quotas |
| 220 | 1.4 | power status |
| 240-253 | 1.5 | dual-stack sockets, packet filter |
| 260-263 | 1.3 | accounts, authentication, sandbox, audit |
| 280-299 | reserved for 1.1 (self-hosting) | |
| 300-310 | 2.0b (ABI 1.2) | capability handles: dup/reduce/info/close, send/receive, sandbox, device/MMIO/IRQ/DMA handles ([../capabilities.md](../capabilities.md)) |
| 311-315 | 2.0c (ABI 1.3) | user-space drivers: device info, request ring, port I/O, device control (kick, fallback), supervisor mark ([../drivers.md](../drivers.md)); 316-319 reserved |
| 320-322 | 2.0d (ABI 1.1) | asynchronous I/O rings; 323-329 reserved |

Numbers are never reused. `SYS_COUNT`, `SYS_COUNT_09`, `SYS_COUNT_14`,
`SYS_AIO_FIRST/LAST` and `SYS_HANDLE_FIRST/LAST` are range markers of the
source, not calls and not part of the ABI.

**Descriptors are handles (2.0b).** Every argument documented as a
descriptor also accepts a handle value (`AURORA_HANDLE_TAG` set, see
[../capabilities.md](../capabilities.md)); an entry lacking a right the
call needs gives `EACCES` (`EBADF` where POSIX says so). Deprecations for
2.0e: [deprecations.md](deprecations.md).

## errno values

The `AURORA_E*` values in the header, numerically identical to newlib's
`<errno.h>` (checked at compile time by `user/libc/src/abi_check.c`). A
name that does not resolve is `ENOENT`. 1.x may add errno values; a call
documented to return a given errno for a condition keeps doing so.

## Structures

* Fixed-width types only, natural alignment, little-endian, no bit fields,
  no pointers (addresses are `uint64_t`). No implicit padding except at the
  end of `struct aurora_dirent` (records are 8-byte aligned by `reclen`).
* **Output structures** (filled by the kernel) end in `spare` words. The
  1.0 kernel zeroes them; a 1.x kernel may fill them with new fields, which
  are then documented with the minor version that added them. Programs
  must not depend on them being zero.
* **Input structures** (`aurora_spawn`, `aurora_thread`, `aurora_msg`,
  `aurora_resolve`, `aurora_pf_rule`, `aurora_display_attach`) have `spare`
  words (and `aurora_spawn.pad`) that must be zero: the 1.0 kernel refuses
  anything else with `-EINVAL`, so 1.x can give them a meaning without old
  programs' garbage being read as one. Programs clear such structures
  (`memset`) before filling them.
* `reserved` fields that predate 1.0 keep their documented value (zero);
  `kernel_table_pages` (`aurora_klog`) and `abi_version` (`aurora_sysinfo`)
  are former `reserved` fields.
* Fixed-size records read in streams keep their size for ever:
  `aurora_input_event` (16 bytes), `aurora_trace_rec` (32), `aurora_prof_sample`
  (40), `aurora_dirent` (variable, `reclen`). A new record format would
  come with a new operation or device.
* Arrays of structures (`AURORA_PF_GET_RULES`, `AURORA_MEDIA_LIST`,
  `AURORA_SNAP_LIST`, `AURORA_ACCT_LIST`, `SYS_RESOLVE2` results) have the
  frozen element size.

## Flags

* `open` flags, `fcntl` commands, `mmap` and `poll` bits, `waitpid` options,
  signal numbers and `sigaction` flags are newlib's values (checked at
  compile time).
* Calls that create descriptors (`SYS_PIPE2`, `SYS_SHM_CREATE`,
  `SYS_SOCKETPAIR`, `SYS_LOCAL_LISTEN`, `SYS_LOCAL_CONNECT`, `SYS_ACCEPT`,
  `SYS_ACCEPT2`, `SYS_SOCKET2`, `SYS_DUP3`) accept `O_NONBLOCK` and
  `O_CLOEXEC` (`SYS_DUP3`: `O_CLOEXEC` only) and refuse any other bit with
  `-EINVAL` (1.0b; before 1.0 unknown bits were ignored). `SYS_GETRANDOM_EX`
  refuses unknown `AURORA_GRND_*` bits. Other calls ignore flag bits they
  do not define; 1.x only defines new bits whose absence is harmless there.

## Process entry

A program is a static ELF64 executable for x86-64 (`ET_EXEC` linked at or
above `AURORA_USER_BASE`, or since 0.9 a static PIE, `ET_DYN` linked at 0,
loaded at a random page-aligned base in `[AURORA_PIE_BASE_MIN,
AURORA_PIE_BASE_MIN + AURORA_PIE_SPAN)`), with `PT_LOAD` segments that are
never both writable and executable, an optional `PT_TLS` and
`PT_GNU_STACK` without execute. A PIE may carry only `R_X86_64_RELATIVE`
relocations; the kernel applies them while loading (`kernel/core/elf.c`)
and refuses any other type.

At entry `rsp` points at, from low to high addresses:

    argc                       (8 bytes)
    argv[0] ... argv[argc-1]   (pointers)
    NULL
    envp[0] ... envp[n-1]
    NULL
    auxv: (type, value) pairs, 8 bytes each
    AT_NULL, 0
    ... strings, 16 random bytes, a copy of the program headers

`rsp` is 16-byte aligned. All general registers other than `rsp` are
zero, `rflags` is 0x202; the x87/SSE state is FCW 0x037f and MXCSR 0x1f80
(all exceptions masked).
The auxiliary vector carries, in this order (programs must not depend on
the order or on the absence of other entries):

| Type | Value |
|---|---|
| `AT_PHDR` (3) | address of the copied program headers |
| `AT_PHENT` (4) | 56 |
| `AT_PHNUM` (5) | number of program headers |
| `AT_PAGESZ` (6) | 4096 |
| `AT_ENTRY` (9) | entry point (load bias applied) |
| `AT_UID` (11), `AT_GID` (13) | real user and group id |
| `AT_RANDOM` (25) | address of 16 random bytes |
| `AT_BASE` (7) | load bias (0 for `ET_EXEC`) |
| `AURORA_AT_ABI_VERSION` (64) | `AURORA_ABI_VERSION` of the kernel (1.0b) |

The thread pointer (`FS` base) is 0 at entry; libc sets it with
`SYS_SET_FSBASE` (TLS variant II: the TCB follows the TLS block). Stack:
`AURORA_USER_STACK_SIZE` (8 MiB) reserved below a randomised top, demand-
paged, not executable, with a guard page. The heap (`SYS_BRK`) starts at a
random offset above the image; `mmap` searches from a randomised base.
Descriptors 0-2 are inherited from the parent (or set by `aurora_spawn`'s
`fd_map`); the signal mask is inherited; `execve` resets caught signals to
their default action and keeps ignored ones ignored.

## Signals

Signal numbers are newlib's (`AURORA_SIG*`, 1-31). A handler is entered
with `rdi` = signal number, `rsi` = 0, `rdx` = address of `struct
aurora_sigframe`, `rsp` 8 bytes below the frame (64-byte aligned, below the
128-byte red zone) pointing at the action's `restorer`, which must call
`SYS_SIGRETURN` with `rsp` at the frame. The frame layout (all general
registers, `rip`, `rflags`, `rsp`, the mask to restore, the FS base and a
512-byte FXSAVE area) is frozen. `SIGKILL` and `SIGSTOP` cannot be caught;
stop signals are ignored (no job control in 1.0).

## Time

`CLOCK_MONOTONIC` (4) counts from boot; `CLOCK_REALTIME` (1) is seconds
since 1970 (set by SNTP or `SYS_CLOCK_SETTIME`); the CPU-time clocks are 2
and 3. Known issue: under QEMU TCG the monotonic clock can run slow
(KNOWN-ISSUES.md).
