"""Boot images for the 0.8 hardware suite: the test build's kernel and
initramfs with an extra kernel command line and an optional `autorun`
script (a Limine module that init runs under sh). UEFI only (the pinned
OVMF). Never touches anything but files under build/."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import aurora_env as env  # noqa: E402
import fetch_deps  # noqa: E402
import mkfat  # noqa: E402

ROOT = env.ROOT


def limine_conf(cmdline="", autorun=False, kernel="boot():/boot/aurora/kernel.elf",
                initrd="boot():/boot/aurora/initramfs.img", timeout=0):
    lines = [f"timeout: {timeout}", "", "/Aurora OS", "    protocol: limine", f"    path: {kernel}"]
    if cmdline:
        lines.append(f"    cmdline: {cmdline}")
    lines += [f"    module_path: {initrd}", "    module_string: initramfs"]
    if autorun:
        lines += ["    module_path: boot():/boot/aurora/autorun.sh", "    module_string: autorun"]
    lines.append("    resolution: 1024x768x32")
    return ("\n".join(lines) + "\n").encode()


def build(out: Path, variant="test", cmdline="", autorun_script=None, bios=False, vdir=None):
    lim = fetch_deps.LIMINE_DIR
    vdir = Path(vdir) if vdir else env.BUILD / variant  # 1.0e: another build tree (upgrade_test.py)
    files = {
        "EFI/BOOT/BOOTX64.EFI": (lim / "BOOTX64.EFI").read_bytes(),
        "boot/limine/limine.conf": limine_conf(cmdline, autorun_script is not None),
        "boot/aurora/kernel.elf": (vdir / "kernel.elf").read_bytes(),
        "boot/aurora/initramfs.img": (vdir / "initramfs.img").read_bytes(),
    }
    if autorun_script is not None:
        files["boot/aurora/autorun.sh"] = autorun_script.encode()
    out = Path(out)
    out.parent.mkdir(parents=True, exist_ok=True)
    if bios:
        files["boot/limine/limine-bios.sys"] = (lim / "limine-bios.sys").read_bytes()
    mkfat.build_image(files, out)
    if bios:
        import subprocess
        import build as b  # tools/build.py
        tool = b.limine_tool()
        if not tool or subprocess.run([str(tool), "bios-install", str(out)], capture_output=True).returncode:
            raise RuntimeError("limine bios-install failed")
    return out
