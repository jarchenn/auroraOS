# Threat model (0.9)

This document states what Aurora trusts, what it does not, and the known
gaps. It is the reference for the 0.9 hardening work (`docs/roadmap.md`,
decisions D-0.9-*). It describes the system as built and tested in QEMU; it
is not a claim of production security.

## Trusted vs untrusted

**Trusted** (a flaw here can compromise the whole system):

* The **kernel**: it runs in ring 0 with full access to memory and devices.
* **root** (uid 0): the desktop session runs as root (no login yet,
  D-0.6-5). Root can set the clock, load the CA bundle, power off and raise
  resource limits.
* The **boot chain**: Limine and the kernel image. Secure/measured boot is
  out of scope (deferred to 1.x), so an attacker who can replace the image
  on disk is outside the model.
* The **initramfs** (`/system`): shipped read-only in the signed-by-nobody
  image; its contents (programs, fonts, CA bundle, keymaps) are trusted. The
  parser still validates it defensively (host-tested, fuzzed).

**Untrusted** (treated as hostile input):

* **User processes** (ring 3, uid != 0, and even root's own apps as far as
  memory isolation goes). They reach the kernel only through the system-call
  interface; every pointer and length is validated, and SMAP/SMEP stop the
  kernel from touching user memory or code outside the audited helpers.
* **Network input**: every byte off the wire (Ethernet, ARP, IPv4, ICMP,
  UDP, TCP, DHCP, DNS, and now TLS records). Parsers are bounds-checked,
  host-tested and fuzzed.
* **Disk images**: a data disk may be foreign or corrupt. PFS mount and
  `pfs_fsck` validate every structure and never write to a disk they do not
  recognise; the mount and `fsck` paths are fuzzed.
* **TLS peers and their certificates**: a server is authenticated only by a
  certificate that chains to the CA bundle and matches the hostname.
* **Fonts and other parsed files**: TrueType fonts are bounds-checked
  (`font_file_ok`) before stb_truetype sees them; the ELF loader validates
  every executable.
* **USB devices** (from 0.8): their descriptors are untrusted; the HID
  report-descriptor parser is written defensively and fuzzed. The USB stack
  itself is 0.8's.

## Boundaries and how they are enforced

| Boundary | Mechanism | Tested by |
|---|---|---|
| user -> kernel memory | per-process page tables; SMAP/SMEP/UMIP; `stac`/`clac` only in `uaccess.S` (`make check` enforces); every syscall pointer validated | `make check`, `make hardening` self-tests, `badptr` |
| kernel code/data integrity | W^X kernel sections, CR0.WP, NX data, guarded kernel and IST stacks, `-fstack-protector-strong` | `make hardening` self-tests (NX, text/rodata write, stack overflow, canary) |
| process -> process | separate address spaces, ASLR | `process-memory-isolation` |
| user code execution | W^X everywhere, non-exec stacks, `MAP_JIT` reserved (`ENOTSUP`) | `make hardening` `w-xor-x`, `make check` |
| resource exhaustion | `RLIMIT_AS/NOFILE/NPROC`, OOM killer | `make hardening` `forkbomb-limited`, `oom-no-panic` |
| disk corruption | PFS shadow paging, `pfs_fsck`, write-log replay | `make storage`, `tools/crashcheck.py` |
| network input | bounds-checked parsers | `make network`, host `net`, `tools/fuzz_build.py` |
| server authentication | TLS chain + hostname validation against a pinned CA bundle | `tools/tls_test.py` |
| entropy | ChaCha20/BLAKE2s CSPRNG, blocking `getrandom` | `make hardening` `getrandom`, host `random` |

## Every system call, reviewed

System calls are grouped by what an untrusted caller can reach. All pointer
and length arguments are validated against the caller's address space before
use (`user_range_ok` + the `uaccess` helpers); all run under the BKL.

* **Process/thread control** (`exit`, `fork`, `execve`, `spawn`, `waitpid`,
  `getpid/ppid/tid`, `kill`, `thread_create/exit`, `futex`, `set_fsbase`,
  `yield`, `nanosleep`, `alarm`): act only on the caller's own process tree;
  `kill` and process-group operations are checked against uid; `execve`
  checks execute permission and validates the ELF. `fork`/`spawn` are capped
  by `RLIMIT_NPROC`.
* **Signals** (`sigaction`, `sigprocmask`, `sigreturn`, `sigpending`,
  `sigsuspend`): handler and restorer addresses must be in the user half;
  `SIGKILL`/`SIGSTOP` cannot be caught. `sigreturn` rebuilds the frame from
  user memory and is the one path that restores user registers wholesale -
  it validates the frame.
* **Credentials** (`getuid/gid`, `setuid/gid`, `setpgid`, `getpgid`,
  `setsid`, `umask`): a non-root process may only drop privilege; raising it
  is `EPERM`.
* **Memory** (`brk`, `mmap`, `munmap`, `mprotect`): ranges are confined to
  the user address range; W^X is enforced (write+exec is `EACCES`,
  `MAP_JIT` is `ENOTSUP`); shared and file mappings are bounds-checked;
  faults are charged against `RLIMIT_AS`.
* **Files and descriptors** (`open`, `close`, `read`, `write`, `lseek`,
  `fstat`, `stat`, `getdents`, `dup`, `dup3`, `fcntl`, `pipe2`, `poll`,
  `ioctl`, `chdir`, `getcwd`, `mkdir`, `rmdir`, `unlink`, `rename`,
  `truncate`, `ftruncate`, `chmod`, `fchmod`, `chown`, `access`, `sync`,
  `fsync`): paths are normalised and permission-checked (mode bits and
  owner) on the target and, for directory changes, the parent; new
  descriptors are capped by `RLIMIT_NOFILE`; `chown` is root-only. All I/O
  copies through kernel buffers via the `uaccess` helpers.
* **Networking** (`socket`, `connect`, `send`, `recv`, `resolve`, `bind`,
  `sendto`, `recvfrom`, `netinfo`, `ping`, `socketpair`, local sockets,
  `sendmsg`/`recvmsg`): payloads copy through kernel buffers; the parsers
  that handle the replies are the untrusted-input parsers above. Local
  socket names under `system.` are root-only.
* **Shared memory and IPC** (`shm_create`, local listen/connect/accept):
  sizes are bounded (64 MiB); descriptor passing is bounded (8 per message).
* **Information** (`uptime`, `sysinfo`, `uname`, `klog`, `cpuinfo`,
  `proclist`): read-only; `klog` deliberately omits kernel pointers.
* **Privileged** (`power`, `clock_settime`, `setrlimit` raising a hard
  limit): root-only.
* **Randomness and time** (`getrandom`, `getrandom_ex`, `clock_gettime`):
  `getrandom` blocks until the pool is seeded; `clock_gettime` separates the
  monotonic and wall clocks.
* **Resource limits** (`getrlimit`, `setrlimit`): a process may lower its
  own limits freely and raise them only within its hard limit (root raises
  hard limits).
* **Hardening and diagnostics** (`harden`, `kcov`, `testop`, `test_event`):
  `harden` STATUS/OOM/UBSan counters are readable by anyone; the self-tests,
  the write-log mark and `random`-unseed are root-only and exist in test
  builds. `kcov` affects only the calling thread. `testop`/`test_event`
  exist in test builds and are root-only / no-ops in release.

## Known gaps (table)

| Gap | Impact | Status / plan |
|---|---|---|
| No KPTI | On a Meltdown-affected CPU, kernel memory is readable via the side channel | Reference CPU reports "not affected"; KPTI deferred (D-0.9-2) |
| Session runs as root | No privilege separation for the desktop | 0.6 deviation (D-0.6-5); login + per-app uids are future work |
| No Secure/measured boot | An attacker who rewrites the disk image is outside the model | Deferred to 1.x |
| No disk encryption | Data at rest is readable | Deferred to 1.x |
| No sandboxing / MAC | A compromised app has all of its uid's authority | Deferred to 1.x |
| BKL | All syscalls serialize; no fine-grained concurrency bugs, but no isolation of subsystems either | Known since 0.5 |
| TLS 1.2 only, no client certs, no revocation (CRL/OCSP) | Weaker than a modern browser; a revoked cert is still accepted until the CA bundle is updated | BearSSL 0.6 scope (D-0.9-13) |
| Crash consistency shown on QEMU models only | virtio-blk and NVMe pass the replay (NVMe FLUSH checked against QEMU's device trace); AHCI and USB `/home` and real disks are not covered | D-0.9-12, D-0.9-17 |
| Single CA bundle, manual update | No automatic trust-store updates | Update path is "replace `/system/etc/cacert.pem`" (D-0.9-13) |
| Fuzzing time-bounded | The 24-hour syscall-fuzzer run is not yet met in CI | Command recorded in STATUS.md |
| No ASLR for the kernel | Kernel text is at a fixed address | Deferred (roadmap lists kernel ASLR as later) |
| TCP has no congestion control, no listen/accept | Limited networking robustness | Known since 0.4 |

## What "hardened" means here

0.9 turns the memory-safety and input-handling boundaries into tested ones:
the protections are on and self-tested, every untrusted parser is fuzzed,
crash consistency is replayed over 1,000 cut points, the CSPRNG is seeded
from several sources, and TLS authenticates servers. It does **not** add
boot integrity, privilege separation of the desktop, disk encryption or
mandatory access control; those remain in the trusted set or are deferred,
and are listed above so the claim is not mistaken for more than it is.
