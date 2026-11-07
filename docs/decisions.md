# Decision records

Short records for the "design decisions to settle first" in the roadmap.
Each gives the choice, the alternatives and the reason. A later release may
revisit a decision; when it does, it adds a new record instead of editing
the old one.

## D-0.5-1: no AML interpreter yet

* **Choice:** keep finding `\_S5` with a byte scan of the DSDT. Handle the
  power button through the fixed-feature PM1 event (no AML needed).
* **Alternatives:** integrate uACPI or LAI (the roadmap's suggestion);
  write an interpreter.
* **Why:** power-off and the power button are the only things 0.5 needs
  from ACPI, and both work on the reference machine (QEMU) without AML.
  Adding uACPI means vendoring about 30k lines of third-party code plus a
  kernel API layer (mutexes, events, memory mapping, PCI access) that the
  kernel does not have yet in a stable form. Revisit in 0.8: real firmware
  often has `\_S5` behind methods or conditionals that a byte scan cannot
  follow, and the power button may be a GPE device there.

## D-0.5-2: big kernel lock as a bridge

* **Choice:** a recursive, per-task BKL covers system calls, the VFS, PFS,
  the drivers, the network stack, the desktop and process management. The
  scheduler, timer, IRQ handlers, IPIs, page allocator, heap and kernel
  page-table updates have their own locks and never take the BKL.
* **Alternatives:** audit and lock every subsystem before starting APs.
* **Why:** it makes APs useful at once (user code runs in parallel) without
  a big-bang rewrite. The roadmap allows a BKL during 0.5c as long as the
  scheduler, allocator and fault paths stop taking it. The first two are
  done. **The user page-fault path still takes it**, because a fault means
  process teardown; it will lose the BKL when demand paging arrives (0.6
  `mmap`/COW).

## D-0.5-3: one global run queue

* **Choice:** a single task table scanned round-robin under `sched_lock`,
  with `on_cpu` ownership and reschedule IPIs.
* **Alternatives:** per-CPU run queues with periodic balancing that locks
  queues in CPU-ID order (the roadmap's design).
* **Why:** with at most 64 tasks and 8 CPUs, one lock is not the bottleneck
  (the BKL is). A global queue balances perfectly and needs no migration
  logic. Per-CPU queues become worthwhile with many tasks or CPU affinity
  for caches; revisit after 1.0's performance baseline.

## D-0.5-4: kernel stays non-preemptible

* **Choice:** the timer preempts only user mode and the idle task (roadmap
  decision).
* **Why:** it removes a class of SMP bugs (preemption with locks held,
  per-CPU data races) while the lock audit is incomplete.

## D-0.5-5: all device IRQs to CPU 0

* **Choice:** route every IOAPIC pin to the boot CPU (roadmap decision).
* **Why:** the devices are polled (virtio) or low-rate (PS/2, SCI), so
  distributing them gains nothing yet and adds failure modes. Revisit when
  an IRQ-driven NIC or disk lands.

## D-0.5-6: xAPIC only

* **Choice:** MMIO xAPIC. If firmware hands over in x2APIC mode, stay on the
  PIC with one CPU.
* **Why:** Limine on QEMU leaves the xAPIC enabled; x2APIC is deferred
  (roadmap). The fallback keeps the system usable instead of failing.

## D-0.6-1: newlib as the C library, built from its sources directly

* **Choice:** newlib 4.6.0 (pinned, SHA-512 checked), with Aurora's own OS
  layer (`user/libc/src`: system-call wrappers, start-up, TLS, pthreads,
  locks, posix_spawn, termios). `tools/userland.py` compiles the file lists
  in newlib's `Makefile.inc` fragments for Aurora's configuration; newlib's
  configure script and makefiles are never run. A handful of installed
  headers get small, listed patches (feature macros, `SA_RESTART`,
  `getline`, `lstat`, sigset macros), all in `userland.py`.
* **Alternatives:** mlibc (cleaner OS layer, but C++ and Meson); extending
  Aurora's tiny libc (months of work for `printf("%g")`, `strtod`, locale,
  regex...). The user picked newlib.
* **Why:** newlib covers ISO C plus a useful slice of POSIX (stdio, regex,
  glob, getopt, time) and libm, and its OS boundary is a small set of
  functions. Running its autotools build on Windows would be slow and
  fragile; the Makefile.inc lists are simple enough to evaluate directly.
  Two newlib configuration choices matter: `_REENT_THREAD_LOCAL` (errno and
  friends are compiler TLS, so threads need FS-based TLS from day one) and
  no positional printf arguments (newlib's implementation takes the address
  of a `va_list` parameter, which is wrong on x86-64).

## D-0.6-2: Aurora's own system-call numbers

* **Choice:** `int $0x80` with Aurora numbering and POSIX semantics; errno
  values, open flags, signal numbers, `struct termios` and the wait status
  encoding equal newlib's so the libc passes them through. A compile-time
  check (`user/libc/src/abi_check.c`) fails the build on any mismatch.
* **Alternatives:** the Linux x86-64 ABI.
* **Why:** the roadmap advises against promising Linux binary
  compatibility. Matching newlib's constants instead of Linux's removes a
  translation layer. (The check caught a real mismatch during bring-up:
  newlib numbers SIGUSR1/SIGUSR2/SIGWINCH 30/31/28, not 25/26/24.)

## D-0.6-3: static linking only

* **Choice:** every program links crt0, libaurora, libc and libm statically
  (about 100 KB each; Lua 440 KB).
* **Why:** roadmap decision; there is no dynamic loader.

## D-0.6-4: shell and coreutils written for Aurora

* **Choice:** `sh` (pipelines, redirection, lists, quoting, variables,
  globbing, builtins) and small utilities (`cat grep wc echo ls mkdir rmdir
  rm mv cp touch head kill sleep env chmod id uname pwd tee printf true
  false`) are original code.
* **Alternatives:** porting dash and sbase.
* **Why:** both alternatives expect a fuller POSIX (job control, `/bin/sh`
  paths, `wait3`, `sigsetjmp` everywhere) than 0.6 provides; the small
  originals exercise exactly what 0.6 implements and keep the image free of
  more third-party code. A ported interpreter (Lua) is the third-party
  exercise the roadmap asks for.

## D-0.6-5: the desktop session runs as root

* **Choice:** programs started from the Terminal run as uid 0; a second
  account (`user`, uid 1000) exists in the user table. Mode bits, owners
  and groups are stored on every file (persisted by PFS) and checked in
  open, exec, mkdir, unlink, rename, chmod and chown.
* **Why:** the roadmap's "single-user by default, but the checks are real".
  The acceptance test drops a child to uid 1000 with `setuid`. There are no
  set-user-ID files and no login.

## D-0.6-6: what stays out of 0.6

* **Shared memory:** `mmap(MAP_SHARED)` fails with ENOTSUP (the roadmap
  defers shared memory to 0.7a). Private file mappings are copies.
* **Job control:** no stopping or `fg`/`bg`; SIGSTOP, SIGTSTP, SIGTTIN and
  SIGTTOU are ignored by default instead of stopping a process (roadmap:
  job control deferred). Ctrl+C reaches the whole foreground process group.
* **Symbolic and hard links:** not supported (`link` fails with EMLINK,
  `symlink` with ENOSYS); the roadmap makes symlinks optional.
* **User page faults still take the BKL:** demand paging and copy-on-write
  are resolved under it (address spaces are BKL-protected). D-0.5-2's plan
  to move faults off the BKL is not done; it needs a per-address-space lock
  first.

## D-0.7-1: the desktop leaves the kernel

* **Choice:** the window manager, compositor, menu bar, dock and every app
  are user processes. `init` starts `/system/bin/display` (the display
  server) and restarts it when it exits (at most five starts a minute);
  each app (`terminal`, `files`, `notes`, `settings`, `welcome`) is its own
  process that connects to the server. The kernel keeps the framebuffer
  driver, the diagnostic console (shown again when the server exits) and a
  power task (task 0) for restart and power-off.
* **Why:** the 0.7 prerequisites assume the 0.2 "desktop as a user-space
  service", which 0.2 had deferred; the acceptance test "killing the
  compositor leaves the kernel running and the session restartable" cannot
  pass while the desktop is kernel code. Most of the 0.1 desktop code moved
  as is (`git mv` into `user/gui`), so its behaviour and look carried over.

## D-0.7-2: scan-out by the kernel from a shared buffer

* **Choice:** the server composes into a shared-memory XRGB8888 buffer it
  attaches to `/dev/display`; `AURORA_DISP_PRESENT` copies damaged
  rectangles to the framebuffer, converting the pixel format there (the
  roadmap's "one internal format, converting only at scan-out"). The
  framebuffer itself is never mapped into user space.
* **Why:** no device memory in user page tables (no cache-type handling,
  no MMIO pages in the copy-on-write and release paths), and the copy is
  the same one the 0.1 kernel compositor already made. The cursor is a
  separate layer: the scene buffer is kept apart from the presented one, so
  moving the cursor copies two small rectangles and redraws it.

## D-0.7-3: local message sockets with descriptor passing

* **Choice:** a kernel IPC primitive of its own: connected, message-
  preserving sockets (`socketpair`, `listen`/`connect` on names in a small
  kernel namespace, `accept`), `sendmsg`/`recvmsg` carrying up to 64 KiB and
  8 descriptors per message. Names under `system.` can only be taken by
  root. Local sockets cannot be sent through local sockets.
* **Alternatives:** BSD `AF_UNIX` with paths in the VFS.
* **Why:** the display protocol needs message boundaries and descriptor
  passing (shared buffers), nothing more. Keeping names out of the VFS
  avoids socket nodes in PFS; refusing sockets-in-sockets avoids the
  reference cycles that Linux needs a garbage collector for.

## D-0.7-4: shared-memory objects

* **Choice:** `shm_create(size)` returns a descriptor; `mmap(MAP_SHARED)`
  of it maps the same pages in every process; `MAP_SHARED|MAP_ANONYMOUS`
  makes an unnamed object shared with children. Pages are allocated when
  the object is created (at most 64 MiB) and are never copy-on-write.
* **Why:** window buffers are written in full on every frame, so lazy
  allocation would only move the cost; eager pages keep the fault path
  simple (it maps the object's page). Page lifetime reuses the 0.6 share
  counts: the object holds one reference per page, each mapping one more.

## D-0.7-5: Bochs display adapter for mode setting

* **Choice:** runtime resolution changes through the Bochs DISPI registers
  of QEMU's standard VGA (`-vga std`), used only when its linear
  framebuffer is the one the bootloader reported. Twelve modes from 800x600
  to 2560x1440 are offered, filtered by video memory.
* **Alternatives:** virtio-gpu 2D.
* **Why:** the reference machine already uses `-vga std`; DISPI is a few
  port writes, while virtio-gpu needs a virtqueue driver and its own
  resource and scan-out management. Integer 2x scaling (optional in the
  roadmap) is not implemented.

## D-0.7-6: fonts

* **Choice:** stb_truetype 1.26 (public domain, pinned to a commit and a
  SHA-256) and DejaVu Sans, Sans Bold and Sans Mono 2.37 (Bitstream Vera /
  DejaVu licence, pinned SHA-256). Glyphs are rasterized once per font and
  size into a cache; anti-aliased coverage is blended in linear light;
  pair kerning comes from the font's `kern`/`GPOS` data (proportional faces
  only). The 0.1 Spleen bitmap fonts are the fallback when a font file
  cannot be loaded.
* **Why:** the roadmap's choice (stb_truetype first). Neither project
  publishes a digest next to the download, so the pinned digests are those
  of the files downloaded and inspected on 2026-11-06 (DEPENDENCIES.md).

## D-0.7-7: keymaps, repeat and text input in the display server

* **Choice:** `/dev/input` delivers raw scan codes; the server maps them
  with layout files from `/system/keymaps` (US and US-International with
  dead keys and an AltGr layer), repeats keys itself (configurable delay
  and rate; the keyboard's own repeats are dropped) and sends apps both key
  events and separate text events. The server also keeps the clipboard (its
  own copy, so content outlives the app that copied it).
* **Why:** the roadmap's "keymap files" and "text-input events separate
  from key events so an input method can plug in later". One process owns
  the keyboard state, so Caps Lock, dead keys and the LED stay consistent
  across apps.

## D-0.7-8: dialogs as sheets, apps single-instance

* **Choice:** the open and save dialogs are modal sheets drawn inside the
  app's window by the toolkit, not separate windows. Each app runs as one
  process with one main window; launching it again (dock, shortcut, Files
  opening a note) reaches the running instance.
* **Why:** a sheet needs no window-to-window parent protocol and keeps the
  dialog with its document. Single instances keep the 0.1 behaviour the
  interaction tests expect (one Notes, one Terminal).

## D-0.7-9: golden screenshots

* **Choice:** `make desktop` compares regions of QEMU screendumps with PNGs
  in `tests/golden/` (largest per-channel difference 8; at most 0.1 % of
  the pixels may differ). `--update-goldens` regenerates them; regenerated
  images are inspected by eye before they are committed.
* **Why:** rendering is deterministic under TCG, so the tolerance only
  absorbs differences in anti-aliasing should the code change slightly. The
  goldens are produced by Aurora itself; they show that rendering does not
  change unnoticed, not that it matches an external reference.

## 0.9 Hardening

Decisions for release 0.9. The 0.8 agent owns its own IDs; these are all
D-0.9-N so the two sets never collide.

## D-0.9-1: SMAP and the single-writer uaccess layer

* **Choice:** SMEP, SMAP and UMIP are enabled (CR4) with CR0.WP, right after
  the kernel's own page tables are installed. Every kernel access to user
  memory goes through three helpers in `kernel/arch/x86_64/uaccess.S`
  (`uaccess_copy_to`, `uaccess_copy_from`, `uaccess_strnlen`); they are the
  only code in the kernel that runs `stac`/`clac`. `make check`
  disassembles `kernel.elf` and fails if any `stac`/`clac` appears outside
  those symbols. Every interrupt entry runs `clac` first (user code can set
  AC with `popf`).
* **Alternatives:** scattered `stac`/`clac` at each copy site.
* **Why:** keeping AC-setting in one audited file makes SMAP a real
  boundary: a stray `*(user_ptr)` anywhere else faults. The callers validate
  the range first (`mm_prepare`), so the helpers never fault.

## D-0.9-2: Meltdown and KPTI

* **Choice:** the kernel reads the CPU's Meltdown status
  (`IA32_ARCH_CAPABILITIES.RDCL_NO`, and the AMD/Hygon vendor exemption) and
  logs it. Kernel page-table isolation (KPTI) is **not** implemented. On the
  QEMU reference CPU (`qemu64`, AuthenticAMD) Meltdown is reported "not
  affected", so the 0.2 isolation claim stands unqualified there.
* **Why:** KPTI is a large change (per-process shadow page tables, trampoline
  entry/exit) with a real performance cost, justified only on an affected
  CPU. The gap is documented: on a Meltdown-affected CPU the kernel's memory
  is readable from user space through the side channel, and the hardening
  acceptance would need KPTI added. `docs/threat-model.md` lists this.

## D-0.9-3: guarded IST stacks and the stack protector

* **Choice:** each CPU's #DF and NMI/#MC IST stacks are vmm-mapped above an
  unmapped guard page (like the task stacks), not kept in `.bss`. The kernel
  is built with `-fstack-protector-strong` and a global guard
  (`__stack_chk_guard`) randomised at boot from RDRAND/TSC before any
  protected function returns. `__stack_chk_fail` routes through the
  hardening fault path.
* **Why:** a stack overflow into a guard page faults instead of silently
  corrupting the next stack; the canary catches buffer overflows that do not
  reach the guard page.

## D-0.9-4: user ASLR and static PIE

* **Choice:** user programs are static position-independent executables
  (ET_DYN linked at 0, only `R_X86_64_RELATIVE` relocations, applied by the
  kernel loader). Each `exec` randomises the image base, the stack top, the
  heap start and the mmap search base. `AT_BASE` carries the load bias.
  Stacks are never executable (`PT_GNU_STACK` must be non-exec, enforced by
  the ELF validator), W^X holds for every mapping, and `MAP_JIT` is a
  reserved opt-in that returns `ENOTSUP`.
* **Alternatives:** a fixed load address (0.6-0.8) with no ASLR.
* **Why:** ASLR needs position independence; a static PIE keeps the no-
  dynamic-linker model while randomising every base. The loader accepts only
  RELATIVE relocations and no text relocations, so the image stays W^X.

## D-0.9-5: debug-build heap hardening

* **Choice:** test and fuzz builds (`AURORA_HEAP_DEBUG`) add a redzone after
  every allocation (checked on free), fill fresh payloads with `0xBE`, poison
  freed payloads with `0xDD` and hold them in a bounded FIFO quarantine
  (256 blocks / 1 MiB) checked for writes when they leave it, and treat a
  free of a quarantined block as a double free. Release builds keep the plain
  allocator.
* **Why:** these catch overflow, use-after-free and double-free in the guest
  suites and under the syscall fuzzer without the cost in the release image.

## D-0.9-6: minimal kernel UBSan

* **Choice:** test and fuzz builds compile most of the kernel with
  `-fsanitize=undefined` (minus `function`, `vptr` and the float-cast checks)
  and link a tiny in-kernel runtime (`kernel/core/ubsan.c`) that logs one
  `UBSAN:` line per site and continues. The guest harness fails on any
  `UBSAN:` line. The runtime, the coverage hook and the panic path are never
  instrumented.
* **Why:** full UBSan runtimes assume a hosted libc; a small runtime gives
  the reports without one.

## D-0.9-7: coverage-guided syscall fuzzing

* **Choice:** the `fuzz` build adds `-fsanitize-coverage=trace-pc`; the hook
  (`kernel/core/kcov.c`, never instrumented) records the kernel PCs a thread
  reaches inside a system call into a per-thread buffer exported through
  `SYS_KCOV`. A user-space fuzzer drives random syscalls and deduplicates
  findings by stack hash.
* **Why:** per-task coverage exported to user space is what the roadmap asks
  for, and trace-pc is the simplest coverage mode.

## D-0.9-8: ChaCha20/BLAKE2s CSPRNG

* **Choice:** entropy is collected into a BLAKE2s pool with a conservative
  bit estimate; at 256 bits the pool is hashed into a ChaCha20 key (fast key
  erasure on every request). Sources: RDSEED (full credit), RDRAND (credited
  only without RDSEED), boot-time timing jitter, interrupt timing (1 bit per
  64 interrupts) and virtio-rng. `getrandom` (and `SYS_GETRANDOM`) block
  until the pool is seeded and never afterwards.
* **Alternatives:** trusting RDRAND alone, or a non-cryptographic PRNG (the
  0.1-0.8 TSC xorshift, now replaced).
* **Why:** a single hardware source can fail or be backdoored; the pool mixes
  several and only claims a seed at 256 estimated bits.

## D-0.9-9: separate monotonic and wall clocks

* **Choice:** `CLOCK_MONOTONIC` is the PIT tick count (never adjusted);
  `CLOCK_REALTIME` is an offset from it, initialised from the RTC and stepped
  by root through `clock_settime` (the SNTP service). A step never moves the
  monotonic clock.
* **Why:** timers and timeouts must not jump when the wall clock is corrected.

## D-0.9-10: resource limits and the OOM killer

* **Choice:** per-process `RLIMIT_AS` (resident pages), `RLIMIT_NOFILE`
  (descriptors) and `RLIMIT_NPROC` (processes per real uid, default 24 for
  non-root). When a user page cannot be allocated the kernel kills the
  largest non-init process (logging `OOM_KILL`) and retries, instead of
  panicking. Root is exempt from `RLIMIT_NPROC` (like `CAP_SYS_RESOURCE`).
* **Why:** a non-root fork bomb must hit a limit while root's desktop and
  services keep running; out-of-memory must degrade, not panic.

## D-0.9-11: host parser fuzzers (libFuzzer with a fallback)

* **Choice:** `tools/fuzz_build.py` builds libFuzzer harnesses (ELF, PFS
  image, IPv4/UDP/TCP/DNS/DHCP, TrueType fonts, USB HID report descriptors)
  when the host clang ships libFuzzer; otherwise it builds a deterministic
  fixed-seed mutation driver (`driver_main.c`) with ASan/UBSan. The corpus
  and findings live in the repo. The network harness runs the real
  `net_rx`/`ip_input`/`udp_input`/`tcp_input` with stubbed I/O.
* **Why:** libFuzzer is coverage-guided and far more effective; the fallback
  keeps the harnesses runnable where it is unavailable, and the choice is
  recorded here as the roadmap requires.

## D-0.9-12: block-layer write log and crash-consistency replay

* **Choice:** in test builds the data-disk block device is wrapped
  (`kernel/fs/wlog.c`) to stream every write and flush to QEMU's ISA debug
  console (`-debugcon`). `tools/crashcheck.py` replays any prefix of the log
  onto a blank image and runs `pfs_fsck` plus a per-file check. Verifying
  NVMe FLUSH/FUA depends on 0.8's NVMe driver and is marked pending; the
  virtio-blk flush path is covered.
* **Why:** replaying recorded writes models power loss at any instant without
  real power loss, and reuses PFS's own shadow-paging commit order.

## D-0.9-13: TLS via BearSSL

* **Choice:** BearSSL 0.6 (TLS 1.2) is ported into user space (pinned,
  hash-verified). The HTTPS client validates the certificate chain and
  hostname against a CA bundle (`/system/etc/cacert.pem`, Mozilla's roots as
  distributed by curl, pinned and updatable by replacing the file). `fetch`
  execs it for `https://` URLs.
* **Alternatives:** Mbed TLS (TLS 1.3). BearSSL is smaller, has no dynamic
  allocation and is a single static library, which suits Aurora's no-malloc-
  in-the-library preference and the static-PIE link.
* **Why:** the roadmap's first choice set (BearSSL or Mbed TLS); BearSSL's
  size and allocation model fit Aurora.

## D-0.9-14: TLS test certificates use DNS names; each case fails for one reason

* **Choice:** BearSSL checks the server name against DNS subjectAltNames only
  (no IP-address SANs). The local test certificates therefore name
  `aurora-tls.test` and the client dials the host with `https --connect
  10.0.2.2` while still checking that name. Each server differs from the valid
  one in one property and must be rejected for exactly that reason: expired
  -> `expired`, self-signed -> `not-trusted`, other name ->
  `bad-server-name`; the valid one is accepted. A public fetch
  (example.com) checks the same path against the shipped CA bundle.
* **History:** a first version used IP SANs; every local case (even the
  valid one) then failed with `bad-server-name`, so the expired/self-signed
  rejections did not test what they claimed. That was a test bug, found by
  reporting BearSSL's error by name instead of a raw number, and is fixed.
* **Why:** a negative TLS test is only evidence if it fails for the intended
  reason.
