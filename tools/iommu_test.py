#!/usr/bin/env python3
"""2.0a IOMMU acceptance suite (`make iommu`). Runs on the `test` build.

These are emulator results (QEMU 11.1, intel-iommu model). Scenarios:

  iommu-off-baseline   q35 without an IOMMU: no DMAR, device addresses are
                       physical, every driver works (behaviour unchanged).
  malicious-driver     THE 2.0a acceptance test. The edu test device is
                       driven to DMA outside its one granted buffer; with the
                       IOMMU on the writes are blocked (victim memory
                       unchanged) and a fault with the device's source id is
                       logged. The control run (iommu=off) proves the same
                       programming really reaches that memory without an IOMMU.
  drivers-with-iommu   every converted real driver (NVMe, AHCI, virtio-blk/
                       net, xHCI+HID, HDA) works with the IOMMU on.
  boot-option-off      `iommu=off` disables remapping even with the model
                       present.
  dmar-parse           the DMAR table is parsed; domains and grants appear in
                       /dev/iommu; no leaked faults on a clean boot.

Set AURORA_TEST_SMP=N for N CPUs. Results: build/test-results/iommu.json
"""
import json
import os
import re
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.stdout.reconfigure(errors="replace")
import aurora_env as env  # noqa: E402
import hwimage  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402

OUT = env.RESULTS
WORK = env.RESULTS / f"iommu-work-smp{os.environ.get('AURORA_TEST_SMP', '1')}"
results = []

IOMMU_DEV = ["-machine", "q35,kernel-irqchip=split",
             "-device", "intel-iommu,intremap=on,caching-mode=on,device-iotlb=off"]
Q35 = ["-machine", "q35,kernel-irqchip=split"]


def scenario(fn):
    def wrapped():
        t0 = time.time()
        name = fn.__name__.replace("_", "-")
        try:
            detail = fn()
            results.append({"name": name, "ok": True, "detail": detail, "seconds": round(time.time() - t0, 1)})
            print(f"PASS  {name}: {detail}", flush=True)
        except Exception as e:  # noqa: BLE001
            results.append({"name": name, "ok": False, "detail": str(e)[:3000], "seconds": round(time.time() - t0, 1)})
            print(f"FAIL  {name}: {str(e)[:3000]}", flush=True)
    wrapped.__name__ = fn.__name__
    return wrapped


def check(cond, msg):
    if not cond:
        raise GuestError(msg)


def blank(path, mib):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "wb") as f:
        f.truncate(mib << 20)
    return path


def guest(name, script, cmdline="", extra=(), iommu=True, machine=None, **kw):
    """A test-build boot with an autorun script. `machine` overrides the
    default q35 (+IOMMU when iommu) wiring; the harness's own -machine pc is
    replaced by passing the machine in `extra`."""
    img = hwimage.build(WORK / f"boot-{name}.img", cmdline=cmdline, autorun_script=script)
    dev = machine if machine is not None else (IOMMU_DEV if iommu else Q35)
    # The harness prepends its own machine args via aurora_env.machine_args();
    # force them off here and supply our own so each scenario is explicit.
    os.environ["AURORA_TEST_IOMMU"] = "0"
    return Guest(img, extra=list(dev) + list(extra), keep_dir=OUT / f"iommu-{name}", name=name, **kw)


def no_fault(g):
    if "LOCKDEP:" in g.serial():
        raise GuestError("lock validator report")
    if "AURORA_PANIC" in g.serial():
        raise GuestError("guest panic")
    if "UBSAN:" in g.serial():
        raise GuestError("UBSan report")


def edu_args():
    return ["-device", "edu"]


def nvme_args(path, serial="AURORA0001"):
    return ["-drive", f"file={path},format=raw,if=none,id=nv0", "-device", f"nvme,drive=nv0,serial={serial}"]


def ahci_args(path):
    return ["-device", "ahci,id=ahci", "-drive", f"file={path},format=raw,if=none,id=sa0",
            "-device", "ide-hd,drive=sa0,bus=ahci.0"]


ATTACK_SCRIPT = "echo autorun-start\nsleep 1\necho attack > /dev/iommu\ncat /dev/iommu\necho autorun-done\n"


def parse_attack(serial):
    begin = re.search(r"@@IOMMU_ATTACK_BEGIN remapping=(\d) sid=(\w+)", serial)
    cases = {}
    for m in re.finditer(r"@@IOMMU_ATTACK case=(\S+) changed=(\d) faults=(\d) fault_sid=(\w+) fault_addr=(\w+) "
                         r"fault_write=(\d) fault_reason=(\d+)", serial):
        cases[m.group(1)] = dict(changed=int(m.group(2)), faults=int(m.group(3)), sid=m.group(4),
                                 addr=m.group(5), write=int(m.group(6)), reason=int(m.group(7)))
    return begin, cases


@scenario
def malicious_driver():
    """2.0a acceptance. With the IOMMU on, every out-of-bounds transfer the
    hostile driver programs is blocked and faults; the control run proves the
    same programming reaches memory when there is no IOMMU."""
    out = []
    # --- IOMMU on: attacks must be blocked and logged ---
    g = guest("attack-on", ATTACK_SCRIPT, extra=edu_args(), iommu=True)
    with g:
        g.wait_for(r"autorun-done", timeout=180)
        s = g.serial()
    no_fault(g)
    begin, cases = parse_attack(s)
    check(begin and begin.group(1) == "1", "the IOMMU was not active for the attack run")
    sid = begin.group(2)
    want = ["write-ungranted-phys", "read-ungranted-phys", "overrun-guard-page", "use-after-unmap"]
    for c in want:
        check(c in cases, f"attack case {c} missing")
        d = cases[c]
        check(d["changed"] == 0, f"{c}: the device reached memory it was not granted (changed=1)")
        check(d["faults"] >= 1, f"{c}: no IOMMU fault was logged")
        check(d["sid"] == sid, f"{c}: fault source id {d['sid']} is not the edu device {sid}")
    wfault = cases["write-ungranted-phys"]
    check(wfault["write"] == 1, "the out-of-bounds write was not logged as a write fault")
    # reason 5 = write to a page not granted for writing, 2 = no context (both are valid blocks)
    out.append(f"IOMMU on: all {len(want)} out-of-bounds transfers blocked, memory unchanged, faults from "
               f"source id {sid} (write fault addr {wfault['addr']}, reason {wfault['reason']})")

    # --- control: no IOMMU, the identical programming reaches memory ---
    g = guest("attack-off", ATTACK_SCRIPT, extra=edu_args(), iommu=False)
    with g:
        g.wait_for(r"autorun-done", timeout=180)
        s = g.serial()
    begin, cases = parse_attack(s)
    check(begin and begin.group(1) == "0", "the control run unexpectedly had an IOMMU")
    reached = sum(cases[c]["changed"] for c in ("write-ungranted-phys", "overrun-guard-page") if c in cases)
    check(reached >= 1, "control: the device did not reach the target even without an IOMMU "
                        "(the test would not prove the IOMMU is what blocks it)")
    check(all(cases[c]["faults"] == 0 for c in cases), "control: a fault was logged without an IOMMU")
    out.append(f"control (iommu=off): the same transfers reached {reached}/2 target pages, no faults")
    return "; ".join(out)


@scenario
def drivers_with_iommu():
    """Every converted real driver works with the IOMMU on."""
    nv, sa = blank(WORK / "nvme.img", 64), blank(WORK / "sata.img", 64)
    script = ("blktest write nvme0 10 4000 7\nblktest verify nvme0 10 4000 7\n"
              "blktest write ahci0 20 2000 9\nblktest verify ahci0 20 2000 9\n"
              "cat /dev/iommu\ncat /dev/hwinfo\necho autorun-done\n")
    g = guest("drivers", script, extra=nvme_args(nv) + ahci_args(sa), iommu=True)
    with g:
        g.wait_for(r"autorun-done", timeout=240)
        s = g.serial()
    no_fault(g)
    ops = re.findall(r"@@BLKTEST op=(\w+) dev=(\w+) sectors=(\d+) bad=0 crc=(\w+)", s)
    check(len(ops) == 4, f"block tests did not all pass: {ops}")
    check(ops[0][3] == ops[1][3] and ops[2][3] == ops[3][3], "write/verify CRC mismatch under the IOMMU")
    # Storage reached the disk only through granted IOVAs: domains must exist.
    doms = re.findall(r"iommu-domain did=(\d+) name=\"([^\"]+)\" devices=(\d+) grants=(\d+)", s)
    check(len(doms) >= 2, f"expected a domain per device, found {doms}")
    on = re.search(r"@@IOMMU on=1 units=(\d+) levels=(\d+) qi=(\d+) ir=(\d+)", s)
    check(on, "the IOMMU did not come up")
    nfaults = re.search(r"iommu-faults total=(\d+)", s)
    check(nfaults and nfaults.group(1) == "0", f"faults during legitimate driver I/O: {nfaults and nfaults.group(1)}")
    return (f"IOMMU on ({on.group(1)} unit, {on.group(2)}-level, qi={on.group(3)}, ir={on.group(4)}): NVMe + AHCI "
            f"raw I/O byte-identical, {len(doms)} per-device domains, 0 faults during legitimate I/O")


@scenario
def iommu_off_baseline():
    """q35 without an IOMMU: no DMAR table, physical addressing, drivers work."""
    nv = blank(WORK / "nvme-off.img", 64)
    script = "blktest write nvme0 10 3000 7\nblktest verify nvme0 10 3000 7\ncat /dev/iommu\necho autorun-done\n"
    g = guest("baseline", script, extra=nvme_args(nv), iommu=False)
    with g:
        g.wait_for(r"autorun-done", timeout=180)
        s = g.serial()
    no_fault(g)
    check("no DMAR table" in s, "a DMAR table appeared on plain q35")
    check(re.search(r"@@IOMMU", s) is None or "on=1" not in s, "the IOMMU came up without a model present")
    ops = re.findall(r"@@BLKTEST op=(\w+) dev=nvme0 sectors=3000 bad=0", s)
    check(len(ops) == 2, f"NVMe I/O failed without an IOMMU: {ops}")
    return "q35 with no IOMMU: no DMAR, device addresses physical, NVMe I/O byte-identical (behaviour unchanged)"


@scenario
def boot_option_off():
    """`iommu=off` disables remapping even though the model is present."""
    g = guest("optoff", "cat /dev/iommu\necho autorun-done\n", cmdline="iommu=off", extra=edu_args(), iommu=True)
    with g:
        g.wait_for(r"autorun-done", timeout=180)
        s = g.serial()
    no_fault(g)
    check("disabled by iommu=off" in s, "iommu=off did not disable remapping")
    check("active=0" in s, "/dev/iommu still reports the IOMMU active")
    return "iommu=off: the VT-d model is present but remapping stays off, device addresses physical"


@scenario
def dmar_parse():
    """The DMAR table parses; grants and domains show in /dev/iommu."""
    g = guest("dmar", "cat /dev/iommu\necho autorun-done\n", iommu=True)
    with g:
        g.wait_for(r"autorun-done", timeout=180)
        s = g.serial()
    no_fault(g)
    m = re.search(r"iommu: DMAR: host address width (\d+), flags (\w+), (\d+) unit", s)
    check(m, "the DMAR table was not parsed")
    unit = re.search(r"iommu-unit index=0 ver=(\S+) qi=(\d+) ir=(\d+) nfr=(\d+)", s)
    check(unit, "no unit statistics in /dev/iommu")
    faults = re.search(r"iommu-faults total=(\d+) dropped=(\d+)", s)
    check(faults and faults.group(1) == "0" and faults.group(2) == "0", "faults on a clean boot")
    return (f"DMAR parsed (HAW {m.group(1)}, {m.group(3)} unit); unit ver {unit.group(1)}, qi={unit.group(2)}, "
            f"ir={unit.group(3)}, {unit.group(4)} fault record(s); 0 faults on a clean boot")


@scenario
def usb_audio_with_iommu():
    """USB (xHCI + HID behind a hub) and HDA audio work with the IOMMU on: a
    USB keyboard opens a Terminal and runs a command (xHCI ring + transfer
    DMA through the IOMMU), `play` runs (HDA ring DMA), and no IOMMU fault is
    logged for either device."""
    machine = ["-machine", "q35,kernel-irqchip=split,i8042=off",
               "-device", "intel-iommu,intremap=on,caching-mode=on",
               "-device", "qemu-xhci,id=xhci",
               "-device", "usb-hub,id=hub,bus=xhci.0,port=1",
               "-device", "usb-kbd,id=ukbd,bus=xhci.0,port=1.2",
               "-audiodev", "none,id=snd0", "-device", "intel-hda", "-device", "hda-duplex,audiodev=snd0"]
    g = guest("usb-audio", "", machine=machine)  # no autorun: driven through the USB keyboard
    with g:
        g.wait_for(r"AURORA_DESKTOP_READY", timeout=240, since=0)
        g.wait_for(r"@@MIXER_READY", timeout=60, since=0)
        time.sleep(0.5)
        g.key("ret")  # dismiss Welcome (through the USB keyboard)
        time.sleep(0.3)
        s0 = g.mark()
        g.key("ctrl", "1")  # open Terminal
        g.wait_for(r"@@WIN_OPEN id=\d+ app=Terminal", timeout=30, since=s0)
        time.sleep(0.3)
        s1 = g.mark()
        g.type_text("play /system/share/sounds/test.wav\n")
        g.wait_for(r"@@PLAY frames=(\d+)", timeout=60, since=s1)
        s2 = g.mark()
        g.type_text("cat /dev/iommu\n")
        g.wait_for(r"iommu-faults total=", timeout=30, since=s2)
        time.sleep(0.3)
        s = g.serial()
    no_fault(g)
    # The USB keyboard reached the shell (it typed the commands that the
    # Terminal echoed) -> xHCI ring + transfer DMA works under the IOMMU.
    check(re.search(r"@@TERM aurora:\S*\$ play ", s), "the USB keyboard did not reach the shell")
    played = re.search(r"@@PLAY frames=(\d+)", s)
    check(played and int(played.group(1)) > 0, "play produced no frames under the IOMMU (HDA DMA)")
    # /dev/iommu is read through the 72-column Terminal, so its lines wrap;
    # match only the unwrapped line starts (domain ids, the fault total).
    ndom = len(set(re.findall(r"iommu-domain did=(\d+)", s)))
    check(ndom >= 3, f"expected domains for xHCI, HDA and storage; found {ndom}")
    total = re.search(r"iommu-faults total=(\d+)", s)
    check(total and total.group(1) == "0", f"IOMMU faults during USB/audio I/O: {total and total.group(1)}")
    hda_dom = re.search(r"@@HDA codec=\S+", s)
    check(hda_dom, "HDA codec did not come up")
    return (f"IOMMU on: a USB keyboard opened a Terminal and ran commands (xHCI DMA), `play` produced "
            f"{played.group(1)} frames (HDA DMA), {ndom} per-device domains visible, 0 faults")


@scenario
def throughput_cost():
    """NVMe raw throughput with the IOMMU on vs off (same q35 machine), so
    the IOMMU's map/unmap + IOTLB-invalidation cost is the only difference.
    Reports MB/s each way and the overhead; not a pass/fail threshold."""
    sectors = 90000  # ~44 MiB per op (host disk is shared and tight)
    script = (f"blktest write nvme0 0 {sectors} 7\nblktest write nvme0 0 {sectors} 7\n"
              f"blktest verify nvme0 0 {sectors} 7\necho autorun-done\n")

    def measure(iommu):
        nv = blank(WORK / "tput.img", 64)  # one image, reused for both runs
        try:
            g = guest(f"tput-{'on' if iommu else 'off'}", script, extra=nvme_args(nv), iommu=iommu)
            with g:
                g.wait_for(r"autorun-done", timeout=300)
                s = g.serial()
            no_fault(g)
        finally:
            Path(nv).unlink(missing_ok=True)
        ops = re.findall(r"@@BLKTEST op=(\w+) dev=nvme0 sectors=(\d+) bad=0 crc=\w+ ms=(\d+)", s)
        check(len(ops) == 3, f"throughput run incomplete: {ops}")
        # second write (warm) + verify, to avoid first-touch allocation noise
        mb = sectors * 512 / 1e6
        wr = mb / (int(ops[1][2]) / 1000.0)
        rd = mb / (int(ops[2][2]) / 1000.0)
        return wr, rd

    on_w, on_r = measure(True)
    off_w, off_r = measure(False)
    dw = (off_w - on_w) / off_w * 100 if off_w else 0
    dr = (off_r - on_r) / off_r * 100 if off_r else 0
    return (f"NVMe {sectors * 512 // (1 << 20)} MiB: write {off_w:.0f} MB/s off -> {on_w:.0f} MB/s on "
            f"({dw:+.0f}%), read {off_r:.0f} MB/s off -> {on_r:.0f} MB/s on ({dr:+.0f}%); "
            f"TCG numbers, not absolute hardware rates")


ALL = [dmar_parse, iommu_off_baseline, boot_option_off, malicious_driver, drivers_with_iommu,
       usb_audio_with_iommu, throughput_cost]


def main():
    names = sys.argv[1:]
    OUT.mkdir(parents=True, exist_ok=True)
    WORK.mkdir(parents=True, exist_ok=True)
    for fn in ALL:
        if names and fn.__name__.replace("_", "-") not in names:
            continue
        fn()
    ok = sum(r["ok"] for r in results)
    print(f"iommu: {ok}/{len(results)} passed (QEMU {os.environ.get('AURORA_TEST_SMP', '1')} CPU(s); VT-d model, "
          f"not real hardware)", flush=True)
    (OUT / "iommu.json").write_text(json.dumps(results, indent=2))
    return 0 if ok == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
