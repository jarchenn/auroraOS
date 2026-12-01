# Self-hosting (1.1)

Aurora builds its own kernel and system image, and the result is
byte-identical to the image the development host builds. This page says how,
what runs where, and what was measured. The evidence (hashes, timings) is in
`STATUS.md` ("1.1: Self-hosting"); the decisions are D-1.1-1..11 in
`docs/decisions.md`.

## The pieces

| Piece | Where | What it is |
|---|---|---|
| `tools/selfhost/build.mk` | runs on Aurora and on any host with GNU make | The release build without Python: kernel (with uACPI), sysroot (newlib, libaurora, BearSSL), every program (incl. `btd`, `pfctl`, `update`), the ports (Lua, GNU make, Dropbear), the desktop (with HarfBuzz as C++), the stripped programs, initramfs, boot image |
| `tools/native/abt.c` | compiled first by `build.mk tools` (and by `build.py` on the host) | Every build step that is not a compiler, linker or archiver run: font tables, test tone, initramfs packing (zlib 1.3.1), the FAT image, licence extracts (Lua, stb_truetype, stb_image, Dropbear), newlib header installation and source lists, the bidi tables (`abt unicode`, `tools/gen_unicode.py` in C), Dropbear's `default_options_guard.h` and Makefile.in object lists, `llvm-strip --strip-all` for user programs (`abt strip`), sorted file lists, small file utilities |
| Aurora toolchain | `/work/toolchain` on Aurora; built by `tools/toolchain.py` on the host | clang 23.1.5, ld.lld, llvm-ar as static Aurora programs (cross-compiled against newlib + libc++), clang's headers, a native sysroot, `config.mk` for `build.mk` |
| `/system/bin/make` | in the image | GNU make 4.4.1 (`user/ports/make/config.h` replaces configure) |
| `/system/bin/tar` | in the image | ustar/GNU/pax reader, ustar writer; works directly on a raw disk |
| `/system/bin/git` | in the image | Aurora's git-compatible client (D-1.1-8) |
| `/work` | kernel | Page-backed RAM file system for large trees (D-1.1-5) |

## Building on Aurora

```sh
# a tar archive with src/ (the tree, third_party, pregen/), libcxx/ and toolchain/ on a raw disk:
tar -x -f /dev/disk/nvme0 -C /work
cd /work/src
mkdir -p build/host-tools /work/tmp
export TMPDIR=/work/tmp SOURCE_DATE_EPOCH=1762560000
make -f tools/selfhost/build.mk CONFIG=/work/toolchain/config.mk ROOT=/work/src BUILD_ID=selfhost tools
make -f tools/selfhost/build.mk CONFIG=/work/toolchain/config.mk ROOT=/work/src BUILD_ID=selfhost      LIBCXX=/work/libcxx -j4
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

## What is made on the host and shipped (integration of 1.1 with 1.3-2.3)

Most of what the integration added is built on Aurora like everything
else: uACPI in the kernel, Dropbear (its object lists are read from its
`Makefile.in` by `abt makeobjs`, its option guard written by `abt
ifndef-wrap`), HarfBuzz (compiled by Aurora's `clang` as C++; `clang` and
`clang++` give the same object), the bidi tables (`abt unicode`), the
licence texts, the update trust files, the linux-firmware files (copied,
pinned by SHA-256) and the stripped copies of the programs (`abt strip`
writes what `llvm-strip --strip-all` writes; checked on all 109 programs).

Two kinds of input are **not** made on Aurora; `tools/selfhost_test.py`
ships them in the input archive:

* **Files made by Python generators** (`selfhost_test.PREGEN`, the same
  list as `PREGEN_FILES` in `build.mk`, under `src/pregen/`):
  `system/fonts/DejaVuSans.ttf`, `DejaVuSans-Bold.ttf`, `DejaVuSansMono.ttf`
  (hints dropped) and `NotoSansCJKjp-Aurora.otf` (the JIS X 0208 subset),
  made by `tools/cjkfont.py` with HarfBuzz's subsetter (a host C++ tool,
  `tools/host/cjksubset.c` + `harfbuzz-subset.cc`) and Python's `euc_jp`
  codec; `system/share/sounds/mix.wav`, the five `system/share/images/*`
  samples and `system/share/samples/languages.txt`, made by
  `tools/mediagen.py` (its own PNG and JPEG encoders on Python's `zlib` and
  `math`). These generators are large or lean on Python's libraries, so
  their output is shipped instead of being ported to abt. The bytes that go
  into the image are therefore the host's for these 11 files; the
  comparison checks that Aurora packs them the same way, not that Aurora
  can regenerate them.
* **libc++'s headers** (`/work/libcxx`, build.mk's `LIBCXX`): HarfBuzz is
  compiled header-only against the libc++ headers the host build uses
  (`aurora_env.libcxx_include()`, on the Windows host llvm-mingw's
  `include/c++/v1`), so the guest gets the same headers.

### The toolchain package after the integration

The 1.1 toolchain package (clang, ld.lld, llvm-ar linked against 1.1's
libaurora) does not run on the merged kernel: every one of the three dies
at its first instruction with a jump to address 0 (`exec unmapped at 0`),
while programs built from the merged tree run. Linked again, unchanged
objects, against the merged sysroot's `crt0.o`, `libaurora.a`, `libc.a`
and `libm.a`, they run. `tools/selfhost/relink_toolchain.py` does that
from an existing `aurora-llvm` build (read only) and writes a new package
(also with the merged sysroot's libraries and headers for native tools);
`selfhost_test.py` uses whatever is in `build/toolchain/package`:

    python tools/build.py build --variant release          # the merged sysroot
    python tools/selfhost/relink_toolchain.py <aurora-llvm> <old package> <old sysroot> build/toolchain/package

Cause (final integration, D-INT-12): the 1.1 package was built against
roadmap-1.1's sysroot, which branched from 0.9.0 and predates the 1.0
freeze. The freeze appended `spare` words to the system-call structures
(docs/abi/changes-1.0.md); `struct aurora_stat` grew from 88 to 120 bytes.
The old libc's `fstat()` reserves 88 bytes on its stack, the kernel writes
120, and the 32 extra bytes zero the saved frame pointer and return
address: `stdio`'s first `fstat` (in `__smakebuf_r`) returns to address
0. Any program linked against that sysroot does it (a 1.1-linked `hello`
too), programs built since the freeze do not, and the pinned 1.0 binaries
still pass. This is the documented freeze rule ("no binary from before
1.0 is expected to run unchanged"), not a kernel regression; the relinked
package (or a toolchain package built against a sysroot from 1.0 or later)
is the fix.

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
