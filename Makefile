# Aurora OS — thin Make front end. All logic lives in tools/*.py (stdlib only)
# so the same commands work on Linux, macOS and Windows (GNU make + Python 3).

ifeq ($(OS),Windows_NT)
PYTHON ?= python
else
PYTHON ?= python3
endif

B := $(PYTHON) tools/build.py
MEM ?= 256M
SMP ?= 1

.PHONY: all help deps run run-bios debug test conformance soak-long smoke integration storage network smp stress posix desktop hardware observability media fuzz-media soak check clean dist release release-test repro perf hardening fuzz fuzz-run crashcheck tls syscall-fuzz power fuzz-power network2 netfuzz storage2 users iommu aio bt osk btaudio btaudio-long update caps drivers ssh desktop24 dynlink ports ports-guest

all:
	$(B) build --variant release

help:
	@$(B) help

deps:
	$(PYTHON) tools/fetch_deps.py

run:
	$(B) run --memory $(MEM) --smp $(SMP)

run-bios:
	$(B) run --memory $(MEM) --bios

debug:
	$(B) debug --memory $(MEM)

test:
	$(B) test

smoke:
	$(B) build --variant release test panic
	$(PYTHON) tools/smoke_test.py

integration:
	$(B) build --variant test
	$(PYTHON) tools/interaction_test.py

storage:
	$(B) build --variant test
	$(PYTHON) tools/storage_test.py

network:
	$(B) build --variant test
	$(PYTHON) tools/network_test.py

# 1.5: networking expansion (IPv6, TCP, pf, reassembly, SSH, throughput) and its fuzz targets
network2:
	$(B) build --variant test release
	$(PYTHON) tools/network2_test.py

# SSH server (Dropbear): host OpenSSH/paramiko against the guest's port 22
ssh:
	$(B) build --variant test
	$(PYTHON) tools/ssh_test.py

netfuzz:
	$(PYTHON) tools/net_fuzz.py run --seconds 60

smp:
	$(B) build --variant test
	$(PYTHON) tools/smp_test.py

stress:
	$(B) build --variant test
	$(PYTHON) tools/smp_test.py --only stress --stress-seconds 1800

posix:
	$(B) build --variant test
	$(PYTHON) tools/posix_test.py

desktop:
	$(PYTHON) tools/build.py build --variant test
	$(PYTHON) tools/desktop_test.py

hardware:
	$(PYTHON) tools/build.py build --variant test
	$(PYTHON) tools/hardware_test.py

# 1.8: tracing, profiler, GDB stub, crash dumps (needs lldb, D-1.8-5)
observability:
	$(PYTHON) tools/build.py build --variant test
	$(PYTHON) tools/observability_test.py

# 1.6: desktop and media acceptance; fuzz targets
media:
	$(PYTHON) tools/build.py build --variant test
	$(PYTHON) tools/media_test.py

fuzz-media:
	$(PYTHON) tools/media_fuzz.py run --seconds 600

# 1.4: power management (S3 x100, battery/lid/button, idle) on QEMU
power:
	$(PYTHON) tools/build.py build --variant test
	$(PYTHON) tools/power_test.py

# 1.4: host fuzzers for the AML interpreter and the ACPI table parser
fuzz-power:
	$(PYTHON) tools/fuzz_power.py run --seconds 600

# 2.0a IOMMU (Intel VT-d): DMA remapping acceptance
iommu:
	$(B) build --variant test
	$(PYTHON) tools/iommu_test.py

# 2.1 Bluetooth: the stack in QEMU against the simulated USB adapter
# (tools/btsim.py over usb-redir) with scripted LE and classic HID devices
bt:
	$(B) build --variant test
	$(PYTHON) tools/bt_test.py

# 2.2 Bluetooth audio: A2DP source + AVRCP against the simulator's A2DP sink
# (bit-exact SBC, routing, volume, media keys, link drops). btaudio-long adds
# the 30-minute playback (SECONDS overrides 1800).
btaudio:
	$(B) build --variant test
	$(PYTHON) tools/btaudio_test.py

btaudio-long:
	$(B) build --variant test
	$(PYTHON) tools/btaudio_test.py --long $(or $(SECONDS),1800)

# 2.0b capability handles: forged/stale/foreign values, rights never raised
# (dup, reduce, IPC, ring), device/IRQ/DMA handles on capstub, the sandbox on
# handles, a model-checked garbage run; at -smp 1 and -smp 4
caps:
	$(B) build --variant test
	$(PYTHON) tools/caps_test.py --smp 1
	$(PYTHON) tools/caps_test.py --smp 4

# 2.0c user-space drivers: kill NVMe/NIC drivers under load, malicious DMA
# (VT-d on and off), supervisor fallback, drivers=kernel, performance;
# at -smp 1 and -smp 4 (perf only at -smp 1)
drivers:
	$(B) build --variant test
	$(PYTHON) tools/drivers_test.py --smp 1
	$(PYTHON) tools/drivers_test.py --smp 4 --no-perf

# 2.0d asynchronous I/O rings: acceptance, stress, leak checks, benchmarks
aio:
	$(B) build --variant test
	$(PYTHON) tools/aio_test.py

soak:
	$(B) build --variant test
	$(PYTHON) tools/interaction_test.py --soak 240

# 0.9 hardening
hardening:
	$(B) build --variant test
	$(PYTHON) tools/hardening_test.py

tls:
	$(B) build --variant test
	$(PYTHON) tools/tls_test.py

crashcheck:
	$(B) build --variant test
	$(PYTHON) tools/crashcheck.py --cuts 1000 --rounds 150 --device virtio
	$(PYTHON) tools/crashcheck.py --cuts 1000 --rounds 150 --device nvme

fuzz:
	$(PYTHON) tools/fuzz_build.py ci

fuzz-run:
	$(PYTHON) tools/fuzz_build.py run --seconds 60

# 0.9d: the coverage-guided syscall fuzzer at -smp 4. SECONDS defaults to one
# hour; the 24-hour acceptance run is AURORA_FUZZ_SECONDS=86400 (see STATUS.md).
syscall-fuzz:
	$(B) build --variant fuzz
	$(PYTHON) tools/syscall_fuzz.py --smp 4 --seconds $(or $(SECONDS),3600)

check:
	$(B) check --variant release

clean:
	$(B) clean

dist:
	$(B) dist

# 1.0d release engineering, 1.0g performance baseline
release:
	$(B) release

release-test:
	$(PYTHON) tools/release_test.py

repro:
	$(PYTHON) tools/repro_test.py

perf:
	$(B) build --variant test
	$(PYTHON) tools/perf_test.py

# 1.7 storage expansion: removable media interop, hot-pull, snapshots,
# quotas, encryption (tools/storage2_test.py)
storage2:
	$(B) build --variant test
	$(PYTHON) tools/storage2_test.py

# 1.3 multi-user and sandboxing: login screen, home isolation, sandboxes,
# elevation and the audit log (tools/users_test.py)
users:
	$(B) build --variant test
	$(PYTHON) tools/users_test.py

# On-screen keyboard: setup with a mouse only, no keyboard device in the guest
# (tools/osk_test.py; the release build is checked for key-logging strings)
# 2.4: desktop and apps (virtual desktops, snapping, notifications, search, Files, the new apps, ...)
desktop24:
	$(B) build --variant test
	$(PYTHON) tools/desktop24_test.py

osk:
	$(B) build --variant test release
	$(PYTHON) tools/osk_test.py
# 1.0h: the release soak at -smp 4 (HOURS=72 is the 1.0 requirement)
HOURS ?= 6
soak-long:
	$(B) build --variant test
	$(PYTHON) tools/soak_test.py --hours $(HOURS)

# 1.0c: ABI conformance (frozen tables, every call and protocol message, the pinned 1.0 binaries)
conformance:
	$(B) build --variant test
	$(PYTHON) tools/conformance_test.py

# 2.3: signed system updates: feed over HTTPS, download, install, boot
# counting and automatic rollback (tools/update_test.py; test keys only)
update:
	$(B) build --variant test release
	$(PYTHON) tools/update_test.py
# 1.1 self-hosting (tools/toolchain.py all builds the toolchain first)
.PHONY: toolchain selfhost selfhost-host selfhost-compiler selfhost-clang vcs
toolchain:
	$(PYTHON) tools/toolchain.py all

selfhost:
	$(PYTHON) tools/selfhost_test.py

selfhost-host:
	$(PYTHON) tools/selfhost_test.py --host

selfhost-compiler:
	$(PYTHON) tools/selfhost_test.py --compiler

selfhost-clang:   # the whole of bin/clang on Aurora (many hours under TCG)
	$(PYTHON) tools/selfhost_test.py --compiler --sample 0 --timeout 55000

vcs:
	$(B) build --variant release
	$(PYTHON) tools/vcs_test.py

# 1.2: dynamic linking (ld.so, libc.so, lazy binding, ASLR, libc update) and
# the ports tree (tools/ports.py on the host, tools/ports_test.py on Aurora)
dynlink:
	$(B) build --variant test
	$(PYTHON) tools/dynlink_test.py

ports:
	$(PYTHON) tools/ports.py test

ports-guest:
	$(B) build --variant test
	$(PYTHON) tools/ports_test.py
