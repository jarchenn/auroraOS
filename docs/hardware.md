# Hardware support (0.8)

0.8 adds the drivers a typical x86-64 UEFI machine needs. **None of them has
run on real hardware**: no reference machine was available (0.8a, decision
D-0.8-1). Every driver below was written against the specification and
tested on QEMU's model of the device (`make hardware`, see
[testing.md](testing.md)). Emulated devices are simpler and more forgiving
than silicon; expect real machines to need fixes.

## Boot and debug path

| Feature | Where | Notes |
|---|---|---|
| UEFI boot | Limine 12.9.3 `BOOTX64.EFI` | GOP framebuffer, UEFI memory map, RSDP from the configuration table, exit from boot services are Limine's. CI boots through a pinned, hash-verified OVMF (`third_party/ovmf-edk2-stable202605-r1`, D-0.8-11) |
| Kernel command line | `limine.conf` `cmdline:` | `netlog=IP:PORT`, `pci=nomsix`, `pci=nomsi`, `home=<partition>` |
| Serial console | COM1 (0.1) | unchanged |
| UDP log streaming | `kernel/net/netlog.c` | `netlog=IP:PORT`: the whole log of this boot, then every new line, as UDP datagrams of whole lines, from the network task once DHCP is done. Lines lost to the 32 KiB ring are reported |
| Panic log in RAM | `kernel/core/pstore.c` | 64 KiB at phys 0x3000000 (D-0.8-2): log ring + panic report with CRCs; survives a warm reset; next boot prints `pstore| ...` and serves `/dev/pstore`. `echo panic > /dev/pstore` forces a panic (root) |
| Boot files | `/dev/boot/kernel`, `/dev/boot/<module>` | the kernel file and modules as Limine loaded them (the installer copies them) |

## PCI and interrupts (`kernel/drivers/pci.c`)

Configuration mechanism #1 over all 256 buses; BAR sizing including 64-bit
memory BARs; capability walk (MSI, MSI-X, PCIe). `pci_irq_setup` gives a
device MSI-X vectors, else one MSI vector, else INTx (level triggered,
shared, through the IOAPIC; D-0.8-3). There is no ECAM (MCFG) support:
extended configuration space is not reachable.

## Storage

| Driver | Device | Notes |
|---|---|---|
| AHCI (`ahci.c`) | class 01.06.01 | BIOS/OS hand-off, one command slot per port, READ/WRITE DMA EXT, FLUSH CACHE EXT, LBA48 ATA disks only (no ATAPI, no NCQ, no hot-plug) |
| NVMe (`nvme.c`) | class 01.08.02 | admin queue, Identify, two I/O queue pairs on MSI-X vectors 1 and 2 (admin on 0), PRP lists (64 KiB per command), namespace 1 with 512-byte blocks only |
| USB mass storage (`usb_msc.c`) | class 08/06/50 | bulk-only transport, SCSI READ/WRITE(10), 16 KiB per command, LUN 0, 512-byte blocks; 1.7: hot-unplug (requests fail at once, the slot and name are reused on replug), eject (SYNCHRONIZE CACHE + START STOP UNIT) |
| Block layer (`blkdev.c`) | | registry, GPT partitions (`kernel/fs/gpt.c`, backup header fallback), 1.7: MBR partitions (primary entries), `/dev/disk/<name>` (root; raw sectors), `/dev/disks` (list); 1.7: removable devices are mounted at `/media` (`media_blk.c`, docs/filesystem.md) |

Transfers are synchronous and spin under the BKL until the interrupt and the
completion arrive (D-0.8-4). `/home` uses an Aurora-typed GPT partition
when there is no virtio data disk (D-0.8-5).

## USB (`xhci.c`, `usb_hid.c`, `usb_msc.c`, `hid_parse.c`)

xHCI with BIOS hand-off, scratchpads, one interrupter; USB2 ports are
reset, USB3 ports train themselves; Enable Slot / Address Device /
Evaluate Context / Configure Endpoint; hubs (power, reset, route strings,
TT for low/full-speed devices behind high-speed hubs, depth 3); root-port
hot-plug from port-change events (hub-port hot-plug is not handled). 1.7:
unplugging is handled too: a transfer to a device whose root port lost its
connection ends at once, the class driver is told (`disconnect`), and a
mass-storage stick's mounts go away (D-1.7-9). Class
drivers: HID keyboards (boot protocol, LEDs by SET_REPORT), HID mice
(report protocol through the descriptor parser, boot as the fallback),
mass storage. HID records join PS/2 in `/dev/input` (D-0.8-8), so the
desktop works on machines whose firmware stops PS/2 emulation. Not done:
isochronous transfers, USB 3 hubs' own descriptor features, streams,
endpoint halt recovery beyond a REQUEST SENSE retry.

## Network (`e1000e.c`)

Intel 82574L (8086:10D3 only): legacy descriptors, 64 RX / 32 TX buffers,
MSI-X with all causes on vector 0 (IVAR), MSI or INTx. It sits behind the
0.4 stack through `struct netdev`. RTL8168: not implemented (no QEMU model,
D-0.8-12).

## Audio (`hda.c`, `user/bin/mixer.c`, `user/bin/play.c`)

Intel HDA controller reset, CORB/RIRB, codec widget-graph walk, output pin
to DAC path, 48 kHz 16-bit stereo on one output stream (D-0.8-7).
`/dev/audio` (root, one opener) blocks writers while its 64 KiB ring is
full and zeroes played segments, so underruns are silent. The `mixer`
service owns it and mixes clients connected to `system.audio`;
`play FILE.wav` (48 kHz, 16-bit, mono or stereo), `play -v N`, `play -s`.

## Time (`hpet.c`, `rtc.c`)

HPET main counter, TSC calibrated against it, invariant-TSC check (used for
fine time only when invariant), CMOS RTC (UTC). The PIT/LAPIC remain the
tick source (D-0.8-9). Display: the GOP/Limine framebuffer as before; no
native GPU driver (deferred by the roadmap).

## Installer (`user/bin/install.c`, `kernel/fs/fat32.c`, `kernel/fs/espboot.c`)

`install --list`, `install --yes DISK`: GPT, 64 MiB FAT32 ESP with Limine,
`limine.conf`, kernel and initramfs, and an Aurora partition that the kernel
formats on first boot; files are read back and compared (D-0.8-6). Only
root can write raw disks. It refuses the boot disk, partitions, read-only
and small disks. It was run only on QEMU disk images.

1.0e: on a disk that already holds Aurora, `install --yes DISK`
**upgrades** instead: only the ESP is written; the running system becomes
generation N+1 (`/boot/aurora/kernel-<N+1>.elf`, `initramfs-<N+1>.img`) and
boot-menu entry 1, the previous entry 1 stays as entry 2
("Aurora OS <version> (previous)"), older generations are deleted, and the
Aurora partition (`/home`) is not written. The writes are ordered so that a
power cut at any point leaves a bootable entry; re-running the command
finishes an interrupted upgrade (D-1.0-50, D-1.0-51). `install --status
DISK` prints the menu's entries; `install --yes --erase DISK` forces a
fresh install. Installs made by 0.8 (fixed names `kernel.elf`,
`initramfs.img`) are upgraded too; their files become entry 2 and are
removed by the upgrade after that. Tests: host `espboot`,
`tools/upgrade_test.py`.
## Power management (1.4)

Every driver above has suspend and resume hooks (S3), INTx goes through the
ACPI `_PRT`, and the AML interpreter (uACPI) handles batteries, the lid,
the power button, backlight and P-states: see [power.md](power.md). As for
the rest of 0.8: QEMU device models only.

## Diagnostics

`cat /dev/hwinfo` prints one line per subsystem with interrupt modes and
counters (NVMe commands per queue, interrupts per vector, PRP-list
commands, AHCI commands, e1000e frames, HDA position, xHCI events, USB
devices, HID reports, mass-storage commands, block statistics).

## 1.6 additions (QEMU only)

| Feature | Where | Notes |
|---|---|---|
| virtio-gpu 2D | `kernel/drivers/virtio_gpu.c` | modern virtio-pci transport (capabilities in configuration space), control queue polled with a 1 s timeout, one host resource per scan-out backed by guest memory; `/dev/display` uses it when present (D-1.6-8). Tested with `-vga none -device virtio-gpu-pci,max_outputs=2` (`make media`, `multi-display`) |
| HDA capture | `kernel/drivers/hda.c` | path from an ADC to a line-in/microphone pin, first input stream descriptor, `/dev/audioin`; tested only against QEMU's `none` backend (silence), D-1.6-7 |
