# Dependencies

Aurora's kernel, drivers, memory management, event system, filesystems,
compositor, desktop and applications are all original code in this
repository. Everything below is infrastructure (bootloader, font, toolchain,
emulator) as permitted by the project brief.

## Shipped in the boot image

| Component | Version | Source | Integrity | License | Used for |
|---|---|---|---|---|---|
| Limine bootloader (binary release) | **12.9.3** (released 2026-10-06) | https://github.com/limine-bootloader/limine/releases/download/v12.9.3/limine-binary.zip | SHA-256 `1bdbbcda650c5dba9b1eca5833d598137bf11bd6289bc89b6bcc4f8f112fa676` (checked by `tools/fetch_deps.py`) | BSD-2-Clause (`third_party/limine-12.9.3/LICENSE`, copied into `make dist` as `image/LIMINE-LICENSE.txt`) | `BOOTX64.EFI` (UEFI), `limine-bios.sys` + `limine bios-install` (BIOS) |
| Limine protocol header `limine.h` | limine-protocol commit `3a0526b700e356f0eac1b71a77697b3fd1c707a3` (2026-09-26, last protocol commit before 12.9.3) | https://github.com/limine-bootloader/limine-protocol | SHA-256 `0aadf2633c85d8cb145344c968add158aeb1deb68af567d55ba8431c492b6d4c` (vendored at `kernel/include/limine.h`) | 0BSD | Request/response structures, base revision 6 |
| Spleen bitmap font | **2.2.0** | https://github.com/fcambus/spleen (tag `2.2.0`): `spleen-8x16.bdf`, `spleen-12x24.bdf` | SHA-256 8x16 `4a3d97ee61a8c86a7525d8c723cb8a14081f395cd2feb4227ba5e3baf0629bae`, 12x24 `181989f2c5f47b34c2474cd424b387b0002aa77fc970e59ee31e16733af24687` | BSD-2-Clause (`assets/licenses/spleen-LICENSE.txt`) | Kernel console text; since 0.7 the desktop's fallback when a TrueType font cannot be loaded. Converted to C at build time by `tools/gen_assets.py` |

The Limine host utility (`limine bios-install`) is **compiled from the
`limine.c` source shipped in the verified release** with the host C
compiler; the prebuilt `limine.exe` in the archive is not executed.

## Toolchain and emulator (not shipped)

Versions actually used to build and test this release on the development
machine (Windows 11 x86-64 host):

| Tool | Version | Source | License |
|---|---|---|---|
| LLVM clang / ld.lld | 23.1.5 | winget `LLVM.LLVM` | Apache-2.0 with LLVM exception |
| llvm-mingw (host tests, Limine utility) | 20261020 (clang 23.1.4, UCRT) | winget `MartinStorsjo.LLVM-MinGW.UCRT` | Apache-2.0 / mingw-w64 licenses |
| QEMU | 11.1.0 | winget `SoftwareFreedomConservancy.QEMU` | GPL-2.0 |
| edk2 / OVMF firmware | until 0.7: bundled with QEMU 11.1.0 (`share/edk2-x86_64-code.fd`); since 0.8 the pinned build below | QEMU distribution | BSD-2-Clause-Patent |
| SeaBIOS | bundled with QEMU 11.1.0 | QEMU distribution | LGPL-3.0 |
| Python | 3.12.10 | winget `Python.Python.3.12` | PSF |
| GNU make | ezwinports build | winget `ezwinports.make` | GPL-3.0 |

The Linux reference environment (`Dockerfile`, Ubuntu 24.04 packages
`clang lld make python3 qemu-system-x86 ovmf gcc`) is provided but was not
executed during this release; see `STATUS.md`.

## Since 0.1

Releases 0.2–0.4 add no third-party code to the image. The VirtIO, PCI,
ACPI, network-protocol, filesystem and user-runtime code is original. The
user programs in `/system/bin` are built from `user/` with the same clang/lld
toolchain. Tests use QEMU's `virtio-blk-pci` and `virtio-net-pci` devices and
user-mode networking (slirp), all part of the QEMU build listed above. The
host-side test servers in `tools/network_test.py` use only the Python
standard library.

## 1.7: test-only Python packages (not shipped)

`tools/storage2_test.py` uses pyfatfs as an independent FAT32
implementation ("another OS"). `tools/fetch_deps.py` downloads these
wheels, checks the SHA-256 PyPI publishes for each, and unpacks them into
`third_party/pywheels-1.7/`; the test puts that directory on `sys.path`.
Nothing is installed; none of it goes into an image.

| Package | Version | SHA-256 of the wheel | License |
|---|---|---|---|
| pyfatfs | 1.1.0 | `7401fd39d9e92f531b2abea5b5d1d2c19d5461f4ba9ce8819b1ba35aea73c65d` | MIT |
| fs (PyFilesystem2) | 2.4.16 | `660064febbccda264ae0b6bace80a8d1be9e089e0a5eb2427b7d517f9a91545c` | MIT |
| appdirs | 1.4.4 | `a841dacd6b99318a741b166adb07e19ee71a274450e68237b4650ca1055ab128` | MIT |
| six | 1.17.0 | `4721f391ed90541fddacab5acf947aa0d3dc7d27b2e1e8eda2be8970586c3274` | MIT |
| setuptools (for `pkg_resources`, used by fs) | 75.8.0 | `e3982f444617239225d675215d51f6ba05f845d4eec313da4418fdbb56fb27e3` | MIT |

The 1.7 kernel code (AES, XTS, BLAKE2b, Argon2id, FAT32, exFAT, ext2) is
original; no third-party code was added to the image.

## Since 0.6: user-space libraries and ports

These are compiled into the user programs in `/system/bin` (not into the
kernel). Their license texts are installed in the image under
`/system/licenses/`.

| Component | Version | Source | Integrity | License | Used for |
|---|---|---|---|---|---|
| newlib (libc + libm) | **4.6.0.20260123** | https://sourceware.org/pub/newlib/newlib-4.6.0.20260123.tar.gz | SHA-512 `ffa16d6465c0b429264c46395fa760fbcf072d3ff86e87330ba1f483efcfe66393ef83b03932759444a0ebeaef94d3ca58a59e91ab7b97b2a6ac6be2e7589657` (as published in sourceware's `sha512.sum`; checked by `tools/fetch_deps.py`) | BSD-style, per file (`COPYING.NEWLIB`, installed as `/system/licenses/newlib-COPYING.NEWLIB`) | the C library of every user program: stdio, stdlib, string, time, regex, glob, getopt, libm |
| Lua | **5.4.9** | https://www.lua.org/ftp/lua-5.4.9.tar.gz | SHA-256 `2335b6c582a52654f94612bf10d2f4672805d05329aa6568b1d8cd9e5c6fb8e6` (as listed on lua.org/ftp) | MIT (`/system/licenses/lua-LICENSE.txt`) | `/system/bin/lua`, the 0.6 "ported interpreter" |
| Lua test suite | **5.4.9** | https://www.lua.org/tests/lua-5.4.9-tests.tar.gz | SHA-256 `7d971845f545ffc09fbb3128a86b2c6524161c70d0fdf0154a16e8c00c343fca` (as listed on lua.org/tests) | MIT | `/system/share/lua-tests`, run by `make posix` |

The archives are only unpacked (symbolic links and paths outside the
archive's top directory are rejected). Their build systems are not run:
`tools/userland.py` compiles newlib from the file lists in its
`Makefile.inc` fragments and Lua from `src/*.c` (without `luac.c`). The
deviations from upstream are build-time edits of installed newlib headers,
listed in `HEADER_PATCHES` / `HEADER_REPLACEMENTS` in `tools/userland.py`;
no newlib or Lua source file is modified.

Aurora's own code linked into user programs: the libc OS layer
(`user/libc/src`), the shell and utilities (`user/bin`), and
`kernel/lib/crc32.c`.

## Since 0.7: fonts and the TrueType rasterizer

Linked into (stb_truetype) or read by (DejaVu) the desktop programs; license
texts are installed under `/system/licenses/`. Neither project publishes a
digest next to its download, so each is pinned to the SHA-256 of the file
downloaded and inspected on 2026-11-06 (`tools/fetch_deps.py` refuses any
other content).

| Component | Version | Source | Integrity | License | Used for |
|---|---|---|---|---|---|
| stb_truetype.h | **1.26**, commit `6e9f34d5429cf16790ec43c9bac3f1ee4ad1f760` (last commit touching the file) | https://raw.githubusercontent.com/nothings/stb/6e9f34d5429cf16790ec43c9bac3f1ee4ad1f760/stb_truetype.h | SHA-256 `ecd30b05e0dd4fea3a13c26810dd9e1992dc379049482c393d5a19e6b5090aab` | Public domain (Unlicense), MIT alternative (`/system/licenses/stb_truetype-LICENSE.txt`) | TrueType glyph rasterization in `user/gui/common/text.c` |
| DejaVu fonts | **2.37** | https://github.com/dejavu-fonts/dejavu-fonts/releases/download/version_2_37/dejavu-fonts-ttf-2.37.tar.bz2 | SHA-256 `fa9ca4d13871dd122f61258a80d01751d603b4d3ee14095d65453b4e846e17d7` | Bitstream Vera / DejaVu changes public domain (`/system/licenses/dejavu-LICENSE.txt`) | `DejaVuSans.ttf`, `DejaVuSans-Bold.ttf`, `DejaVuSansMono.ttf` in `/system/fonts` |

The keymaps (`initramfs/system/keymaps`) and the desktop code are original.

## Since 0.8: firmware for the test suites, the installer's loader

| Component | Version | Source | Integrity | License | Used for |
|---|---|---|---|---|---|
| OVMF (edk2 UEFI firmware for QEMU), prebuilt | **edk2-stable202605-r1** | https://github.com/rust-osdev/ovmf-prebuilt/releases/download/edk2-stable202605-r1/edk2-stable202605-r1-bin.tar.xz | SHA-256 `8ae4d2d73161cc2335f5675d3b8b6edfa0642301679764a246940488ea3ce20d` (the digest GitHub publishes for the release asset; checked by `tools/fetch_deps.py`) | BSD-2-Clause-Patent (edk2) | `x64/code.fd` + `x64/vars.fd`: every UEFI boot in the QEMU suites (not shipped in the image). `AURORA_OVMF=qemu` falls back to QEMU's bundled edk2 |
| Limine `BOOTX64.EFI` | 12.9.3 (the release above) | as above | as above | BSD-2-Clause (`/system/licenses/limine-LICENSE.txt`) | copied into the initramfs as `/system/boot/BOOTX64.EFI`; the installer writes it to the new ESP |

The 0.8 drivers (PCI MSI/MSI-X, AHCI, NVMe, GPT, FAT32, xHCI, USB HID and
mass storage, e1000e, HDA, HPET), the mixer, the WAV player and the
installer are original code. The test sound in `/system/share/sounds` is
generated by `tools/sounds.py`.

## Since 1.6: text shaping, CJK, images

Pinned and verified by `tools/fetch_deps.py`; licence texts are installed
under `/system/licenses/`.

| Component | Version | Source | Integrity | License | Used for |
|---|---|---|---|---|---|
| HarfBuzz | **15.0.0** (released 2026-10-22) | https://github.com/harfbuzz/harfbuzz/releases/download/15.0.0/harfbuzz-15.0.0.tar.xz | SHA-256 `968536e9abd782f07f7954044c0c4020199fcdd39b41d221ec42d2a3be4a44df` (the digest GitHub publishes for the asset; only `src/` and the licence are unpacked) | "Old MIT" (`/system/licenses/harfbuzz-COPYING.txt`) | text shaping in every desktop program (`harfbuzz.cc`, `HB_TINY`); its subsetter, built for the host, subsets the CJK font at build time |
| stb_image.h | **2.30**, commit `013ac3beddff3dbffafd5177e7972067cd2b5083` (last commit touching the file) | https://raw.githubusercontent.com/nothings/stb/013ac3beddff3dbffafd5177e7972067cd2b5083/stb_image.h | SHA-256 `594c2fe35d49488b4382dbfaec8f98366defca819d916ac95becf3e75f4200b3`; git blob `9eedabedc45b3e6fd88fae6f14a160b4d53272ec` matches GitHub's tree | Public domain (Unlicense), MIT alternative (`/system/licenses/stb_image-LICENSE.txt`) | PNG and JPEG decoding (`user/gui/common/image.c`) |
| Noto Sans CJK JP Regular (region-subset OTF) | **2.004**, noto-cjk commit `165c01b46ea533872e002e0785ff17e44f6d97d8` | https://raw.githubusercontent.com/notofonts/noto-cjk/165c01b46ea533872e002e0785ff17e44f6d97d8/Sans/SubsetOTF/JP/NotoSansJP-Regular.otf | SHA-256 `dff723ba59d57d136764a04b9b2d03205544f7cd785a711442d6d2d085ac5073`; git blob `4af556abb9cc42e585aab777b01857246a110746` matches GitHub's tree | SIL Open Font License 1.1 (`/system/licenses/noto-cjk-OFL.txt`, from `LICENSE` at the same commit, SHA-256 `6a73f9541c2de74158c0e7cf6b0a58ef774f5a780bf191f2d7ec9cc53efe2bf2`) | subset at build time to kana, punctuation, full/half-width forms and JIS X 0208 (7,324 glyphs) and shipped as `/system/fonts/NotoSansCJKjp-Aurora.otf` (a modified version, which the OFL permits; its LICENSE declares no Reserved Font Name) |
| Unicode Character Database 17.0.0: `DerivedBidiClass.txt`, `BidiBrackets.txt`, `BidiMirroring.txt`, `BidiCharacterTest.txt` | **17.0.0** | https://www.unicode.org/Public/17.0.0/ucd/ | SHA-256 `4867b4b7…80b3a4`, `dadbaf38…179428`, `a2f16fb8…3741ce`, `a3e6e905…255488` (full digests in `tools/fetch_deps.py`; unicode.org publishes none) | Unicode License v3 | tables generated into the bidi code (`tools/gen_unicode.py`); the conformance test runs on the host only |

Build-time only: the libc++ headers of the host's LLVM installation are
used header-only to compile HarfBuzz (no libc++ library is linked; Aurora
supplies `user/gui/shape/cxx/__config_site`); Apache-2.0 with LLVM
exception. The input-method dictionary (`initramfs/system/share/ime/
kana.dict`), the sample images and texts (`tools/mediagen.py`, including
its JPEG and PNG writers) and the font validation are original.
## Since 0.9: TLS and the CA bundle

Added by release 0.9 (hardening). Both are pinned and hash-verified by
`tools/fetch_deps.py`, which refuses any other content, and their license
texts are installed under `/system/licenses/`.

| Component | Version | Source | Integrity | License | Used for |
|---|---|---|---|---|---|
| BearSSL | **0.6** (released 2018-08-14) | https://bearssl.org/bearssl-0.6.tar.gz | SHA-256 `6705bba1714961b41a728dfc5debbe348d2966c117649392f8c8139efc83ff14` (bearssl.org publishes no digest; pinned to the file downloaded and inspected on 2026-11-07) | MIT (`/system/licenses/bearssl-LICENSE.txt`) | TLS 1.2 in the user-space HTTPS client (`user/bin/https.c`); compiled from `src/*.c` by `tools/userland.py`, its own makefiles never run |
| CA bundle (Mozilla roots, curl distribution) | **2025-09-09** snapshot | https://curl.se/ca/cacert-2025-09-09.pem | SHA-256 `f290e6acaf904a4121424ca3ebdd70652780707e28e8af999221786b86bb1975` | MPL-2.0 (the bundle) | `/system/etc/cacert.pem`, the trust store for HTTPS. Update path: fetch a newer dated `cacert-YYYY-MM-DD.pem`, repin its digest, rebuild (or replace the file in a running image) |

The BearSSL archive is only unpacked (links and out-of-tree paths rejected);
Aurora compiles it from `src/` against newlib. The CA bundle is a data file,
not executed. Any Python that reads these downloaded files runs with `-I`.
## Since 1.4: the AML interpreter (compiled into the kernel)

| Component | Version | Source | Integrity | License | Used for |
|---|---|---|---|---|---|
| uACPI | **6.1.1** (tag `6.1.1` = commit `fd92d3f3bdd614afda47d08ff5fc373c6d1e4c27`, released 2026-10-02) | https://codeload.github.com/uACPI/uACPI/tar.gz/fd92d3f3bdd614afda47d08ff5fc373c6d1e4c27 | SHA-256 `6fc2f95db32d6a188d9fed9b12450fdc574e66b709d94eafc7bded54aa81a163` (uACPI publishes no digest; this is the archive downloaded twice, byte-identical, and inspected on 2026-11-07; checked by `tools/fetch_deps.py`) | MIT (`/system/licenses/uacpi-LICENSE.txt`) | the kernel's ACPI namespace: sleep states, `_PRT`, batteries, lid, backlight, GPEs, Notify (`kernel/drivers/acpi_os.c`, `acpi_aml.c`). Aurora's local fixes (`tools/patches/uacpi-6.1.1.py`, D-1.4-9) are applied after the digest check. `source/` and `include/` are compiled; the archive's tests, build files and CI scripts are never run |

The host fuzzers (`tools/fuzz_power.py`) link the same uACPI sources with
LLVM's libFuzzer from the LLVM installation listed above. The test SSDT
(`tools/ssdt_power.py`) is assembled by original code; QEMU's
`pc-testdev` device, used as its hardware, is part of QEMU 11.1.0.
`tools/fuzz/corpus/aml/qemu-pc-dsdt.aml` is the AML body of the DSDT that
QEMU 11.1.0 generates for its `pc` machine (S3 enabled), captured from
guest memory with QMP `pmemsave` as a fuzzer seed.
## Since 1.5: SSH client, and the test SSH server

| Component | Version | Source | Integrity | License | Used for |
|---|---|---|---|---|---|
| Dropbear SSH (with its bundled libtomcrypt and libtommath) | **2026.94** | https://matt.ucc.asn.au/dropbear/releases/dropbear-2026.94.tar.bz2 | SHA-256 `e098034a843699200c8c977a991fff73159735bf795d5f72ef672c41a6b1ae81` (as listed in the release directory's SHA256SUM; checked by `tools/fetch_deps.py`) | MIT-style (Dropbear), public domain / Unlicense (libtomcrypt, libtommath); `/system/licenses/dropbear-LICENSE.txt` | `/system/bin/dbclient`, `dropbearkey`, `dbselftest`, built by `tools/dropbear_port.py` without running configure (D-1.5-10) |
| paramiko and its dependencies (bcrypt 5.0.0, cryptography 50.0.2, PyNaCl 1.6.2, cffi 2.1.1, pycparser 3.12) | **3.5.1** | PyPI wheels for CPython 3.12 / win_amd64 | SHA-256 per wheel in `tools/ssh_test_requirements.txt` (`pip --require-hashes`; checked against PyPI's JSON API on 2026-11-08) | LGPL-2.1 (paramiko), Apache-2.0/BSD (the others) | the host-side SSH server of `tools/network2_test.py` (in `build/ssh-venv`, not shipped) |

The 1.5 network stack (IPv6, TCP, reassembly, packet filter), the BSD
socket layer in the libc and the network programs are original code.

## Since 2.1: Bluetooth adapter firmware

| Component | Version | Source | Integrity | License | Used for |
|---|---|---|---|---|---|
| MediaTek MT7921 Bluetooth firmware (linux-firmware) | `mediatek/BT_RAM_CODE_MT7961_1_2_hdr.bin` (533,870 bytes, WHENCE version 20260224111243) and `mediatek/BT_RAM_CODE_MT7961_1a_2_hdr.bin` (494,705 bytes), linux-firmware commit **a2dcb924f0897368b0b4f305cbf9808cdda90ce0** (tag 20261019) | https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/mediatek/BT_RAM_CODE_MT7961_1_2_hdr.bin?id=a2dcb924f0897368b0b4f305cbf9808cdda90ce0 (and `..._1a_2_hdr.bin`, `LICENSES/LICENCE.mediatek`) | SHA-256 `7a440a0f7404c73a2f03d8cc0475ac9f7fdc931b494dce37705e7d578153dbae` (1_2), `671d18fd594a73bc4747c1922b17271878c8bb26fa8fd122238e797d52e337e9` (1a_2), licence `a90d3f66704d85889945fec5525ea77622549da83aced1aac99828383f8f1805`; downloaded and inspected on 2026-11-08, checked with the size by `tools/fetch_deps.py` | LICENCE.mediatek: redistributable for use with devices containing MediaTek chipsets (`/system/licenses/linux-firmware-LICENCE.mediatek`) | `/system/firmware/mediatek/`: downloaded by btd into the RZ608 (USB 0e8d:0608) adapter (D-2.1-3). The CI simulator compares every downloaded section with the same file |

The Bluetooth host stack (`user/bt`), the simulator (`tools/btsim.py`) and
its pure-Python crypto (`tools/bt_crypto.py`) are original code; the
MediaTek firmware-download protocol was learned by reading Linux's btmtk
driver. No Bluetooth library (BlueZ, Bumble) is used or downloaded.

## Since 1.1: self-hosting

Pinned and hash-verified (`tools/fetch_deps.py` for zlib and GNU make,
`tools/toolchain.py fetch` for the toolchain sources and the Windows build
tools). Archives are only unpacked; their own build systems are not run on
Aurora (GNU make and zlib are compiled from file lists; LLVM is configured
by CMake on the host only).

| Component | Version | Source | Integrity | License | Used for |
|---|---|---|---|---|---|
| zlib | **1.3.1** | https://zlib.net/fossils/zlib-1.3.1.tar.gz | SHA-256 `9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23` (published on zlib.net) | zlib | `abt` (initramfs compression, host and Aurora) and `/system/bin/git` |
| GNU make | **4.4.1** | https://ftp.gnu.org/gnu/make/make-4.4.1.tar.gz | SHA-256 `dd16fb1d67bfab79a72f5e8390735c49e3e8e70b4945a15ab1f81ddb78658fb3`; GPG signature `make-4.4.1.tar.gz.sig` checked with gpgv against `gnu-keyring.gpg` (key B2508A90102F8AE3B12A0090DEACCAAEDB78137A, Paul D. Smith) on 2026-11-08 | GPL-3.0-or-later (`/system/licenses/make-COPYING`; the source is the pinned tarball) | `/system/bin/make` |
| llvm-project (llvm, clang, lld, libcxx, libcxxabi, compiler-rt builtins, libc shared headers) | **23.1.5** (tag llvmorg-23.1.5, revision 392dfff97d29b59d77e5cac6d4b6ef2585fe7117) | https://github.com/llvm/llvm-project/releases/download/llvmorg-23.1.5/llvm-project-23.1.5.src.tar.xz | SHA-256 `fb50b1eac93ddeb3aa8dab4cfe324dff74f4a9c2bdee6160c9e36188f8d06a6e` (GitHub release digest) | Apache-2.0 WITH LLVM-exception | the host compiler (`build/host-llvm`, D-1.1-2) and the Aurora toolchain package (clang, ld.lld, llvm-ar, libc++, builtins; not in the boot image) |
| CMake (Windows host only, not shipped) | 4.4.5 | https://github.com/Kitware/CMake/releases/download/v4.4.5/cmake-4.4.5-windows-x86_64.zip | SHA-256 `326c826486d46a23cf9d5a1c9ee3a567d427bdd02c4a34071937a2a675cff004` (GitHub release digest) | BSD-3-Clause | configuring the LLVM builds |
| Ninja (Windows host only, not shipped) | 1.13.2 | https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-win.zip | SHA-256 `07fc8261b42b20e71d1720b39068c2e14ffcee6396b76fb7a795fb460b78dc65` (GitHub release digest) | Apache-2.0 | running the LLVM builds |

The git client (`user/bin/git.c`), tar, abt, the make configuration and the
build description (`tools/selfhost/build.mk`) are original. The host's own
`git http-backend` is used by `tools/vcs_test.py` as the test server only.
