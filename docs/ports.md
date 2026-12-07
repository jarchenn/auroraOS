# The ports tree (1.2)

A curated set of build recipes for third-party programs, not a package
ecosystem: 27 ports, each pinned to one release and one SHA-256, built the
same way on the build host and on Aurora itself. Every port is dynamically
linked against `/system/lib/libc.so` (docs/dynamic-linking.md); a port's own
libraries are shared libraries too.

## Layout

```
ports/ports.mk            the driver (GNU make; no shell-dependent recipes)
ports/<name>/Portfile     the recipe
ports/<name>/*.patch      source patches (exact unified diffs, applied in order)
ports/<name>/files/       hand-written configuration headers (on the include path)
user/bin/port.c           the helper: /system/bin/port on Aurora, build/host-tools/port on the host
tools/ports.py            host side: list, fetch, build, test
tools/ports_test.py       Aurora side: run every port's test, build a subset on Aurora
third_party/distfiles/    downloaded source archives (never committed)
```

## The Portfile format

A Portfile is a make fragment read by `ports/ports.mk` (and, for its plain
`NAME := value` lines, by `tools/ports.py`):

| Variable | Meaning |
|---|---|
| `NAME`, `VERSION` | the port's name (its directory) and upstream version |
| `URL`, `DISTFILE` | where the source archive comes from, and its file name in `third_party/distfiles` |
| `SHA256` | the archive's SHA-256; a comment above it says where the digest comes from (published upstream, or "downloaded twice") |
| `WRKSRC` | the directory the archive unpacks to |
| `PATCHES` | patch files in `ports/<name>/`, applied with `port patch` (-p1, every hunk must match exactly) |
| `COPIES` | `FROM:TO` pairs inside the source tree (what configure would have generated, e.g. `config.h.generic:config.h`) |
| `CFLAGS_PORT` | extra compiler flags (use `=` instead of `:=` to refer to `$(SRC)`) |
| `SHLIBS` | shared libraries: for each `X`, `X_SRCS` (and `X_LIBS`, its DT_NEEDED port libraries) build `libX.so` |
| `PROGRAMS` | programs: for each `P`, `P_SRCS` and optionally `P_LIBS`; a program named like a library is written `./P` |
| `TEST_CMD`, `TEST_EXPECT` | a command run on Aurora by `tools/ports_test.py` and a string its output must contain |
| `# License:` | the port's licence |

## Building a port

`ports/ports.mk` does, for `PORT=name`:

1. **verify**: `port verify DISTFILE SHA256`; a mismatch stops the build
   before anything is extracted;
2. **extract**: `port extract` (gzip'd ustar/pax; regular files and
   directories only; absolute names and `..` are refused);
3. **patch** and **copy**;
4. **compile** each source with the pinned clang for
   `x86_64-unknown-none-elf` against the sysroot (`-fPIE` for programs,
   `-fPIC -ftls-model=initial-exec` for libraries);
5. **link**: libraries with `-shared -soname libX.so`, programs as PIEs with
   `--dynamic-linker /system/lib/ld.so` against their libraries and
   `libc.so`, `--no-undefined`;
6. results land in `$(STAGE)/bin` and `$(STAGE)/lib`.

On the host:

    python tools/ports.py list                # name, version, distfile, SHA-256
    python tools/ports.py fetch [PORT...]     # download + verify
    python tools/ports.py build [--clean] [PORT...]
    python tools/ports.py test                # acceptance: all, clean, checksums verified,
                                              # plus a corrupted distfile that must be refused

On Aurora (what `tools/ports_test.py` runs, with the distfiles, the sysroot
and the toolchain unpacked under /work):

    make -f ports/ports.mk PORT=zlib PORTSDIR=ports DISTDIR=/work/distfiles \
         WORK=/work/pw STAGE=/work/astage SYSROOT=/work/sysroot \
         CLANG=/work/toolchain/bin/clang LLD=/work/toolchain/bin/ld.lld \
         PORTTOOL=/system/bin/port SHELL=/system/bin/sh -j4

Installed ports live in `/system/ports/bin` and `/system/ports/lib` (ld.so
searches the latter after `/system/lib`); figlet's fonts in
`/system/ports/share/figlet`. In 1.2 the ports are not part of the system
image: the tests carry them on a disk and use `PATH`/`LD_LIBRARY_PATH`.

## The ports

| Port | Version | Licence | Libraries | Programs | Patches |
|---|---|---|---|---|---|
| bearssl | 0.6 | MIT | libbearssl.so | brssl | - |
| brotli | 1.1.0 | MIT | libbrotlicommon.so libbrotlidec.so libbrotlienc.so | brotli | no-utime.patch |
| bzip2 | 1.0.8 | bzip2 (BSD-style) | libbz2.so | bzip2 | no-utime.patch |
| cjson | 1.7.19 | MIT | libcjson.so | cjson-test | - |
| coremark | 1.01 | Apache-2.0 (+ EEMBC terms) | | coremark | - |
| expat | 2.6.4 | MIT | libexpat.so | xmlwf | - |
| figlet | 2.2.5 | BSD-3-Clause | | figlet chkfont | - |
| inih | r58 | BSD-3-Clause | libinih.so | ini_dump | - |
| jsmn | 1.1.0 | MIT | | jsondump | - |
| libdeflate | 1.24 | MIT | libdeflate.so | libdeflate-gzip | aurora.patch |
| libyaml | 0.2.5 | MIT | libyaml.so | run-parser-test-suite | - |
| linenoise | 2.0 | BSD-2-Clause | | linenoise-example | - |
| lua | 5.4.9 | MIT | | lua luac | - |
| lz4 | 1.10.0 | BSD-2-Clause (lib), GPL-2.0+ (CLI) | liblz4.so | lz4 | no-utime.patch |
| make | 4.4.1 | GPL-3.0-or-later | | gmake | - |
| md4c | 0.5.2 | MIT | libmd4c.so libmd4c-html.so | md2html | - |
| minilzo | 2.10 | GPL-2.0-or-later | | testmini | - |
| miniz | 3.0.2 | MIT | libminiz.so | miniz-example1 miniz-example2 | no-utime.patch |
| mujs | 1.3.7 | ISC | | mujs | - |
| pcre2 | 10.49 | BSD-3-Clause (+ PCRE2 exception) | libpcre2-8.so | pcre2grep | - |
| sqlite | 3.54.1 | public domain | | sqlite3 | no-utimes.patch |
| tinyexpr | 1.1.1 | Zlib | | tinyexpr | - |
| tree | 2.2.1 | GPL-2.0-or-later | | tree | - |
| xxhash | 0.8.4 | BSD-2-Clause (lib), GPL-2.0+ (CLI) | | xxhsum | - |
| yyjson | 0.10.0 | MIT | libyyjson.so | yyjson-fmt | - |
| zlib | 1.3.1 | zlib | libz.so | minigzip zlib-example | - |
| zstd | 1.5.7 | BSD-3-Clause or GPL-2.0 | libzstd.so | zstd | no-utime.patch |

URLs and digests, with where each digest comes from, are in each Portfile
and in DEPENDENCIES.md. Most patches exist because Aurora's libc has no
`utime`/`utimes`/`futimens` (file times are not copied); libdeflate's also
avoids a `MAP_SHARED` file mapping, which Aurora does not offer for files.

## Adding a port

1. Pick a release tarball (.tar.gz); find a published SHA-256 or download
   it twice and record the digest with that note.
2. Write the Portfile; list sources by hand; put configuration headers in
   `files/`; patch only what does not build or link against Aurora's libc.
3. `python tools/ports.py build --clean NAME`, then add TEST_CMD/TEST_EXPECT
   and run `python tools/ports_test.py --build NAME`.
