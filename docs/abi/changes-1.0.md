# Interface changes made at the 1.0 freeze

The freeze (1.0b, branch `roadmap-1.0-freeze`, from `integration-1.6-1.8`
at c3e5bcf) changed these interfaces before freezing them. Everything
built from this tree agrees on them; code from branches started earlier
(1.1 on `roadmap-1.1`, 2.0a/2.0d, 2.1) must follow them when it is
merged. All programs, the kernel and libc are rebuilt together, so no
binary from before 1.0 is expected to run unchanged (none is pinned).

## System-call structures (`kernel/include/abi/aurora_abi.h`)

Appended at the end of each structure (sizes grew; field offsets before
them are unchanged):

| Structure | Added | Rule |
|---|---|---|
| `aurora_stat` | `uint64_t spare[4]` | output, zero in 1.0 |
| `aurora_thread` | `uint64_t spare[4]` | input, must be zero (`SYS_THREAD_CREATE` -> `EINVAL`) |
| `aurora_spawn` | `uint32_t pad` before `sigmask` (was implicit padding, same offset), `uint64_t spare[4]` | input, both must be zero (`SYS_SPAWN` -> `EINVAL`) |
| `aurora_tcpinfo` | `uint64_t spare[4]` | output |
| `aurora_resolve` | `uint64_t spare[2]` | input, must be zero (`SYS_RESOLVE2` -> `EINVAL`) |
| `aurora_netinfo` | `uint32_t pad` before `rx_packets` (was implicit padding, same offset), `uint64_t spare[4]` | output |
| `aurora_netinfo6` | `uint64_t spare[4]` | output |
| `aurora_pf_rule` | `uint32_t spare[2]` (element size 48 -> 56) | input, must be zero (`pf_validate_rule`, so `AURORA_PF_LOAD` -> `EINVAL`) |
| `aurora_pf_status` | `uint64_t spare[4]` | output |
| `aurora_sysinfo` | `reserved` renamed `abi_version` (same offset 36; = `AURORA_ABI_VERSION`), `uint64_t spare[4]` | output |
| `aurora_klog`, `aurora_cpus`, `aurora_procs` | `uint64_t spare[4]` (after the arrays) | output |
| `aurora_msg` | `uint64_t spare[2]` | input, must be zero (`SYS_SENDMSG`/`SYS_RECVMSG` -> `EINVAL`) |
| `aurora_display_info`, `aurora_display_outputs` | `uint64_t spare[4]` | output |
| `aurora_display_attach` | `uint32_t spare[4]` | input, must be zero (`AURORA_DISP_ATTACH` -> `EINVAL`) |
| `aurora_blkinfo`, `aurora_audioinfo` | `uint64_t spare[4]` | output |
| `aurora_trace_stats`, `aurora_trace_bench`, `aurora_prof_stats` | `uint64_t spare[4]` | output |
| `aurora_power_status` | `uint64_t spare[4]` | output |
| `aurora_harden_result`, `aurora_harden_status`, `aurora_oom_stats` | `uint64_t spare[4]` | output (`harden_result` is in/out: copied back) |
| `aurora_media`, `aurora_snapshot`, `aurora_quota`, `aurora_account`, `aurora_audit_stats` | `uint64_t spare[2]` | output; `media`, `snapshot`, `account` are array elements (sizes grew by 16) |

Unchanged on purpose: `aurora_dirent`, `aurora_sigaction`,
`aurora_sigframe`, `aurora_pollfd`, `aurora_timespec`, `aurora_termios`
and `aurora_winsize` (newlib's sizes), `aurora_sockaddr`,
`aurora_sockaddr6`, `aurora_input_event`, `aurora_trace_rec`,
`aurora_prof_sample` (stream records), `aurora_rlimit`, `aurora_utsname`,
`aurora_display_mode/rect/present`, `aurora_pf_stateinfo`,
`aurora_account_req`, `aurora_sandbox`, `aurora_buf`.

New constants: `AURORA_ABI_MAJOR` (1), `AURORA_ABI_MINOR` (0),
`AURORA_ABI_VERSION`, `AURORA_AT_ABI_VERSION` (64, a new auxiliary-vector
entry; the kernel's initial stack has 11 auxv pairs instead of 10).

## System-call behaviour

* `SYS_DUP3` refuses flags other than `O_CLOEXEC` (`EINVAL`; they were
  ignored, and a bad flag still duplicated the descriptor).
* `SYS_PIPE2`, `SYS_SHM_CREATE`, `SYS_SOCKETPAIR`, `SYS_LOCAL_LISTEN`,
  `SYS_LOCAL_CONNECT`, `SYS_ACCEPT` refuse flags other than `O_NONBLOCK`
  and `O_CLOEXEC` (`EINVAL`), as `SYS_SOCKET2` and `SYS_ACCEPT2` already did.
* The input `spare`/`pad` checks above.

## Display protocol (`user/gui/include/gui/proto.h`)

* `struct msg_hdr.reserved` (offset 2) is now `version` and must be
  `PROTO_VERSION` = `(PROTO_MAJOR << 8) | PROTO_MINOR` = `0x100`.
  `proto_send()` fills it; code that builds a header by hand (there was one,
  `C_ATTACH` in `user/gui/lib/client.c`) must set it.
* `PROTO_VERSION` changed from 1 to `0x100`; `m_hello.version` and
  `m_welcome.version` carry it.
* The server drops a message with another major version and answers
  `S_ERROR` "version"; `user/gui/lib/client.c` drops such messages from the
  server. Test builds log `@@PROTO_DROP side=server|client`.
* New macros: `PROTO_MAJOR`, `PROTO_MINOR`, `PROTO_VERSION_MAJOR(v)`.

## Audio protocol (`user/bin/mixproto.h`, new)

* Every message now starts with the tag and a version byte
  (`MIX_PROTO_VERSION` = 1); payloads moved by one byte (`P` PCM starts at
  byte 2). Replies too (`A`, `d`, `s`, `E`). `E` carries a reason byte
  (`MIX_E_WINDOW`, `MIX_E_VERSION`).
* `mixer` refuses an unversioned message with `E` + `MIX_E_VERSION` (test
  builds log `@@MIXER_PROTO_DROP`); `play` ignores replies of another
  version.

## For the branches merged after the freeze

* **1.1 (self-hosting, calls 280-299)**: new calls are additions. New
  structures follow the rules (fixed-width types, no implicit padding —
  `tools/abi_freeze.py --holes` lists any —, output structures end in
  zeroed `spare` words, input structures' `spare` words are checked for
  zero). Raise `AURORA_ABI_MINOR` to 1, write `tests/abi/abi-1.1.h` with
  `tools/abi_freeze.py --write 1.1` (it contains only the additions), add the
  calls to `abitest` and `docs/abi/`. Any 1.1 code that fills `struct
  aurora_spawn` or `aurora_thread` must clear them (`memset`) first.
  Toolchain ports that talk to the display or audio service must use
  `proto_send()` / the `mixproto.h` header.
* **2.0a/2.0d (IOMMU, asynchronous rings, calls 320-322)**: the ring
  structures are new and should carry a version or size field and `spare`
  words; ring entries are a stream format (fixed size for ever, like
  `aurora_trace_rec`). The `sysio_*` paths that copy `aurora_msg` or the
  socket structures must keep the `spare` checks. 2.0 is allowed to break
  the ABI only behind a compatibility layer that keeps ABI 1.x binaries
  (e.g. the pinned ones in `tests/pinned-1.0/`) running; `make
  conformance` checks exactly that.
* **2.0b (capability handles, calls 300-310, ABI 1.2)**: additions only.
  Descriptor fields now also take handle values, and a reduced handle can
  make a call fail with `EACCES`; neither can happen to a 1.x program. A
  merge that adds a descriptor-taking call must add its row to the rights
  table in `kernel/core/handle.c` (and the host test `handle`); code that
  installs a descriptor must use `proc_fd_install`/`proc_fd_install_r`
  (never write `p->fds[i]` directly: the entry needs rights and a tag).
  Superseded 1.x interfaces: [deprecations.md](deprecations.md).
* **2.1 (Bluetooth)**: any new device node or ioctl structure follows the
  same rules; a Bluetooth audio path that feeds the mixer speaks protocol 1
  with the version byte.
* Every merge must keep `make test` (which compiles `tests/host/test_abi.c`
  and runs `abi_freeze.py --check`) and `make conformance` green: a merge
  that moves a frozen field fails to compile in the kernel, libc, the
  display code or the host test.
