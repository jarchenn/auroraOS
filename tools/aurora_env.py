"""Shared tool discovery and QEMU command construction for Aurora OS scripts.

Host architecture and guest architecture are kept explicit: the guest is always
x86-64 (qemu-system-x86_64, `pc` machine). The host may be x86-64 or arm64; on
arm64 hosts QEMU emulates the guest (TCG). KVM/WHPX acceleration is never
required.
"""
import functools
import os
import platform
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = Path(os.environ["AURORA_BUILD_DIR"]).resolve() if os.environ.get("AURORA_BUILD_DIR") else ROOT / "build"
# Where guest suites put logs, screenshots and JSON results, so that two
# runs (e.g. -smp 1 and -smp 4) can go side by side: AURORA_TEST_RESULTS
# (0.9; relative to the repository or absolute; QEMU runs in a temp dir).
# 1.4 called the same thing AURORA_RESULTS; that name is no longer read.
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


# 1.0d reproducible builds: the build directory must not reach any output.
# Every compile maps the source root to "." (debug info, __FILE__, macro
# expansion) and records "." as the compilation directory (D-1.0-2).
def _path_forms(p: Path):
    s = str(p)
    return [s] + ([s.replace("\\", "/")] if "\\" in s else [])


def external_build() -> bool:
    """True when AURORA_BUILD_DIR puts the build directory outside the
    source tree (1.0e); the ROOT mapping alone then misses its paths."""
    try:
        BUILD.relative_to(ROOT)
        return False
    except ValueError:
        return True


def repro_flags():
    # An external build directory is mapped to "./build", the name the
    # default build directory gets through the ROOT mapping, so a build
    # with AURORA_BUILD_DIR is byte-identical to one without it. clang
    # matches prefixes without regard to the separator on Windows and keeps
    # the remainder as given, so build-directory paths are passed to the
    # compiler with forward slashes (userland.target_flags, build_gui);
    # with backslashes the default build would record ".\build\..." and
    # this mapping "./build\...". The ROOT and BUILD prefixes do not
    # overlap, so the order of the options does not matter.
    flags = [f"-ffile-prefix-map={f}=." for f in _path_forms(ROOT)]
    if external_build():
        flags += [f"-ffile-prefix-map={f}=./build" for f in _path_forms(BUILD)]
    # 1.1 (D-1.1-2): clang's own headers (stddef.h & co.) are recorded in
    # the kernel's debug info; their directory depends on where the
    # compiler is installed, on the host and on Aurora alike. Last, so it
    # wins over the ROOT mapping when the compiler lives in the tree.
    res = resource_dir()
    if res:
        flags += [f"-ffile-prefix-map={f}=/clang-resource" for f in _path_forms(Path(res))]
    return flags + ["-fdebug-compilation-dir=."]


@functools.lru_cache(maxsize=None)
def resource_dir():
    """clang -print-resource-dir of the compiler in use, or None."""
    cc = clang()
    if not cc:
        return None
    try:
        r = subprocess.run([cc, "-print-resource-dir"], capture_output=True, text=True, timeout=30)
    except (OSError, subprocess.SubprocessError):
        return None
    out = r.stdout.strip()
    return out if r.returncode == 0 and out else None


def host_repro_flags(cc=None):
    """The path mappings of repro_flags() for host compilers (the 1.6 font
    subsetter, fuzz targets): -ffile-prefix-map is understood by GCC and
    clang alike, -fdebug-compilation-dir only by clang. clang targeting
    Windows also stamps COFF objects with the build time unless told not
    to (-mno-incremental-linker-compatible)."""
    flags = [f for f in repro_flags() if f.startswith("-ffile-prefix-map=")]
    if cc and IS_WINDOWS and "clang" in Path(cc).name.lower():
        flags.append("-mno-incremental-linker-compatible")
    return flags


def portable(text: str) -> str:
    """`text` with the source root (and an external build directory)
    replaced, for build stamps and digests that must not depend on where
    the tree is checked out or built."""
    if external_build():
        for f in _path_forms(BUILD):
            text = text.replace(f, "<ROOT>/build")
        # ... and the options that exist only because of that directory.
        text = text.replace("-ffile-prefix-map=<ROOT>/build=./build ", "")
    for f in _path_forms(ROOT):
        text = text.replace(f, "<ROOT>")
    return text


def source_date_epoch():
    """SOURCE_DATE_EPOCH (reproducible-builds.org) as an int, or None."""
    v = os.environ.get("SOURCE_DATE_EPOCH", "").strip()
    return int(v) if v.isdigit() else None


# 1.0d pinned toolchain (D-1.0-3). Every tool whose output reaches an image:
# the LLVM release that compiles, links and archives, and the Python and
# zlib that pack the initramfs (zlib.compress) and the FAT image. Limine and
# the third-party sources are pinned by digest in tools/fetch_deps.py.
# `tools/build.py release` refuses to run with other versions.
LLVM_PIN = "23.1.5"
# Where tools/toolchain.py host-llvm puts its clang/lld (1.1).
HOST_LLVM_BIN = ROOT / "build" / "host-llvm" / "bin"
PYTHON_PIN = "3.12.10"
ZLIB_PIN = "1.3.1"


@functools.lru_cache(maxsize=None)
def tool_version(path):
    """First x.y.z in `path --version`, or None."""
    try:
        r = subprocess.run([path, "--version"], capture_output=True, text=True, timeout=30)
    except (OSError, subprocess.SubprocessError):
        return None
    m = re.search(r"(\d+\.\d+\.\d+)", r.stdout + r.stderr)
    return m.group(1) if m else None


def _llvm(name, envvar=None):
    """An LLVM tool: $envvar if set; otherwise the first copy of the pinned
    version on PATH or in the standard install folders; otherwise the first
    copy found (tools/build.py release then refuses it)."""
    if envvar and os.environ.get(envvar):
        return _find([name], (), env=envvar)
    cands = []
    # 1.1 (D-1.1-2): the host build of the pinned LLVM source
    # (tools/toolchain.py host-llvm) comes first; AURORA_LLVM_DIR overrides.
    pref = [Path(os.environ["AURORA_LLVM_DIR"])] if os.environ.get("AURORA_LLVM_DIR") else []
    pref.append(HOST_LLVM_BIN)
    for c in [str(d / (name + EXE)) for d in pref] + [shutil.which(name)] + [str(Path(d) / (name + EXE)) for d in _WIN_LLVM]:
        if c and Path(c).exists() and c not in cands:
            cands.append(c)
    for c in cands:
        if tool_version(c) == LLVM_PIN:
            return c
    return cands[0] if cands else None


def clang():
    return _llvm("clang", "AURORA_CC")


def lld():
    return _llvm("ld.lld", "AURORA_LD")


def clangxx():
    """1.6: clang++ for the HarfBuzz port (same LLVM as clang)."""
    cc = clang()
    if not cc:
        return None
    cand = Path(cc).with_name("clang++" + EXE)
    return str(cand) if cand.exists() else _find(["clang++"], _WIN_LLVM, env="AURORA_CXX")


def libcxx_include():
    """1.6: libc++ headers (used header-only by the HarfBuzz port; Aurora
    supplies its own __config_site). Searched next to the host and target
    compilers, then in the usual Linux locations."""
    if os.environ.get("AURORA_LIBCXX"):
        return os.environ["AURORA_LIBCXX"]
    dirs = []
    for c in (host_cc(), clang()):
        if c:
            dirs.append(Path(c).resolve().parent.parent / "include" / "c++" / "v1")
    dirs += [Path("/usr/include/c++/v1"), Path("/usr/local/include/c++/v1")]
    dirs += sorted(Path("/usr/lib").glob("llvm-*/include/c++/v1"), reverse=True)
    for d in dirs:
        if (d / "type_traits").exists():
            return str(d)
    return None


def llvm_tool(name):
    """llvm-ar and friends (user-space archives, 0.6)."""
    return require(name, _llvm(name))


def toolchain_id() -> str:
    """Identity of the compiler, for build stamps: a different compiler
    rebuilds everything."""
    cc = clang()
    return f"{cc} {tool_version(cc) if cc else None}"


def toolchain_mismatches():
    """[(tool, found, pinned)] for every pinned tool that differs."""
    import zlib
    out = []
    for name, path in (("clang", clang()), ("ld.lld", lld()), ("llvm-ar", _llvm("llvm-ar"))):
        v = tool_version(path) if path else None
        if v != LLVM_PIN:
            out.append((name, f"{v} ({path})", LLVM_PIN))
    if platform.python_version() != PYTHON_PIN:
        out.append(("python", platform.python_version(), PYTHON_PIN))
    if zlib.ZLIB_RUNTIME_VERSION != ZLIB_PIN:
        out.append(("zlib", zlib.ZLIB_RUNTIME_VERSION, ZLIB_PIN))
    return out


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
