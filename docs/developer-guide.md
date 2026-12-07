# Aurora OS developer guide

How to build Aurora, run its tests, write a desktop app with the toolkit,
and call the kernel. For the design, read [architecture.md](architecture.md)
first; for using the system, [user-guide.md](user-guide.md).

**The ABI is frozen at 1.0** (system calls, device interfaces, the display
and audio protocols, on-disk formats; [abi/README.md](abi/README.md)). A
program built for 1.0 runs on every 1.x release: 1.x only adds. Prefer the
libc functions to raw system-call numbers anyway.

## 1. Build

Everything is driven by Python scripts in `tools/` (standard library only);
the `Makefile` is a thin front end, so `make X` and `python tools/build.py X`
are interchangeable.

**Toolchain** (versions used for the published results):

| Tool | Used for | Tested version |
|---|---|---|
| Python 3 | all scripts | 3.12 |
| LLVM `clang` + `ld.lld` | kernel and user programs (cross, `x86_64-unknown-none-elf`) | 23.1 |
| A host C compiler (`cc`, or llvm-mingw on Windows) | host unit tests (with ASan+UBSan), the Limine host tool | llvm-mingw 20261020 |
| QEMU (`qemu-system-x86_64`) | every guest test, `make run` | 11.1 |
| GNU make | optional | (ezwinports build) |

Windows (winget: LLVM, llvm-mingw, QEMU, Python, make) is the platform the
results in `STATUS.md` come from. `tools/aurora_env.py` also finds the
tools on Linux and macOS, and `tools/setup.sh` / the `Dockerfile` describe a
Linux setup, but **the Linux path has not been executed** yet.

```
python tools/fetch_deps.py               # make deps: third-party sources, pinned by hash
python tools/build.py build              # make: the release image, build/aurora.img
python tools/build.py build --variant test   # the test build (serial markers, lock validator)
python tools/build.py run                # make run: QEMU window with a 32 MiB data disk
python tools/vm.py live                  # the installer machine (user guide, section 2)
python tools/build.py dist               # make dist: build/dist/aurora-os-<version>.zip
```

`fetch_deps.py` downloads Limine, newlib, Lua (and its tests), the DejaVu
fonts, stb_truetype and OVMF into `third_party/` (ignored by git) and checks
each against a pinned SHA-256/512 (`DEPENDENCIES.md`).

Variants: `release` (what users get), `test` (`AURORA_TEST=1`: `@@...`
markers on the serial port for the tests, test-only commands, the lock
validator `AURORA_LOCKDEP=1`, and since 1.3 an automatic root login
unless the kernel command line contains `login`), `panic` (forces a kernel panic, for the
smoke test). Each builds into `build/<variant>/`: `kernel.elf`,
`initramfs.img` (everything under `/system`, zlib-compressed) and
`aurora.img`.

Two environment variables exist for the upgrade test and are not needed
otherwise: `AURORA_BUILD_DIR` (another build directory) and
`AURORA_VERSION_TAG` (appended to the version string).

## 2. Run the tests

| Command | Suite |
|---|---|
| `make test` | host unit tests: portable kernel modules compiled for the host with ASan+UBSan (33 suites, incl. `abi`), plus the checks that `docs/syscalls.md` is current and the frozen ABI tables hold |
| `make check` | ELF and image checks (static, non-PIE, W^X user programs) |
| `make smoke` | boots: UEFI 128/256/512 MiB, BIOS, panic diagnostic |
| `make integration` | 23 QMP-driven desktop scenarios |
| `make desktop` | 0.7 acceptance incl. golden screenshots |
| `make storage` | persistence, power loss, damaged disks |
| `make network` | DHCP, ICMP, DNS, UDP, TCP, HTTP against host servers |
| `make smp` | 1/2/4/8 CPUs, TLB shootdown, power button, stress |
| `make posix` | 0.6 acceptance incl. the Lua test suite |
| `make hardware` | 0.8 drivers on QEMU's device models |
| `make storage2` | 1.7 removable media, hot-pull, snapshots, quotas, encryption |
| `make users` | 1.3 login screen, home isolation, sandboxes, elevation, audit log |
| `make conformance` | 1.0c frozen ABI tables, every system call and protocol message (`abitest`), the pinned 1.0 binaries |
| `make soak-long HOURS=N` | 1.0h release soak at -smp 4: workload cycles, free memory back to its baseline |
| `python tools/upgrade_test.py` | 1.0e upgrade, rollback, power cuts, PFS migration (builds version B into `build/upgrade-b`) |
| `python tools/guide_test.py` | 1.0f the user-guide walkthrough and the toolkit example |

Guest suites need the test build first (`python tools/build.py build
--variant test`; the make targets do it).
`AURORA_TEST_SMP=4 make integration` runs any guest suite with 4 virtual
CPUs; every guest suite is expected to pass at 1 and at 4. A guest test
fails on a kernel panic or a lock-validator report as well as on its own
checks. Results (JSON, serial logs, screenshots) go to
`build/test-results/`. [testing.md](testing.md) describes each suite.

Guest tests drive the real system: keys and mouse through QMP, and checks
on the `@@` markers that test builds print on COM1 (for example
`@@WIN_OPEN id=3 app=Terminal`, `@@TERM <line>` for every Terminal line,
`@@NOTES_SAVE path=... crc=...`). A program can emit its own with
`aurora_test_event()` (`<aurora.h>`; a no-op outside test builds).

## 3. Write a console program

Programs in `user/bin/*.c` are built into `/system/bin` automatically:
add `user/bin/hello2.c` with a `main`, rebuild, and run `hello2` in the
Terminal. They link against newlib plus Aurora's libc layer
(`user/libc`): stdio, malloc, POSIX files, `fork`/`exec`/`posix_spawn`,
pthreads, signals, `poll`, termios. See [userland.md](userland.md) for
what is and is not there.

To compile one program outside the tree:
`python tools/aurora_cc.py prog.c -o prog` (static, non-PIE ELF).

## 4. Write a toolkit app (worked example: Greeter)

Desktop apps are ordinary processes that connect to the display server
(`system.display`), draw into shared-memory buffers and get input events.
The client library (`user/gui/lib/client.c`) hides the protocol; the
toolkit (`gui/tk.h`) gives labels, buttons, text fields, lists, scroll
views and menu buttons with focus handling. The example is
`user/gui/apps/greeter/greeter.c` (120 lines):

![Greeter](screenshots/greeter.png)

**Step 1: create the app.** One directory per app under
`user/gui/apps/`; every `.c` file in it is compiled. The skeleton is: a
`main` that calls `app_main`, an open function that creates the window,
and a `struct window_ops` with the callbacks.

```c
int main(int argc, char **argv) { return app_main(APP_OTHER, "Greeter", greeter_open, argc, argv); }
```

`app_main` connects to the display server, calls the open function (with
`argv[1]`, if any) and runs the event loop until the last window closes.
`APP_OTHER` is the identity for apps that are not in the dock.

**Step 2: the window and its widgets.** The open function creates the
window, then a panel (`struct tk_panel`) that owns the widgets:

```c
struct window *w = wm_create(APP_OTHER, "Greeter", 420, 220, &ops, NULL);
tk_init(&G.panel, w);
G.name = tk_add(&G.panel, TK_FIELD, rect_make(24, 64, 260, 28), "");
G.name->on_activate = greet;                 /* Enter in the field */
struct tk_widget *b = tk_add(&G.panel, TK_BUTTON, rect_make(296, 64, 100, 28), "Greet");
b->style = BTN_PRIMARY;
b->on_activate = greet;                      /* click, Enter or Space */
G.greeting = tk_add(&G.panel, TK_LABEL, rect_make(24, 110, 372, 24), "Type a name and press Enter.");
tk_focus(&G.panel, G.name);
```

Coordinates are in the window's content area (below the title bar, which
the server draws). Tab and Shift+Tab move the focus between the field and
the buttons in the order they were added.

**Step 3: callbacks.** A widget callback changes state and asks for a
redraw:

```c
static void greet(struct tk_widget *w, void *ctx)
{
    const char *who = G.name->text[0] ? G.name->text : "world";
    char buf[TK_TEXT_MAX];
    snprintf(buf, sizeof buf, "Hello, %s!", who);
    tk_set_text(G.greeting, buf);
    wm_invalidate(G.panel.win);
}
```

The window callbacks draw the background and pass input to the panel;
`tk_*` returns true when a widget used the event:

```c
static void render(struct window *w, struct surface *s)
{
    draw_fill(s, rect_make(0, 0, s->w, s->h), g_theme->win_bg);
    tk_render(&G.panel, s);
}
static void key(struct window *w, const struct key_event *e)
{
    if (tk_key(&G.panel, e)) wm_invalidate(w);
    else if (e->key == KEY_ESC) wm_request_close(w);
}
static const struct window_ops ops = { .render = render, .key = key, .text = text,
                                       .mouse = mouse, .tick = tick };
```

`text` receives typed characters (UTF-8, dead keys already composed),
`key` the other keys, `mouse` moves and clicks in content coordinates,
`tick` runs every 250 ms (the caret blinks with `tk_tick`). Drawing goes
into the window's buffer only from `render`; the library sends the damage
to the server. Colours come from `g_theme`, so light and dark both work.

**Step 4: build it.** Add the directory name to `GUI_APPS` in
`tools/build.py`:

```python
GUI_APPS = ["terminal", "notes", "files", "settings", "welcome", "greeter"]
```

`python tools/build.py build` links it as `/system/bin/greeter`.

**Step 5: run it.** In the Terminal: `greeter` (or `greeter Ada` to
pre-fill the name). Esc or the close button ends it.

**Step 6: test it.** In the test build the example reports each action
with `aurora_test_event("GREETER greeting=\"%s\" count=%d", ...)`.
`tools/guide_test.py toolkit-example` starts it from the Terminal, types a
name, uses Enter, Tab, the mouse and Space, and checks the markers and the
exit status.

More: dialogs (`file_dialog`, `ui_sheet_open`), timers (`ui_timer_add`),
descriptor watches (`ui_watch_fd`), the clipboard and resizable windows
(`wm_create_ex` with `WINF_RESIZABLE` and minimum sizes) are in
`gui/tk.h` and `desktop/desktop.h`; Notes and Settings use all of them.
The protocol underneath is described in [desktop.md](desktop.md).

## 5. System calls

**Reference: [syscalls.md](syscalls.md)** - every call in the table, with
its number, arguments, result, notes, and the libc functions that use it,
plus the errno values. It is generated from
`kernel/include/abi/aurora_abi.h` (the `enum aurora_syscall`), the
dispatcher in `kernel/core/syscall.c` and `user/libc/src`:

```
python tools/gen_syscall_ref.py           # regenerate
python tools/gen_syscall_ref.py --check   # part of make test; fails when stale
```

The generator also fails when a number in the enum has no `case` in the
dispatcher or the other way round.

Convention: `int $0x80`, number in `rax`, arguments in `rdi`, `rsi`, `rdx`,
`r10`, `r8`, `r9`, result in `rax` (negative errno on failure). Structures
use fixed-width types; `user/libc/src/abi_check.c` checks at compile time
that libc and kernel agree on their layout.

Adding a call (1.x, after the freeze): a new number in the enum (with an
argument comment in the style of the others; numbers are never reused), a
`case` in `syscall_dispatch`, a libc wrapper in `user/libc/src`, a test,
then regenerate the reference. Pointer arguments must go through the
user-copy helpers (`copy_from_user` and friends); the `badptr` program in
the integration suite checks the common ones. New structures follow the
1.0 rules (`docs/abi/syscall-abi.md`): fixed-width types, no implicit
padding (`python tools/abi_freeze.py --holes`), `spare` words at the end
(zeroed on output, required zero on input), unknown flag bits refused.
Raise `AURORA_ABI_MINOR`, add the call to `user/bin/abitest.c` and, at the
release, write that release's table of additions with
`python tools/abi_freeze.py --write 1.N`. Nothing listed in
`tests/abi/abi-1.0.h` may change: the kernel, libc and host tests stop
compiling when it does.

## 6. Where things are

See the source layout in [architecture.md](architecture.md). Design
decisions are recorded in [decisions.md](decisions.md) (`D-<release>-<n>`);
`STATUS.md` holds the evidence for every claim, including what is not
done. New claims need a test.
