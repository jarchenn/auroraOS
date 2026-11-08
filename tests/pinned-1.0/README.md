# Pinned 1.0 binaries

Programs built on the 1.0 freeze tree (`1.0-rc1`, D-1.0-27):
the stripped static-PIE copies that go into the initramfs
(`build/<variant>/stripped/`; byte-identical in the release and test
variants). They are never rebuilt. `make conformance` (scenario
`pinned-1.0`) checks them against `SHA256SUMS` (so does `tools/build.py`, which puts them byte for byte
into every test image under `/system/bin/pinned-1.0/`), compares the
image's copies by CRC-32 in the guest and runs each as `MANIFEST` says,
so every later 1.x build (and 2.0 through its compatibility layer) must
still run what 1.0 could run.

| Program | What it exercises |
|---|---|
| `abitest` | every 1.0 system call, the 1.0b rules, the display and audio protocols (`user/bin/abitest.c` at 1.0) |
| `posixtest` | newlib + libc: stdio, malloc, file I/O, mmap, 8 pthreads, TLS |
| `sigtest` | signal frames: handlers clobbering every register, masks, `EINTR`, `SA_RESTART` |
| `proctest` | fork, exec, `posix_spawn`, `waitpid` of a crashing child, pipes, poll, dup |
| `tlsalign` | a 64-aligned TLS segment in the main thread and a second thread |
| `hello` | the smallest program: arguments and stdout |

To pin a new set for a later release, add `tests/pinned-<version>/`; do not
replace these files.
