"""Shared tool discovery and QEMU command construction for Aurora OS scripts.

Host architecture and guest architecture are kept explicit: the guest is always
x86-64 (qemu-system-x86_64, `pc` machine). The host may be x86-64 or arm64; on
arm64 hosts QEMU emulates the guest (TCG). KVM/WHPX acceleration is never
required.
"""
import os
import platform
import shutil
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
# Where guest suites put logs, screenshots and JSON results. Two runs at
# different -smp counts can go side by side with AURORA_TEST_RESULTS set
# (relative to the repository; always absolute, QEMU runs in a temp dir).
RESULTS = (ROOT / os.environ["AURORA_TEST_RESULTS"]).resolve() if os.environ.get("AURORA_TEST_RESULTS") else BUILD / "test-results"
IS_WINDOWS = os.name == "nt"
EXE = ".exe" if IS_WINDOWS else ""

GUEST_ARCH = "x86_64"
HOST_ARCH = platform.machine().lower()

_WIN_LLVM = [Path(r"C:\Program Files\LLVM\bin")]
_WIN_QEMU = [Path(r"C:\Program Files\qemu")]


def _find(names, extra_dirs=(), env=None):
    if env and os.environ.get(env):
        p = Path(os.environ[env])
        if p.exists():
            return str(p)
        found = shutil.which(os.environ[env])
        if found:
            return found
    for n in names:
        found = shutil.which(n)
        if found:
            return found
        for d in extra_dirs:
            cand = Path(d) / (n + EXE)
            if cand.exists():
                return str(cand)
    return None


def require(tool, path):
    if not path:
        hints = {
            "clang": "install LLVM/Clang >= 15 (Windows: winget install LLVM.LLVM; Debian/Ubuntu: apt install clang lld)",
            "ld.lld": "install LLD (part of LLVM; Debian/Ubuntu: apt install lld)",
            "qemu-system-x86_64": "install QEMU (Windows: winget install SoftwareFreedomConservancy.QEMU; Debian/Ubuntu: apt install qemu-system-x86)",
            "ovmf": "install OVMF/edk2 firmware (Debian/Ubuntu: apt install ovmf) or set AURORA_OVMF_CODE/AURORA_OVMF_VARS",
            "host-cc": "install a host C compiler with a C library (Windows: winget install MartinStorsjo.LLVM-MinGW.UCRT; Linux: clang or gcc)",
        }
        sys.exit(f"error: required tool '{tool}' not found. Hint: {hints.get(tool, '')}")
    return path


def clang():
    return _find(["clang"], _WIN_LLVM, env="AURORA_CC")


def lld():
    return _find(["ld.lld"], _WIN_LLVM, env="AURORA_LD")


def llvm_tool(name):
    """llvm-ar and friends (user-space archives, 0.6)."""
    return require(name, _find([name], _WIN_LLVM))


def host_cc():
    if IS_WINDOWS:
        return _find(["x86_64-w64-mingw32-clang", "gcc"], env="AURORA_HOST_CC")
    return _find(["clang", "cc", "gcc"], env="AURORA_HOST_CC")


def qemu():
    return _find(["qemu-system-x86_64"], _WIN_QEMU, env="AURORA_QEMU")


def ovmf():
    """Return (code_fd, vars_template_fd) or (None, None)."""
    code = os.environ.get("AURORA_OVMF_CODE")
    vars_ = os.environ.get("AURORA_OVMF_VARS")
    if code and vars_:
        return code, vars_
    # 0.8c: the pinned, hash-verified build from tools/fetch_deps.py comes
    # first; AURORA_OVMF=qemu selects the firmware bundled with QEMU.
    candidates = []
    if os.environ.get("AURORA_OVMF") != "qemu":
        pinned = ROOT / "third_party" / "ovmf-edk2-stable202605-r1" / "x64"
        if (pinned.parent / ".verified").exists():
            candidates.append((pinned / "code.fd", pinned / "vars.fd"))
    qemu_bin = qemu()
    if qemu_bin:
        qdir = Path(qemu_bin).resolve().parent
        candidates += [
            (qdir / "share" / "edk2-x86_64-code.fd", qdir / "share" / "edk2-i386-vars.fd"),
            (qdir.parent / "share" / "qemu" / "edk2-x86_64-code.fd", qdir.parent / "share" / "qemu" / "edk2-i386-vars.fd"),
        ]
    candidates += [
        (Path("/usr/share/OVMF/OVMF_CODE_4M.fd"), Path("/usr/share/OVMF/OVMF_VARS_4M.fd")),
        (Path("/usr/share/OVMF/OVMF_CODE.fd"), Path("/usr/share/OVMF/OVMF_VARS.fd")),
        (Path("/usr/share/edk2/x64/OVMF_CODE.4m.fd"), Path("/usr/share/edk2/x64/OVMF_VARS.4m.fd")),
        (Path("/usr/share/qemu/edk2-x86_64-code.fd"), Path("/usr/share/qemu/edk2-i386-vars.fd")),
        (Path("/opt/homebrew/share/qemu/edk2-x86_64-code.fd"), Path("/opt/homebrew/share/qemu/edk2-i386-vars.fd")),
        (Path("/usr/local/share/qemu/edk2-x86_64-code.fd"), Path("/usr/local/share/qemu/edk2-i386-vars.fd")),
    ]
    for c, v in candidates:
        if c.exists() and v.exists():
            return str(c), str(v)
    return None, None


def iommu_enabled() -> bool:
    """2.0a: AURORA_TEST_IOMMU=1 runs a suite on q35 with QEMU's Intel VT-d
    model (DMA remapping, interrupt remapping, caching mode). Unset: the
    reference `pc` machine, which has no IOMMU (and no DMAR table)."""
    return os.environ.get("AURORA_TEST_IOMMU", "0") not in ("", "0")


def machine_args() -> list:
    if iommu_enabled():
        # kernel-irqchip=split is what VT-d interrupt remapping needs under
        # KVM; under TCG the interrupt controllers are emulated either way.
        # The IOMMU is created before the PCI devices it translates.
        return ["-machine", "q35,kernel-irqchip=split",
                "-device", os.environ.get("AURORA_TEST_IOMMU_DEV", "intel-iommu,intremap=on,caching-mode=on")]
    return ["-machine", "pc"]


def qemu_command(image, vars_copy, memory="256M", firmware="uefi", serial=None,
                 qmp=None, display=None, extra=None, no_reboot=True, gdb=False,
                 data_disk=None, network=None, smp=1):
    """Build the reference QEMU command line as a list of arguments."""
    # TCG's default translation-block cache is 1 GiB per instance, which the
    # CI host cannot back when several QEMUs run at once (AURORA_TCG_TB_MB
    # overrides; the cache size does not affect behaviour).
    tb_mb = os.environ.get("AURORA_TCG_TB_MB", "256")
    cmd = [require("qemu-system-x86_64", qemu())] + machine_args() + [
           "-accel", f"tcg,tb-size={tb_mb}",
           # 0.9: SMEP/SMAP/UMIP and RDRAND/RDSEED (all emulated by TCG).
           "-cpu", "qemu64,+nx,+smep,+smap,+umip,+rdrand,+rdseed",
           "-smp", str(smp),
           "-m", memory,
           "-vga", "std",
           "-device", "virtio-rng-pci"]  # 0.9f: host entropy for the CSPRNG
    if image:
        cmd += ["-drive", f"file={image},format=raw,if=ide,index=0,media=disk"]
    if data_disk:
        # Persistent /home: a raw image on a legacy-capable virtio-blk device.
        cmd += ["-drive", f"file={data_disk},format=raw,if=none,id=data,cache=writeback",
                "-device", "virtio-blk-pci,drive=data"]
    if network:
        # User-mode networking (slirp): guest 10.0.2.15, gateway/host 10.0.2.2,
        # DNS 10.0.2.3. `network` may carry extra netdev options.
        opts = "" if network is True else "," + network
        # 0.8g: AURORA_TEST_NIC=e1000e runs a suite on the Intel 82574L model.
        nic = os.environ.get("AURORA_TEST_NIC", "virtio-net-pci")
        cmd += ["-netdev", f"user,id=n0{opts}", "-device", f"{nic},netdev=n0"]
    else:
        cmd += ["-nic", "none"]
    if firmware == "uefi":
        code, _ = ovmf()
        require("ovmf", code)
        cmd += ["-drive", f"if=pflash,format=raw,unit=0,readonly=on,file={code}",
                "-drive", f"if=pflash,format=raw,unit=1,file={vars_copy}"]
    if serial:
        cmd += ["-serial", serial]
    if qmp:
        cmd += ["-qmp", qmp]
    if display:
        cmd += ["-display", display]
    if no_reboot:
        cmd += ["-no-reboot"]
    if gdb:
        cmd += ["-s", "-S"]
    if extra:
        cmd += list(extra)
    return cmd
