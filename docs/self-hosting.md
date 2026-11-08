# Self-hosting (1.1)

Aurora builds its own kernel and system image, and the result is
byte-identical to the image the development host builds. This page says how,
what runs where, and what was measured. The evidence (hashes, timings) is in
`STATUS.md` ("1.1: Self-hosting"); the decisions are D-1.1-1..11 in
`docs/decisions.md`.

## The pieces

| Piece | Where | What it is |
|---|---|---|
| `tools/selfhost/build.mk` | runs on Aurora and on any host with GNU make | The release build without Python: kernel, sysroot (newlib, libaurora, BearSSL), every program, the ports, the desktop, initramfs, boot image |
| `tools/native/abt.c` | compiled first by `build.mk tools` (and by `build.py` on the host) | Every build step that is not a compiler, linker or archiver run: font tables, test tone, initramfs packing (zlib 1.3.1), the FAT image, licence extracts, newlib header installation and source lists, sorted file lists, small file utilities |
| Aurora toolchain | `/work/toolchain` on Aurora; built by `tools/toolchain.py` on the host | clang 23.1.5, ld.lld, llvm-ar as static Aurora programs (cross-compiled against newlib + libc++), clang's headers, a native sysroot, `config.mk` for `build.mk` |
| `/system/bin/make` | in the image | GNU make 4.4.1 (`user/ports/make/config.h` replaces configure) |
| `/system/bin/tar` | in the image | ustar/GNU/pax reader, ustar writer; works directly on a raw disk |
| `/system/bin/git` | in the image | Aurora's git-compatible client (D-1.1-8) |
| `/work` | kernel | Page-backed RAM file system for large trees (D-1.1-5) |

## Building on Aurora

```sh
# a tar archive with src/ (the tree + third_party) and toolchain/ on a raw disk:
tar -x -f /dev/disk/nvme0 -C /work
cd /work/src
mkdir -p build/host-tools /work/tmp
export TMPDIR=/work/tmp SOURCE_DATE_EPOCH=1762560000
make -f tools/selfhost/build.mk CONFIG=/work/toolchain/config.mk ROOT=/work/src BUILD_ID=selfhost tools
make -f tools/selfhost/build.mk CONFIG=/work/toolchain/config.mk ROOT=/work/src BUILD_ID=selfhost -j4
# build/release/aurora.img is the system image
```

`python tools/selfhost_test.py` does all of this automatically: it builds
the reference image on the host (`tools/build.py build --variant release`
with the same `SOURCE_DATE_EPOCH` and `AURORA_BUILD_ID`), packs the inputs
into one tar archive on a raw NVMe disk, boots the release image with an
`autorun` script (`tools/selfhost_guest.py`), and compares every output file
(SHA-256) after the guest has written them back to the same disk as a tar
archive. `python tools/selfhost_test.py --host` runs `build.mk` on the host
instead and compares the same way (a quick check that the two build
descriptions agree).

## Why the bytes are the same

* **One implementation of the non-compiler steps.** `tools/build.py` calls
  `abt` for assets, the test tone, the initramfs and the FAT image, so the
  host image and the Aurora image are packed by the same C code. The
  numeric steps use abt's own sine (IEEE operations only, no libm), so the
  C library does not matter.
* **Same compiler.** The host compiler is clang 23.1.5 built from the
  pinned, hash-verified llvm-project source (`tools/toolchain.py
  host-llvm`); the Aurora clang is the same source and revision, so its
  version string (`clang version 23.1.5 (https://github.com/llvm/llvm-project
  392dfff9…)`, recorded in the kernel's debug information) and its code
  generation are the same.
* **Same paths in the output.** Every compile maps the source root to `.`
  and clang's resource directory to `/clang-resource`, records `.` as the
  compilation directory, and gets forward-slash paths; the host clang uses
  `/` as its native separator (`LLVM_WINDOWS_PREFER_FORWARD_SLASH`), so
  header paths it joins look like Aurora's. User programs are linked with
  `--strip-debug`; the kernel keeps its DWARF, which now holds no host path.
* **Same order.** File lists are sorted by path components compared as
  bytes on every host (D-1.1-4); archives list members in the same order;
  `lld` and `llvm-ar` are deterministic.
* **Fixed inputs.** `SOURCE_DATE_EPOCH` sets the FAT timestamps,
  `AURORA_BUILD_ID` the build ID; the third-party sources are the pinned,
  verified ones.

## The compiler rebuilding itself

CMake does not run on Aurora, so `tools/selfhost/llvm_rebuild.py` turns the
host's CMake/Ninja build of the Aurora toolchain into a GNU makefile with the
same compile, archive and link commands, rewritten for Aurora's paths, and
ships the sources and headers those commands read (taken from Ninja's
dependency log). `python tools/selfhost_test.py --compiler` runs it on
Aurora: the clang built by the host compiles and links `llvm-tblgen` (an
LLVM program of 282 translation units), the rebuilt `llvm-tblgen`
regenerates `IntrinsicEnums.inc`, and then either a sample of clang's own
translation units (`--sample N`, about an hour) or, with `--sample 0`, the
whole of `bin/clang`: 2,363 translation units, 96 libraries and the link.
Every object, library and program is compared with the host's files, and
the clang built on Aurora with the clang that built it (the toolchain
package's `bin/clang`, the host's cross build of the same source with the
same commands): identical bytes mean the compiler rebuilt itself. Generated
headers (TableGen output, CMake's configuration headers) are shipped as the
host made them; CMake does not run on Aurora. See `STATUS.md` for the
result and the times.

    python tools/selfhost_test.py --compiler --sample 0 --timeout 55000

`--resume DISK` continues a run that stopped: DISK is a copy of that run's
exported disk image; its objects, libraries and programs (all built on
Aurora) go back into the build tree after everything else, so make redoes
only what that run did not finish. `free -w SECONDS` (logged every 30
minutes in the compiler run) shows physical memory and the kernel heap.

## Version control

`git` on Aurora reads and writes git's own formats (loose zlib objects, the
DIRC version 2 index, refs, packed-refs), so a repository made on Aurora
passes `git fsck --strict` elsewhere. Commands: `init`, `add`, `rm`,
`commit -m`, `status`, `diff [--cached]`, `log [-n N] [--oneline]`,
`ls-files`, `cat-file`, `rev-parse`, and `clone` over git's smart HTTP
protocol (version 0, side-band-64k, ofs-delta and ref-delta packs; `http://`
only). Not implemented: branches other than the current one, merge, fetch,
push, pack-file reading (clone stores loose objects), HTTPS.
`python tools/vcs_test.py` checks it against `git http-backend` and the
host's git.

## Limits

* `/work` lives in RAM and is lost on restart; move trees in and out with
  `tar` (a raw disk) or `git`. `/home` keeps its PFS limits (64 KiB per file,
  512 entries) until the PFS format 3 work (1.7).
* File sizes are 32-bit in the VFS (< 4 GiB per file); names are 1..63
  characters from `[A-Za-z0-9._+-]`, paths at most 255 bytes.
* The toolchain is not part of the boot image (200 MB); it is a package
  unpacked into `/work/toolchain`.
* `make` has no jobserver (sub-makes run serially); timestamps have
  one-second resolution.
