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

.PHONY: all help deps run run-bios debug test smoke integration storage network smp stress posix desktop hardware soak check clean dist iommu hardening fuzz fuzz-run crashcheck tls syscall-fuzz aio bt btaudio btaudio-long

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
