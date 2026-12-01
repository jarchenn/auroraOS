#!/usr/bin/env python3
"""A virtual PC for trying the installer (docs/user-guide.md, 1.0f).

  python tools/vm.py live    boot the Aurora image from an emulated USB stick,
                             with an empty 1 GiB NVMe disk to install onto
  python tools/vm.py disk    boot the NVMe disk alone (the installed system)
  python tools/vm.py reset   delete the virtual disk (start again)

Options: --image PATH (default build/aurora.img, the release image; the
stick is a copy-on-write view, the image is never modified), --disk PATH
(default build/vm/nvme.img), --memory 512M, --smp N.

The machine is the one the tests use: QEMU `pc`, UEFI firmware (the pinned
OVMF from tools/fetch_deps.py), USB keyboard and mouse on an xHCI
controller, an NVMe disk, a virtio network card with user-mode NAT. The
firmware's settings live in build/vm/vars.fd. Only image files under
build/ are written, never a real disk."""
import argparse
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import aurora_env as env  # noqa: E402

VM = env.BUILD / "vm"
DISK_MIB = 1024


def devices(mode, image, disk):
    """USB keyboard and mouse, the NVMe disk and, for `live`, the USB stick
    (also used by tools/guide_test.py, which follows the user guide)."""
    extra = ["-device", "qemu-xhci,id=xhci", "-device", "usb-kbd,bus=xhci.0", "-device", "usb-mouse,bus=xhci.0",
             "-drive", f"file={disk},format=raw,if=none,id=nvme0",
             "-device", "nvme,drive=nvme0,serial=AURORAVM01" + (",bootindex=0" if mode == "disk" else "")]
    if mode == "live":
        extra += ["-drive", f"file={image},format=raw,if=none,id=stick,snapshot=on",
                  "-device", "usb-storage,bus=xhci.0,drive=stick,bootindex=0"]
    return extra


def machine(mode, image, disk, memory="512M", smp=1):
    """The QEMU command line for `live` or `disk`."""
    code, tmpl = env.ovmf()
    env.require("ovmf", code)
    vars_fd = VM / "vars.fd"
    vars_fd.parent.mkdir(parents=True, exist_ok=True)
    if not vars_fd.exists():
        shutil.copyfile(tmpl, vars_fd)
    return env.qemu_command(None, vars_fd, memory=memory, firmware="uefi", serial="stdio", no_reboot=False,
                            network=True, smp=smp, extra=devices(mode, image, disk))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("mode", choices=["live", "disk", "reset"])
    ap.add_argument("--image", default=str(env.BUILD / "aurora.img"))
    ap.add_argument("--disk", default=str(VM / "nvme.img"))
    ap.add_argument("--memory", default="512M")
    ap.add_argument("--smp", type=int, default=1)
    a = ap.parse_args()
    disk = Path(a.disk)
    if a.mode == "reset":
        for p in (disk, VM / "vars.fd"):
            if p.exists():
                p.unlink()
                print(f"deleted {p}")
        return 0
    if a.mode == "live" and not Path(a.image).exists():
        sys.exit(f"vm: {a.image} not found; build it first (make, or python tools/build.py build)")
    if not disk.exists():
        if a.mode == "disk":
            sys.exit(f"vm: {disk} does not exist; run `python tools/vm.py live` and install first")
        disk.parent.mkdir(parents=True, exist_ok=True)
        with open(disk, "wb") as f:
            f.truncate(DISK_MIB << 20)
        print(f"vm: created an empty {DISK_MIB} MiB virtual NVMe disk at {disk}")
    cmd = machine(a.mode, Path(a.image), disk, a.memory, a.smp)
    print("+ " + " ".join(f'"{c}"' if " " in c else c for c in cmd))
    return subprocess.call(cmd)


if __name__ == "__main__":
    sys.exit(main())
