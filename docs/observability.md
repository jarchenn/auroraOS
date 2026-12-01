# Observability (1.8)

Four tools for looking inside a running or crashed Aurora: static
tracepoints, an NMI sampling profiler, a GDB remote stub on COM2 and crash
dumps written to a reserved partition. Decisions are D-1.8-1..9 in
[decisions.md](decisions.md); the acceptance suite is `make observability`
([testing.md](testing.md)). Everything was tested on QEMU only.

## Tracing

```
trace record [-c CATS] [-o OUT] [-t SECONDS] [-d MS] [-- COMMAND ARGS...]
trace view [-n N] [FILE]
trace bench [ITERATIONS]
python tools/trace2chrome.py TRACE OUT.json     # open in ui.perfetto.dev or chrome://tracing
```

Tracepoints (`TRACE(category, type, a, b)`, `kernel/include/core/trace.h`):

| Category | Event | Where | a / b |
|---|---|---|---|
| sched | `sched_switch` | `switch_to` | prev tid \| next tid << 32 / next task name (8 bytes) |
| sched | `sched_wake` | `wake_locked` | woken tid |
| syscall | `sys_enter`, `sys_exit` | `syscall_dispatch` | number / result |
| irq | `irq_enter`, `irq_exit` | `interrupt_dispatch` (vectors >= 32 except 0x80) | vector |
| fault | `page_fault` | `interrupt_dispatch` (vector 14) | CR2 / RIP |
| block | `block_io` | `blk_read`/`blk_write`, virtio-blk | LBA / sectors \| write << 63 |
| net | `net_rx`, `net_tx` | the 0.4 stack's frame input and output | length |
| user | `user_mark` | `SYS_TRACE_MARK` (181) | id / arg; the display server marks frame begin (1) and end (2) |

Kernel tasks have tid `0x10000 + task id`. A disabled tracepoint is one
relaxed load of `g_trace_mask` and a branch predicted not taken.

**Rings.** One ring of 16384 records (32 bytes plus a sequence word) per
CPU, allocated from physical pages on the first `START`. A producer
reserves a slot by compare-and-swap on the ring head (so interrupts that
nest on the same CPU are safe), fills it and publishes it with a release
store of the slot's sequence number; the reader (`SYS_TRACE` READ, root,
under the BKL) copies published slots up to the first unpublished one and
advances the tail. A full ring drops the new record and increments the
CPU's `lost` counter; nothing is overwritten. `START` discards unread
records by moving the tail to the head, so it never races a producer.
NMI handlers do not trace.

**Files.** `trace record` and `prof record` write a container
(`user/bin/obsfile.h`): a 512-byte header with per-CPU written/lost/read
counters, then the records. `OUT` may be a raw disk or partition
(`/dev/disk/nvme0p1`) because PFS keeps files below 64 KiB; the tests read
the container straight from the host's disk image (`tools/obsfile.py`).

**Chrome trace export.** `tools/trace2chrome.py` writes Trace Event JSON:
one track per CPU with a slice per scheduled task, IRQ slices nested inside,
system calls that entered and left on one CPU without a switch, instants
for faults, block I/O, network frames and wakeups, and the display server's
frames as slices on a process track of their own.

## Sampling profiler

```
prof record [-r HZ] [-t SECONDS] [-o OUT] [-- COMMAND ARGS...]
prof view [-n N] [FILE]
python tools/aurora_prof.py PROFILE [--top N] [--json OUT]
```

QEMU's TCG CPUs have no performance counters (CPUID leaf 0xA reports
version 0) and WHPX is not available on the development host, so the
sampling clock is an HPET comparator (D-1.8-2): one-shot, re-armed on every
tick, routed to an IOAPIC input in 16..23 with NMI delivery to the boot
CPU, which forwards an NMI IPI to the other CPUs. Every CPU's NMI handler
writes `{rip, user/kernel, idle, pid, name, load bias}` into its own
single-producer ring (16384 samples). NMIs also sample code running with
interrupts disabled. QEMU's `pc` machine only lets the HPET reach IOAPIC
input 2 (the PIT's), so the profiler needs
`-global hpet.hpet-intcap=0xff0104` (q35's and real chipsets' routing);
without a usable input `prof record` fails with "Not supported".

Symbols are resolved on the host (D-1.8-3): `tools/aurora_prof.py` reads
`build/<variant>/kernel.elf` for kernel samples and the program's ELF in
`build/<variant>/user` (by the recorded process name) for user samples,
after subtracting the recorded load bias.

**Test builds only:** `touch /home/prof_load` makes the display server
recompose the whole screen every frame; `touch /home/prof_hot` adds
`compositor_planted_hotspot()`, which runs after every frame for twice the
frame's time plus 4 ms (the acceptance test's known answer).

## GDB remote stub (COM2)

Boot with `gdb=com2` on the kernel command line (`tools/hwimage.py`
`cmdline=`), attach QEMU's second serial port to a socket, then:

```
qemu ... -serial file:com1.log -serial tcp:127.0.0.1:1235,server=on,wait=off
lldb build/test/kernel.elf -o "gdb-remote 127.0.0.1:1235"
gdb build/test/kernel.elf -ex "target remote localhost:1235"   # protocol-compatible; not tested
```

The debugger's first byte (a packet or Ctrl-C) raises COM2's IRQ and stops
the machine: that CPU runs the protocol with interrupts off and sends an
NMI to the others, which wait in their NMI handlers. Threads are CPUs
(thread id = CPU index + 1). Supported: `?`, `g`/`G`, `p`/`P`, `m`/`M`,
`c`, `s` (any CPU), `Z0`/`z0` software breakpoints, `H`, `T`,
`qSupported`, `qXfer:features:read` (an x86-64 target description),
`qfThreadInfo`, `qC`, `qThreadExtraInfo`, `D`, `k`. Memory accesses
translate the address through the current page tables and go through the
direct map: an unmapped address returns an error instead of faulting, user
pages need no SMAP window, and breakpoints are written into the read-only
kernel text through its direct-map alias, so the W^X mappings are not
changed (D-1.8-6). `/dev/kdebug` (root) offers `echo bp > /dev/kdebug`,
which calls `gdbstub_test_target()`.

## Crash dumps

A GPT partition of type `6A5B3C2D-8E1F-4A7B-9C0D-43524153484B` ("Aurora
crash dump") on an NVMe disk receives a dump on every panic (D-1.8-4):

* sector 0: header (`AURDUMP1`, ELF size and CRC-32, panicking CPU, CPU
  count, uptime, build id, panic message, header CRC);
* byte 4096 on: an ELF core file (`ET_CORE`, EI_OSABI GNU/Linux so GDB and
  LLDB use their x86-64 `CORE` note layouts) with `NT_PRPSINFO`,
  `NT_AUXV` (AT_ENTRY = the kernel's entry point), one `NT_PRSTATUS` per
  CPU (panicking CPU first; registers from `panic()` itself or the
  exception frame; other CPUs from the halt IPI's or an NMI's frame), and
  `PT_LOAD` segments for the kernel image (text, data, bss) and the stack
  pages each CPU was on.

The panic path writes it with interrupts off through the driver's polled
`panic_write` (NVMe: its own bounce buffer and PRP list, I/O queue 1,
completions polled by phase bit). The next boot logs
`crashdump: previous dump: ...` and serves the ELF file as
`/dev/crashdump` (root). Load it with:

```
lldb build/test/kernel.elf --core core.elf      # or: gdb build/test/kernel.elf core.elf
```

`echo crash > /dev/kdebug` panics through
`crashtest_level1 -> crashtest_level2 -> crashtest_level3 -> panic`, the
backtrace the acceptance test checks. User memory and the heap are not in
the dump.

## System calls

`SYS_TRACE` (180, root): START mask, STOP, READ cpu, STATS, BENCH;
`SYS_TRACE_MARK` (181, anyone, no BKL); `SYS_PROF` (182, root): START hz,
STOP, READ cpu, STATS. Structures are in `kernel/include/abi/aurora_abi.h`.

## Compatibility with 0.9

The stub and the dump writer never use `stac`/`clac` or touch user memory
through user addresses, so 0.9's SMAP checks and its `make check` rule
(only `uaccess.S` may set AC) hold. Kernel addresses are only shown to the
debugger, never on the screen console. When 0.9's static PIEs are merged,
`proc_load_bias()` in `kernel/core/prof.c` must return `p->load_bias`
(today it returns 0, which is correct for the fixed-address programs of
0.6-0.8); `tools/aurora_prof.py` already subtracts the recorded bias.
