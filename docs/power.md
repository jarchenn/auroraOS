# Power management (1.4)

1.4 adds an AML interpreter, ACPI S3 suspend-to-RAM with resume hooks in
every driver, battery/AC/lid/power-button handling, backlight control, CPU
idle states and frequency scaling. **Everything was tested on QEMU 11.1
only** (`tools/power_test.py`, [testing.md](testing.md)); no part has run on
a real laptop, and power draw in watts was not measured (QEMU cannot). The
decisions are D-1.4-1..10 in [decisions.md](decisions.md); the evidence is
the 1.4 matrix in `STATUS.md`.

## The AML interpreter: uACPI

`third_party/uacpi-6.1.1` is uACPI release 6.1.1 (MIT), pinned by commit and
SHA-256 in `tools/fetch_deps.py` and compiled into the kernel by
`tools/build.py` (D-1.4-1). The kernel side of its API is
`kernel/drivers/acpi_os.c`:

| uACPI needs | Aurora provides |
|---|---|
| table/RSDP access, `map`/`unmap` | the RSDP the 0.5 parser found; RAM, ACPI tables and NVS through the HHDM (ACPI memory is mapped read-write, never executable, since 1.4); "reserved" firmware memory (SeaBIOS keeps the FACS there) through a write-back mapping; everything else through the uncached MMIO window |
| port I/O, PCI configuration | `in*/out*`, configuration mechanism #1 (offsets < 256) |
| mutexes, events | sleeping primitives on the scheduler's wait queues (registered before the condition is checked, so no wakeup is lost) |
| spinlocks | kernel ticket spinlocks, each in its own lock-validator class |
| the SCI | `irq_install` on the FADT's SCI (an ISA IRQ, level, through the IOAPIC) |
| deferred work | the `acpi` kernel task: GPE methods (`_Lxx`/`_Exx`) and Notify handlers run there, under the BKL, never in the interrupt |

`kernel/drivers/acpi_aml.c` starts it after `pci_init` (AML may touch PCI
configuration space): tables, namespace load, `\_PIC(1)`, `_STA`/`_INI`,
GPEs, a Notify handler on the root and the fixed power-button event. The
0.5 table parser (`acpi_tables.c`) still runs first, because the APICs and
SMP are set up before the interpreter can run.

What the kernel evaluates, and decodes with the host-fuzzed decoders in
`kernel/drivers/acpi_power.c`:

| Object | Use |
|---|---|
| `\_S0`..`\_S5`, `_PTS`, `_SST`, `_WAK` | sleep states; S5 power-off now goes through `_PTS(5)` too |
| `_PRT` of the PCI root bridge, `_CRS`/`_SRS` of its link devices | INTx routing (GSI, trigger, polarity); the links' settings are written back after S3 (D-1.4-4) |
| `PNP0C0A` `_STA`, `_BIX` (else `_BIF`), `_BST` | batteries |
| `ACPI0003` `_PSR` | AC adapter |
| `PNP0C0D` `_LID` | lid |
| a device with `_BCL` + `_BCM` (`_BQC`) | backlight |
| a processor with `_PSS` + `_PCT` | P-states when there is no HWP/CPPC |

## Suspend to RAM (S3)

`kernel/core/suspend.c` runs in the power task (task 0), pinned to the boot
CPU (D-1.4-2):

1. **Notification**: the event `suspend` goes to `/dev/power`; the power
   task waits up to 2 s for every open reader to read it (the display
   server, the mixer, `systemctl`).
2. **Freeze**: `sched_freeze` lets only the power task and the idle tasks
   run. The BKL is released while waiting, so a task inside a system call
   finishes it and blocks; user code is preempted at the next tick.
3. **Drivers**: suspend hooks in this order (D-1.4-3): AHCI (flush, standby,
   ports stopped), NVMe (flush, shutdown notification), xHCI (halted),
   e1000e (receive/transmit off), HDA (stream stopped), virtio-blk (flush,
   reset), virtio-net (reset), display, PS/2. Then the PCI configuration of
   every function is saved (header, MSI, MSI-X control, PCIe device
   control).
4. **ACPI**: `_PTS(3)`, `_SST`; only wake GPEs stay enabled.
5. **CPUs**: every AP stops in its idle loop (`smp_park_self`). The boot
   CPU saves the IOAPIC redirection table, the HPET, CR0/CR4/EFER/PAT and
   the MTRRs, writes the AP trampoline into the low page as the FACS waking
   vector (real mode, then long mode on the trampoline's tables, then
   `bsp_resume64` on a private stack), saves its registers (`wake_save`)
   and writes SLP_TYP|SLP_EN.

Waking (QEMU: QMP `system_wakeup`) resets the machine; the firmware (OVMF or
SeaBIOS) jumps to the waking vector. `bsp_resume64` restores the control
registers and MTRRs, a fresh GDT/TSS and GS base, the IDT, and returns into
`suspend_enter` through `wake_restore`. In order: HPET (monotonic time does
not count the time asleep), SLP_TYP back to S0 and SCI_EN, PIC, PIT,
the IOMMU (2.0a, `vtd_resume`: root table, queued invalidation, fault
interrupt, translation, interrupt remapping; before the IOAPIC, whose saved
entries are in remappable format, and before any device), LAPIC and IOAPIC, interrupts on, APs restarted through the trampoline
(INIT-SIPI-SIPI; each restores the same control state and re-enters its
idle loop), PCI configuration and MSI-X tables, `_SRS` for the link
devices, `_WAK(3)`, runtime GPEs and the power button, P-state policy,
driver resume hooks in reverse order, the wall clock from the RTC, a DHCP
exchange, thaw, and the event `resume cycle=N`.

What each resume hook does:

| Driver | Resume |
|---|---|
| PS/2 | the whole i8042 initialisation again with interrupts off; keyboard/mouse decoders reset; LEDs restored |
| display | Bochs DISPI: the current mode programmed again, attribute controller unblanked, the screen repainted from the owner's buffer. A GOP-only framebuffer has no driver, so its mode is the firmware's business |
| virtio-blk/-net | device reset, the same features, the same (emptied) queue memory; receive buffers posted again |
| HDA | controller reset, CORB/RIRB, codec path, interrupt; the next write restarts the stream (what was buffered and unplayed at suspend is dropped) |
| e1000e | MAC reset and the boot programming with the same rings |
| xHCI | controller reset and programming, then **every known device enumerated again** on the same port (root ports first, then hub ports by depth): Enable Slot, Address Device, descriptors checked against the old vendor/product, SET_CONFIGURATION, then the class driver's hook (hub: endpoints, port power; HID: protocol, idle rate, interrupt transfers; mass storage: endpoints, TEST UNIT READY). `/dev/disk/usb0` and the input path keep their identity; a device that is gone or replaced is dropped |
| NVMe | controller disabled and enabled again with the same queue memory, I/O queue pairs created again |
| AHCI | AHCI mode, interrupts, each port restarted (spin-up, PHY, FIS/command list) |

Asynchronous I/O rings (2.0d) are memory only and need nothing across S3.
Their TIMEOUT operations and `SYS_AIO_ENTER` timeouts use the kernel's
millisecond clock (`time_ms()`, PIT/HPET based), which does not advance
while the machine is asleep: a deadline is pushed back by the time spent in
S3 (a 5 s timeout armed before a 1 h sleep expires 5 s of awake time later).

User space: `/dev/power` delivers `suspend` and `resume cycle=N`; the
mixer stops feeding the device while suspended, the display server forgets
held keys (keyboards are reset, so a held key never reports its release)
and repaints.

## Battery, AC adapter, lid, power button, backlight

The `acpi` task polls `_LID`, `_PSR` and `_BST` once a second and
immediately after any Notify; a change becomes an event (D-1.4-5):

```
battery \_SB_.BAT0 pct=75 state=discharging
ac offline
lid closed
button power
backlight 40
notify \_SB_.PCI0.S18_ 0x1
```

Policies (written to `/dev/power` by root): `button=poweroff|suspend|ignore`
(default poweroff, as before 1.4), `lid=suspend|ignore` (default suspend),
`backlight=N` (nearest `_BCL` level through `_BCM`, read back with `_BQC`),
`cpufreq=performance|powersave|N`. `/dev/powerinfo` and the system call
`SYS_POWER_STATUS` (220) report the state; the menu bar shows a battery
indicator on machines that have a battery or an AC adapter.

QEMU 11.1 has no battery, AC, lid or backlight models, so the test feeds a
real SSDT (`tools/ssdt_power.py`, assembled to AML by a small Python
assembler) whose methods read QEMU's `pc-testdev` latch at port 0xE0,
which the host writes through the HMP `o` command.

## CPU idle and frequency

`kernel/drivers/cpuidle.c` (D-1.4-6, D-1.4-7). Idle: MONITOR/MWAIT on the
CPU's `need_resched` flag with the deepest C-state hint CPUID leaf 5 lists,
entered right after STI; HLT when MWAIT is absent or under a hypervisor
(`idle=mwait|hlt` overrides). Each CPU counts idle entries and idle time
(TSC), reported in `/dev/powerinfo`.

Frequency: Intel HWP (IA32_PM_ENABLE, IA32_HWP_REQUEST with the
capabilities' range and an energy-performance preference), else AMD CPPC
(CPPC_ENABLE, CPPC_REQ), else ACPI `_PSS`/`_PCT` through the control
register `_PCT` names (IA32_PERF_CTL only with EIST; an I/O or memory
register otherwise), confirmed by the status register. QEMU's CPUs have
neither HWP nor CPPC nor EIST, so on QEMU only the `_PSS`/`_PCT` path over
an I/O register (the test SSDT) runs; HWP and CPPC are untested.

## Commands

| Command | Does |
|---|---|
| `systemctl suspend` / `systemctl sleep` | suspends; returns after resume |
| `systemctl poweroff` / `reboot` / `status` | as named; status shows battery, AC, lid, sleep support |
| Terminal `sleep` (no argument) / `suspend` | suspends (`sleep N` still runs the program) |
| Aurora menu > Sleep, Settings > Display > Sleep | suspends |
| `cat /dev/powerinfo` | battery, AC, lid, backlight, policies, ACPI counters, idle and frequency |
| `powertest status|events|cycles|idle` | the test helper (`user/bin/powertest.c`) |

## Not done / limits

* Real hardware: nothing measured (no laptop reference machine); watts
  not measured. Embedded controllers (EC operation regions, `_Qxx` query
  methods) have no driver, so a real laptop's battery and lid, which almost
  always go through the EC, would not report (D-1.4-8).
* S4 (hibernate), S1/S2, suspend-to-idle, runtime device power management
  (D-states), wake sources other than the firmware's (no `_PRW` setup for
  the lid or keyboard).
* Display resume only for Bochs DISPI; a native GPU driver would be needed
  on real hardware.
* `_PRT` of the root bridge only; devices behind PCI bridges keep the
  0.8 Interrupt-Line rule.
* The tick stays periodic (250 Hz on every CPU), which bounds idle wakeups;
  no tickless idle.
