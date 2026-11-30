# Desktop (0.7)

Since 0.7 the desktop is ordinary user space. The kernel provides the
devices and IPC; everything visible is drawn by processes.

```
 kernel                          user space
 ──────                          ──────────
 /dev/display  ◄── present ───── display (pid 2, started and restarted by init)
   scan-out, mode setting          compositor, window manager, decorations,
 /dev/input    ──── events ───►    menu bar, dock, cursor layer, keymaps,
   PS/2 scan codes, mouse+wheel    key repeat, clipboard, app launcher
 shared memory ◄──── buffers ────┐     ▲  local socket "system.display"
 local sockets ◄──── messages ───┤     │  (gui/proto.h)
 /dev/ptmx     ◄──── pty ────────┤   terminal  files  notes  settings  welcome
                                 └── each a process linked with the client
                                     library and toolkit (user/gui/lib)
```

## Source layout

| Path | Contents |
|---|---|
| `user/gui/server/` | display server: `main.c` (input routing, menus, dock, clipboard, launcher, settings), `wm.c` (windows, configure exchange, decorations), `compose.c` (scene + cursor layer, scan-out), `keymap.c` |
| `user/gui/lib/` | client library (`client.c`), toolkit (`tk.c`), file dialogs (`dialogs.c`), POSIX-backed VFS calls for the 0.1 apps (`ufs.c`), text buffer, app helpers |
| `user/gui/common/` | shared by server and apps: TrueType text (`text.c`), theme and wallpaper, drawing widgets, protocol helpers |
| `user/gui/apps/*` | Terminal, Files, Notes (the editor), Settings, Welcome |
| `kernel/graphics/{rect,surface}.c` | drawing primitives, compiled into both the kernel (console, panic screen) and user space |
| `kernel/drivers/display.c`, `input_dev.c`, `kernel/core/local.c`, `memory/uvm.c` (shm) | the kernel side |
| `initramfs/system/keymaps/` | `us.kmap`, `us-intl.kmap` |

## Kernel interfaces

* **Shared memory:** `SYS_SHM_CREATE(size)` returns a descriptor;
  `mmap(MAP_SHARED)` maps it. Pages are allocated at creation, never
  copied on write, shared across `fork`. Limit 64 MiB per object.
* **Local sockets:** `SYS_SOCKETPAIR`, `SYS_LOCAL_LISTEN(name)`,
  `SYS_LOCAL_CONNECT(name)`, `SYS_ACCEPT`, `SYS_SENDMSG`/`SYS_RECVMSG`
  (message boundaries, up to 64 KiB and 8 descriptors per message). Each
  endpoint queues at most 256 KiB or 256 messages; senders block or get
  EAGAIN. `read`/`write`/`poll` work on them.
* **`/dev/display`** (root, one owner): `AURORA_DISP_INFO` (current mode,
  available modes), `AURORA_DISP_SET_MODE` (Bochs DISPI), `AURORA_DISP_ATTACH`
  (a shared-memory XRGB8888 buffer), `AURORA_DISP_PRESENT` (up to 32 damage
  rectangles, converted to the scan-out format). While no process owns it
  the kernel's diagnostic console draws on the screen.
* **`/dev/input`** (root, one owner): 16-byte records, key scan codes (set 1,
  `0x100|code` for `E0` prefixes) with press/release, mouse deltas, buttons
  and wheel (IntelliMouse 4-byte packets). `AURORA_INPUT_SET_LEDS`.
* **`/dev/ptmx`:** a pseudo-terminal whose master is the descriptor;
  `AURORA_TIOCOPENSLAVE` gives the slave, `AURORA_TIOCTAKEUNREAD` returns input
  a finished program left unread. `AURORA_SPAWN_SETSID` makes a spawned
  program a session leader with the pty as its controlling terminal.
* **`/dev/console`:** writes go to the kernel log (init and the server use it).
* **`SYS_POWER`** (restart, power off), **`SYS_KLOG`** (heap and storage
  counters), **`SYS_CPUINFO`**, **`SYS_PROCLIST`**, **`SYS_TEST_EVENT`**
  (test builds: `@@` markers).

## Display protocol (`user/gui/include/gui/proto.h`)

One local-socket message per protocol message, starting with
`{type, window}`. Pixels never travel in messages.

1. App: `C_HELLO` → server: `S_WELCOME` (screen size, work area, theme).
2. App: `C_CREATE` (size, minimum/maximum, flags, title) → server:
   `S_CONFIGURE(w, h, serial)` with the limits applied.
3. App allocates a shared buffer of that size, sends `C_ATTACH` with the
   descriptor, draws, and sends `C_COMMIT(buffer, ack_serial, damage)`.
   The window appears on its first commit.
4. The server composites from the committed buffer and sends `S_RELEASE`
   for the one it showed before. An app draws only into a buffer it holds,
   so there are always two: one on screen, one being drawn.
5. Resize, maximize and resolution changes send a new `S_CONFIGURE`; until
   the app commits a buffer of the new size (acknowledging the serial) the
   server shows the old buffer, clipped, with the window colour around it.

Input arrives as `S_KEY` (every press, repeats included), `S_TEXT`
(characters after the keymap, dead keys composed) and `S_MOUSE`
(down/up/move/wheel/leave, content coordinates, double clicks). The server
also carries the clipboard (`C_SET_CLIPBOARD`/`C_GET_CLIPBOARD`, UTF-8 text,
kept by the server), app launches (`C_LAUNCH`; apps are single-instance and
a running one gets `S_OPEN`), the theme, the resolution, the keymap and the
key-repeat settings (`C_GET_SETTINGS`/`S_SETTINGS`).

## Server details

* **Compositing:** a scene buffer (wallpaper, windows, menu bar, dock,
  menus) is recomposed only in damaged rectangles (at most 16, merged);
  the presented buffer is the scene plus the cursor. Frames are paced at
  most every 16 ms; cursor motion copies two small rectangles.
* **Decorations** are drawn by the server: title bar, close/minimize/
  maximize controls, shadow, border, resize grip (resizable windows only).
* **Focus and z-order:** click-to-focus; Alt+Tab (and Ctrl+Tab) bring the
  next window forward; Ctrl+W/M close or minimize; Ctrl+1..4 launch apps.
* **Keyboard:** layouts from `/system/keymaps/*.kmap` (US and
  US-International with dead keys and AltGr). Repeat delay and rate are
  configurable (Settings > Keyboard); Caps Lock drives the LED.
* **Resolution:** Settings > Display (or `display WxH` in the Terminal)
  changes the mode through `/dev/display`; every window is moved into the
  new work area, maximized and oversized ones are configured to fit, and
  apps get `S_SCREEN`.
* **Settings** persist in `/home/.display.conf` (theme, keymap, repeat).

## Text

`user/gui/common/text.c` rasterizes DejaVu Sans, Sans Bold and Sans Mono with
stb_truetype into a per-font, per-size glyph cache (512 entries), blends
coverage in linear light (sRGB → linear tables), applies pair kerning for the
proportional faces, and decodes UTF-8 (invalid bytes become U+FFFD). Layout
helpers measure, fit with an ellipsis, hit-test and word-wrap. If a font file
is missing, the 0.1 Spleen bitmap fonts are used (ASCII only).

## Toolkit and dialogs

`user/gui/lib/tk.c`: label, button, text field (UTF-8 editing, selection),
list (keyboard and wheel scrolling, double-click), scroll view, menu button;
a panel does hit testing, Tab focus order and mouse capture. The client
library supplies the event loop, timers and descriptor watches.
`dialogs.c` builds the open and save dialogs from it as sheets over the
app's window: folder browsing (Up, double-click or Enter), New Folder, a
name field for Save and an overwrite confirmation.

## Limits

* Software rendering only; no integer 2x scaling.
* At most 24 connected apps and 32 windows; apps are single-instance.
* Dialogs are sheets inside the app window, not separate windows.
* (0.7: one monitor, Latin text only, no input method; see 1.6 below.)

## 1.6: desktop and media

### Text

`user/gui/common/text.c` has two paths (D-1.6-2). Text without
right-to-left, joining, Indic, Thai or combining characters is drawn as in
0.7. Other text is laid out by the "complex text" section: UTF-8 is
decoded, bidi levels are resolved and the line reordered
(`user/gui/common/bidi.c`, UAX #9, D-1.6-4), the logical text is split
into runs of one level and one face, each run is shaped by HarfBuzz
(`hb_shape`, direction from the level, script guessed per run, the whole
string as context), and the runs are placed in visual order. Measuring,
caret placement (`text_offset`) and hit-testing (`text_index_at`) use
that layout, so the toolkit's text field edits Arabic and Hebrew; Notes'
monospaced grid draws a row with such text shaped as one run, while its
caret moves logically. A code point the font lacks comes from DejaVu
Sans, then from Noto Sans CJK JP (`/system/fonts/NotoSansCJKjp-Aurora.otf`,
subset at build time, D-1.6-3), scaled to the primary face's em; in the
monospaced face a wide character takes two cells (`text_cp_cells`).
`user/gui/common/fontcheck.c` validates a font before stb_truetype reads
it and each glyph before it is rasterized (D-1.6-12).

### Input method

Ctrl+Space turns the selected input method on and off (menu bar badge:
"A" off, "あ" on). The engine sits in the display server (`ime.c`,
`ime_kana.c`, D-1.6-5): letters become hiragana as they are typed, Space
converts the composition (dictionary words, then hiragana and katakana;
Space, Up/Down or a digit choose), Enter commits, Escape steps back,
Backspace edits. The composition window is drawn at the caret the
focused window reported (C_TEXT_CURSOR). Settings > Language selects the
engine (Direct or Japanese); the choice is saved in `/home/.display.conf`.

### Drag and drop

Drag a row in Files 6 px with the button down: the server shows the file
name at the pointer; releasing over a window delivers S_DROP to it
(D-1.6-6). Notes opens a dropped file (`text/uri-list`) or inserts
dropped text; Images opens a dropped image.

### Images

`/system/bin/viewer` (Images, Ctrl+5) shows PNG and JPEG files
(`user/gui/common/image.c`, stb_image 2.30 behind limits, D-1.6-11):
Left/Right go to the previous/next image of the folder, 1 shows actual
size, 0 fits, + and - zoom, Shift+arrows pan, Ctrl+O opens the file
dialog. Files and the Terminal's `open` send images there. Transparent
pixels are shown over flat grey.

### Several displays

With a virtio-gpu (`-vga none -device virtio-gpu-pci,max_outputs=2`) the
kernel drives its scan-outs (`kernel/drivers/virtio_gpu.c`, D-1.6-8) and
`/dev/display` presents the outputs side by side as one screen
(AURORA_DISP_OUTPUTS lists them). The menu bar, dock and the default
window area are on output 0; Ctrl+Alt+Left/Right moves the focused window
to another output; maximizing fills the window's output. Without a VGA
device there is no boot framebuffer, so the kernel console is on the
serial port only in that configuration.

### Keyboard and accessibility

Every core app works without a mouse (D-1.6-10): F10 opens the menu bar
(arrows, Enter, Escape); Ctrl+1..5 open or bring back Terminal, Files,
Notes, Settings and Images (restoring minimized windows); Alt+Tab cycles;
Ctrl+Alt+Up maximizes; Ctrl+W/M close and minimize. In the toolkit, Tab
and Shift+Tab move the focus, Enter and Space activate buttons and open
menu buttons, arrows move in lists and menus. Files: Tab between the list
and Locations, Enter opens, Backspace goes up, F5 refreshes. Settings:
Ctrl+PgUp/PgDn switch pages (Left/Right when no control uses them); on
Appearance, Tab moves between the theme cards and Enter applies.

The high-contrast theme (Settings > Appearance or > Accessibility, or
`theme contrast`) is black, white and yellow with an opaque menu bar and
dock and solid yellow focus rings. The protocol's theme byte carries the
mode: 0 light, 1 dark, 2 high contrast.

Accessibility tree (D-1.6-9): a client sends C_A11Y_QUERY; the server asks
each window's app (S_A11Y_QUERY), which answers with nodes in pre-order
(`struct a11y_node`: role, depth, state, rectangle, name, value); the
toolkit describes its widgets (`tk_a11y`), apps their drawn controls, file
dialogs themselves. `a11y` in the Terminal prints every window's tree
(`a11y -f`: the focused window only).

### Protocol additions (`gui/proto.h`, values appended)

| Message | Purpose |
|---|---|
| C_TEXT_CURSOR (m_rect) | caret position, for the composition window |
| C_DRAG_START (m_drag + data) / S_DROP (m_drop + data) / S_DRAG_END | drag and drop |
| C_A11Y_QUERY / S_A11Y_QUERY / C_A11Y_TREE / S_A11Y_TREE | accessibility trees |
| C_SET_IME (m_name) | select the input method |
| m_settings: `ime`, `imes[4]`, `nimes`, `noutputs`; theme byte 0/1/2 | settings |


## On-screen keyboard (branch `feature-osk`, D-OSK-1..7)

`user/gui/server/osk.c` draws a US-style keyboard (layout labels from the
loaded keymap) at the bottom of the primary output, above the dock, and
feeds its key presses into `handle_key()` as scan codes, so apps receive
ordinary `S_KEY`/`S_TEXT` events and shortcuts work. It is not a window
and never takes the focus. The work area ends above it (`wm_work_area`),
and windows are refitted when it appears (`wm_screen_changed`, `S_SCREEN`).
Shown automatically while no physical key has been seen since boot
(`AURORA_INPUT_KEYS_SEEN`), or by the menu-bar button, the Aurora menu's
last item and Settings > Keyboard (`C_SET_OSK`, mode kept as `osk=` in
`/home/.display.conf`). Shift, Ctrl, Alt and AltGr are sticky (latch,
lock, release). The boot passphrase prompt has its own kernel keypad
(`kernel/drivers/bootpad.c`). Protocol additions: `C_SET_OSK = 60`
(`struct m_op`: 0 auto, 1 always, 2 off, 3 show, 4 hide) and
`osk_mode`, `osk_visible`, `osk_keyboard_seen` at the end of
`struct m_settings`.


## 2.4: desktop and apps

### Window management

* **Virtual desktops** (D-2.4-1): four; Ctrl+Alt+1..4 switch, Ctrl+Alt+
  Shift+1..4 move the focused window, the squares in the menu bar show and
  switch them. Focusing a window elsewhere (dock, Ctrl+1..5, Apps menu)
  switches to its desktop. Alt+Tab stays on the current one.
* **Snapping and tiling** (D-2.4-2): Ctrl+Alt+Left/Right (one output) snap
  to a half of the work area, Ctrl+Alt+Down gives back the old size; a
  title drag to the left/right screen edge snaps, to the top maximizes;
  Ctrl+Alt+T tiles the desktop's windows. The application menu (F10, Right)
  has the same commands.
* **Notification centre** (D-2.4-3, `user/gui/server/notify.c`): apps call
  `ui_notify(title, body)` (`C_NOTIFY`); a banner shows for 5 s, the bell
  in the menu bar (or Ctrl+Alt+N) opens the list: Up/Down, Delete, Shift+
  Delete, Escape. `notify TITLE [BODY]` posts from the Terminal.
* **Apps menu** (F10 then Left, or the "Apps" title): every app; Ctrl+Alt+
  Space opens Search, Ctrl+Alt+S the screen reader.

### Search (D-2.4-4, D-2.4-5)

`/dev/fsevents` reports file changes; `indexd` (one per session, as the
user) indexes the names the user can see and answers on `search.<uid>`.
The Search window lists matches as you type; Enter opens the file with
the app for its kind (`app_for_path`: folders in Files, PNG/JPEG in
Images, WAV in Music, C/Python/Lua/shell/Markdown/JSON in Code, the rest in
Notes). From the shell: `indexd query TEXT`, `indexd stats`.

### Files

Space previews the selected file in a panel over the list (images scaled
to fit, the start of a text file, size and modification date); Up/Down
move on, Escape closes. Locations > Snapshots lists the PFS snapshots of
/home; Enter mounts one read-only and opens it (root; others are told to
ask an administrator, D-2.4-6).

### New apps (all on the Apps menu, all keyboard-driven)

| App | Program | Keys |
|---|---|---|
| Calculator | `calculator` | type the expression; Enter or = evaluates; Escape clears; Backspace; arrows + Space press buttons; Ctrl+C copies |
| System Monitor | `monitor` | Up/Down/PgUp/PgDn select a process, S sort (CPU time, memory, PID), Delete sends SIGTERM, P pauses |
| Music | `music` | Up/Down, Enter plays, Space pause/resume, N next, B previous, X stop; WAV 48 kHz in /system/share/music and ~/Music |
| Code | `code` | as Notes (Ctrl+N/O/S, selection, clipboard) plus syntax colours (C, Python, Lua, shell), line numbers, auto-indent; Ctrl+P prints |
| Mail | `mail` | account form (Tab, Enter); inbox Up/Down, Enter, Ctrl+N, F5, F2; message Ctrl+R, Escape; new message Tab, Ctrl+Enter sends, Escape |
| Images | `viewer` (1.6) | Left/Right, 1, 0, +/-, Shift+arrows, Ctrl+O |
| Search | `search` | type, Down/Tab to the results, Enter opens, Escape |

Mail speaks IMAPS and SMTPS (implicit TLS, BearSSL) and trusts
`/system/etc/cacert.pem` plus `~/.mail-ca.pem` (D-2.4-9); the account is
`~/.mailrc` (mode 0600).

### Terminal tabs

Ctrl+T opens a tab in the current folder, Ctrl+PgUp/PgDn switch, Ctrl+W or
`exit` closes the current tab (the window with the last). Each tab has its
own scrollback, history, folder, pty and programs; programs in other tabs
keep running.

### Printing (D-2.4-12)

`lp -s ipp://host[:port]/path` chooses the printer (`~/.printer`), `lp
FILE...` prints, Ctrl+P in Notes and Code prints the text as it is. IPP/1.1
Print-Job over HTTP; the printer renders the document.

### Languages (D-2.4-8)

Settings > Language > Region: English (US), English (UK), Deutsch
(`~/.locale`). Numbers and dates follow it (separators, date order, 12/24
hours; UTC). The menu bar follows within a second, apps when they start.
Catalogs: `/system/share/locale/<lang>.cat` from `tools/locale_cat.py`.

### Crash reports (D-2.4-10)

A program that dies of SIGSEGV, SIGILL, SIGFPE, SIGBUS, SIGTRAP, SIGABRT or
SIGSYS gets a report in `~/CrashReports/` with its backtrace symbolized
from `/system/symbols/<program>.sym`, and a notification.

### Screen reader (D-2.4-11)

Ctrl+Alt+S starts and stops it. It says the focused window, then the
focused control of that window (name, role, value, state) after each key,
menu items as F10 moves, notifications and desktop switches. There is no
speech synthesizer: utterances are lines in `~/.speech.log`.

### Protocol additions (2.4, `PROTO_MINOR` 2)

`C_NOTIFY = 40` (`m_notify`), `C_A11Y_WATCH = 41` (`m_op`),
`S_A11Y_EVENT = 100` (`m_a11y_event`); docs/abi/display-protocol.md.
