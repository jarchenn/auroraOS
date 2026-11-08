# Supported hardware

**QEMU device models tested; no physical machine verified yet.**

Aurora has run only inside QEMU (11.1, TCG, `pc` machine, the pinned OVMF
firmware or SeaBIOS). Every row below marked "tested" means tested **on
QEMU's emulation** of that device. No Aurora build has been run on a
physical computer, and the roadmap's reference machine (0.8a) has not been
chosen. Real devices differ from QEMU's models in timing, errata and
firmware; expect the first real machine to need fixes. Details of each
driver: [hardware.md](hardware.md).

## Tested in QEMU

| Area | QEMU device | Driver | Evidence |
|---|---|---|---|
| Firmware | OVMF edk2-stable202605 (UEFI x64), SeaBIOS | Limine 12.9.3 | `make smoke`, every suite |
| CPU | `qemu64,+nx`, 1-16 CPUs (1/2/4/8 tested) | SMP, LAPIC/IOAPIC, ACPI tables | `make smp` |
| Memory | 256 MiB minimum for the desktop image (D-INT-3; 128 MiB until 0.9.0), 256 MiB-1 GiB tested | physical memory manager | `make smoke` (256M/512M/1G), media `lowmem-256M` |
| Display | `-vga std` (Bochs DISPI), GOP framebuffer | framebuffer, mode setting | `make desktop` |
| Keyboard, mouse | i8042 PS/2; `usb-kbd`, `usb-mouse` on `qemu-xhci`, behind `usb-hub` | PS/2, xHCI + HID | `make integration`, `make hardware` (usb-hid-no-ps2) |
| Storage | `nvme`, `ahci` + `ide-hd`, `usb-storage`, `virtio-blk-pci` (legacy) | NVMe, AHCI, USB mass storage, virtio-blk | `make hardware`, `make storage` |
| Partitions | GPT (primary and backup), MBR live image | GPT parser, FAT32 writer | host `gpt`, `fat32`, `espboot`; `make hardware` |
| Network | `virtio-net-pci` (legacy), `e1000e` (82574L) | virtio-net, e1000e | `make network`, `AURORA_TEST_NIC=e1000e` |
| Audio | `intel-hda` + `hda-duplex` | HDA | `make hardware` (bit-exact capture) |
| Timers | PIT, LAPIC timer, HPET, TSC, CMOS RTC | | `make hardware` (time-hpet-tsc-rtc) |
| Power | ACPI S5 (`\_S5` byte scan), power button (SCI) | | `make smp`, `make integration` |
| Install, upgrade | NVMe target, USB stick live image | installer | `make hardware` (install-and-boot), `tools/upgrade_test.py` |

## Not supported

GPU acceleration (no native GPU drivers), Wi-Fi, Bluetooth, laptop power
management (battery, suspend, lid), Secure Boot (Limine's loader is not
signed), USB isochronous devices (webcams, USB audio), NVMe namespaces
with 4 KiB sectors, ATAPI drives, RTL8168 and other network cards than the
two above, multiple monitors, IPv6, TLS.

## Reporting results from real hardware

If you try Aurora on a real machine, record: the machine model, firmware
version, `cat /dev/hwinfo` and `cat /dev/disks` output, and the serial or
`netlog=IP:PORT` log ([hardware.md](hardware.md), "Boot and debug path").
Until such reports exist, this page says nothing about real hardware.
