# Dynamic linking (1.2)

Aurora runs two kinds of programs:

* **static PIEs** (every system program since 0.9b): the kernel maps the
  program at a random base and applies its `R_X86_64_RELATIVE`
  relocations. Nothing changed for them in 1.2, and the pinned 1.0
  binaries (`tests/pinned-1.0`) keep running (`make conformance`).
* **dynamically linked PIEs** (1.2): the program names an interpreter in
  `PT_INTERP` (`/system/lib/ld.so`) and needs shared libraries
  (`DT_NEEDED`, at least `libc.so`). The ports tree builds these
  (`docs/ports.md`), and so do the tests in `user/dyn`.

## Pieces

| File | What it is | Source |
|---|---|---|
| `/system/lib/ld.so` | the dynamic linker: a freestanding static PIE (no libc), ~22 KB | `user/ld/ld.c`, `user/ld/entry.S` |
| `/system/lib/libc.so` | the shared C library: newlib's libc and libm plus Aurora's layer (libaurora), compiled again with `-fPIC -ftls-model=initial-exec` | `tools/userland.py` `build_shared` (and `tools/selfhost/build.mk` on Aurora) |
| `/system/lib/test/libc-bug.so` | test images only: libc.so with one deliberate bug (see below) | `user/libc/src/misc.c` under `AURORA_LIBC_TEST_BUG` |
| `crt0.o` | the same start file as for static programs | `user/libc/src/crt0.S` |

Linking a dynamic program (what `userland.link_dynamic` and `ports/ports.mk`
do):

    ld.lld -pie --dynamic-linker /system/lib/ld.so -z text -z norelro \
           -z max-page-size=0x1000 -z noexecstack --hash-style=sysv \
           crt0.o OBJECTS... [libfoo.so...] libc.so

## Start-up

1. **Kernel** (`kernel/core/process.c` `load_image`, `load_interp`): the
   program is mapped at a random base and **not** relocated; the
   interpreter is validated (a static PIE without `PT_INTERP`, executable
   by the caller), mapped at its own random base that does not overlap the
   program, and relocated like any static PIE. The auxiliary vector still
   describes the program: `AT_PHDR` (a copy of its program headers),
   `AT_ENTRY`, `AT_BASE` (the program's load bias, as always on Aurora). The
   kernel enters the interpreter's entry point.
2. **ld.so** (`ld_main`):
   * loads `DT_NEEDED` libraries breadth first. Search order:
     `LD_LIBRARY_PATH` (colon-separated), `/system/lib`,
     `/system/ports/lib`; a name with a `/` is used as is. Each library is
     read into a private copy, its `PT_LOAD` segments copied into a fresh
     region and the read-only ones given their final protection
     (`R` or `R+X`, never `W+X`: text relocations are refused);
   * lays out **static TLS** (x86-64 variant II): the program's block
     right below the thread pointer, where its local-exec offsets expect
     it, then each library's block;
   * relocates the libraries (in reverse load order) and then the program,
     so `R_X86_64_COPY` reads relocated data. Supported: `RELATIVE`,
     `64`, `GLOB_DAT`, `JUMP_SLOT`, `COPY`, `TPOFF64`. Symbol lookup is
     global (program first, then libraries in load order) through the
     SysV hash table (`--hash-style=sysv`);
   * writes the TLS layout and every object's preinit/init/fini arrays into
     the libc's `__aurora_dl` (`user/libc/src/dl.h`, versioned);
   * jumps to the program's entry with the original stack.
3. **libc** (`user/libc/src/start.c`): `__aurora_start` sees
   `__aurora_dl.version` set, builds the main thread's TLS from that
   layout (threads created later use the same layout), runs the
   constructors (dependencies first, the program last) and registers the
   destructors, then calls `main`.

## Lazy binding

PLT slots start out pointing back into their PLT stub. The first call goes
through the PLT header into `_dl_runtime_resolve` (`entry.S`), which saves
every argument register (including `%xmm0-7` and `%rax`, the vector count
of a variadic call), calls `_dl_fixup` to look the symbol up and write the
slot, and jumps to the target; later calls go straight there.

* `LD_BIND_NOW=1` (any non-empty value), or an object linked with
  `-z now` (`DF_BIND_NOW`/`DF_1_NOW`), binds every slot at start-up.
* `LD_DEBUG=libs` prints where the program and each library were loaded;
  `LD_DEBUG=bindings` prints every binding with its kind (`plt, lazy`,
  `plt, now`, `data`, `tls`); `LD_DEBUG=all` both. Output goes to standard
  error.
* An undefined symbol is fatal (exit 127) when it is bound: at start-up for
  data and `LD_BIND_NOW`, on the first call otherwise. Undefined weak
  symbols resolve to 0.

## ASLR

Every object gets its own random base: the program and ld.so from the
kernel (28 bits of page entropy each, `AURORA_PIE_SPAN`), each library from
ld.so: the kernel's per-exec random mmap base (up to 4 TiB) plus a random
gap of up to 2^16 pages per library from `SYS_GETRANDOM`.
`tools/dynlink_test.py` checks that libc.so and the program are at three
different, page-aligned addresses in three runs.

## Updating the shared libc

Programs bind to `libc.so` by name at every start, so replacing that one
file changes every dynamically linked program at its next start, without
relinking it. `tools/dynlink_test.py` (`libc-update`) proves it with a
libc that has a known bug: `libc-bug.so`'s getline/getdelim drop the last
character before each line's delimiter. Three programs (`dynrev`,
`dynupper`, `dyncount`) give wrong output with it, then only
`/work/lib/libc.so` is replaced by the fixed libc and the same program
files (CRC-32 unchanged) give the right output.

The interface between ld.so and libc.so (`struct aurora_dl`) is versioned
and only grows at the end, so either file can be updated alone.

## Limits (1.2)

* No `dlopen`/`dlsym` (they fail with a message): libraries are loaded at
  start-up only, so TLS is static (shared libraries must be built with
  `-ftls-model=initial-exec`; `ports/ports.mk` does).
* No symbol versioning, no `DT_RUNPATH`/`DT_RPATH`, no `DT_GNU_HASH`
  (link with `--hash-style=sysv`), no `IRELATIVE`, no RELRO
  (`-z norelro`: the GOT stays writable), no `DT_INIT`/`DT_FINI`
  functions (init/fini arrays only).
* Libraries are copied into each process (no page sharing between
  processes): memory use is like a static program's, not lower.
* `LD_LIBRARY_PATH` is always honoured: Aurora has no set-user-ID programs.
* Constructor order is reverse load order, which is dependency order for
  the dependency chains the ports use, not a full topological sort.
* The system programs in `/system/bin` stay static (D-1.2-7).
