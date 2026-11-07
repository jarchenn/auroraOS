# Release engineering (1.0d)

How an Aurora OS release is built, signed, verified and reproduced.
Decisions: D-1.0-1 to D-1.0-8 in `decisions.md`.

## Pinned toolchain

Everything whose output ends up in an image is pinned. `make release`
refuses to run with other versions.

| Tool | Pin | Where |
|---|---|---|
| clang, ld.lld, llvm-ar | LLVM 23.1.5 | `tools/aurora_env.py` (`LLVM_PIN`) |
| Python | 3.12.10 | `PYTHON_PIN` (packs the initramfs and the FAT image) |
| zlib (Python's runtime) | 1.3.1 | `ZLIB_PIN` (compresses the initramfs) |
| Limine | 12.9.3, SHA-256 | `tools/fetch_deps.py` |
| newlib, Lua, DejaVu, stb_truetype, OVMF | version + SHA-256/512 | `tools/fetch_deps.py` |

Tool lookup prefers the pinned LLVM wherever it is installed (`PATH`, then
`C:\Program Files\LLVM\bin`); `AURORA_CC` / `AURORA_LD` override it. The
host C compiler (Limine's installer utility, host unit tests) is not
pinned, because nothing it builds goes into an image.

On the Windows development host the pins are LLVM 23.1.5 from
`winget install LLVM.LLVM` and Python 3.12.10 from python.org (which
bundles zlib 1.3.1). The `Dockerfile` pins the same versions for Linux
(base image by digest, Debian snapshot, LLVM tarball and zlib by SHA-256).
**It has not been built or run**: this host has no Docker or Podman.

## One-time setup: the signing key

```
python tools/release.py keygen        # ~/.aurora/release-signing-key (+ .pub)
```

This writes the private key **outside the repository** and puts only the
public half into `release/aurora-release-signing.pub` and
`release/allowed_signers`; commit those two files. The private key has no
passphrase, so protect the file (owner-only permissions, encrypted disk,
an offline backup). Never commit it: `.gitignore` excludes
`*signing-key`, `*.key` and `*.pem`, `release.py` refuses a key inside the
tree, and `tools/release_test.py` scans every tracked file for one.

Use a different key with `--key PATH` or `AURORA_SIGNING_KEY`. To rotate
the key, generate a new one with `keygen --key NEWPATH` (the old public key
in `release/` is overwritten), commit the new public files, and say so in
`CHANGELOG.md`. Old releases still verify against the `allowed_signers` of
their own tag.

The key now in `release/` was generated on the development machine on
2026-11-07 (fingerprint
`SHA256:sWEz5xDk1HJHbPmXSUzxOcZ1Fmq+cathZCOjkdu8D1g`).

## Making a release

```
make deps                      # pinned, hash-verified third-party sources
make release                   # = python tools/build.py release
make release-test              # checksums, signature, notes, tarball; boots both images
```

`release` requires clean tracked files (`--allow-dirty` overrides and marks
the build ID `-dirty`), sets `SOURCE_DATE_EPOCH` to the commit's time and
`AURORA_BUILD_ID` to its short hash, builds the release variant and writes
`build/release-artifacts/aurora-<version>/`:

| File | What |
|---|---|
| `aurora-<v>-qemu.img` | raw disk image: MBR + FAT16 ESP, boots with UEFI and BIOS |
| `aurora-<v>-usb.img` | the live system with `install`, for a USB stick (same kernel and initramfs, live-USB branding, 3 s menu) |
| `aurora-<v>-kernel.elf` | the kernel with debug info, to symbolize panic reports |
| `aurora-<v>-src.tar.gz` | the tracked source files (third-party sources come from `make deps`) |
| `RELEASE-NOTES.md` | `CHANGELOG.md` section, `KNOWN-ISSUES.md`, checksums, toolchain |
| `SHA256SUMS` | `sha256sum` format, covers every file above |
| `SHA256SUMS.sig` | `ssh-keygen -Y sign`, namespace `aurora-release` |

`--no-sign` skips the signature (used by `repro_test.py`). Before
releasing, add the version's section to `CHANGELOG.md` (`## [x.y.z] -
date`) and update `KNOWN-ISSUES.md`; `AURORA_VERSION` is `VERSION` in
`tools/build.py`. Then tag the commit.

## Verifying a release

```
sha256sum -c SHA256SUMS
ssh-keygen -Y verify -f allowed_signers -I release@aurora-os -n aurora-release \
    -s SHA256SUMS.sig < SHA256SUMS
```

or `python tools/release.py verify DIR`. `allowed_signers` is
`release/allowed_signers` from the source tree of that release.

## Reproducing a release

```
make repro                                   # HEAD: release + test variants
python tools/repro_test.py --release         # also the release artifacts
python tools/repro_test.py --worktree        # uncommitted changes too
python tools/repro_test.py --external-build-dir --version-tag +repro
                                             # build B in an AURORA_BUILD_DIR outside
                                             # its tree, both with AURORA_VERSION_TAG
```

`repro_test.py` ignores a caller's `AURORA_BUILD_DIR` and
`AURORA_VERSION_TAG` (the 1.0e upgrade-test knobs) unless the options
above set them. An external build directory is mapped to `./build` in
debug info and stamps, so such a build is byte-identical to one in the
default `build/`.

Two clean builds in different directories, with separate dependency
downloads, different time zones and temporary directories, must produce
byte-identical files (D-1.0-1). To check a published release, check out
its tag with the pinned toolchain, run `make deps release` and compare with
the published `SHA256SUMS` (the signature differs only if another key
signs). Shown on the Windows host only; a Linux or container build has not
been compared with it.
