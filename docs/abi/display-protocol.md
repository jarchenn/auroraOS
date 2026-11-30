# Display-server protocol 1.0

Definition: `user/gui/include/gui/proto.h` (`PROTO_VERSION` = `0x100`).
Frozen layout: `tests/abi/proto-1.0.h`. Design background:
[../desktop.md](../desktop.md) and decisions D-0.7-*, D-1.6-6/9, D-1.3-5;
versioning: D-1.0-23. Exercised message by message by `abitest -g`
(`make conformance`).

## Transport

Apps connect to the local message socket `system.display`
(`SYS_LOCAL_CONNECT`; sandboxed processes need `AURORA_SB_DISPLAY`). Each
protocol message is exactly one local-socket message (message boundaries
are kept, at most `PROTO_MAX_MSG` = 65,536 bytes, up to 8 descriptors).
Pixels never travel in messages: window content lives in shared-memory
buffers (`SYS_SHM_CREATE`, mapped `MAP_SHARED`) whose descriptors ride
along with `C_ATTACH`.

## Header and versioning

Every message starts with

| Offset | Field | |
|---|---|---|
| 0 | `uint16 type` | `enum msg_type` |
| 2 | `uint16 version` | `PROTO_VERSION`: `(major << 8) \| minor`; 1.0 = `0x100` |
| 4 | `uint32 win` | the app's own window id, 0 = none |

followed by the type's payload. Rules (1.0b):

* A receiver drops a message whose major version (`version >> 8`) is not
  `PROTO_MAJOR` (1). The server answers such a message with `S_ERROR`
  (`m_name` "version") and logs `@@PROTO_DROP` in test builds; clients
  ignore it. Messages from before 1.0 carried 0 there and are dropped.
* 1.x raises the minor number when it adds message types or appends fields
  to a payload. Receivers ignore message types they do not know, accept a
  payload longer than the structure they know (and ignore the rest), and
  must accept a payload of the 1.0 length for every 1.0 message (the
  frozen sizes in `proto-1.0.h`); fields appended later read as zero when
  absent.
* Payload layouts, type numbers and the meaning of every field are frozen.

## Messages

App to server (`C_*`, numbered from 1):

| Type | Payload | Meaning / answer |
|---|---|---|
| `C_HELLO` (1) | `m_hello` (version, app id, pid, name) | first message; answered with `S_WELCOME` |
| `C_CREATE` | `m_create` (size, limits, flags, title) | new window with the app's id `win`; answered with `S_CONFIGURE` |
| `C_DESTROY` | - | closes window `win` |
| `C_ATTACH` | `m_attach` + 1 descriptor | a shared-memory buffer (id, size, stride in pixels, XRGB8888) |
| `C_COMMIT` | `m_commit` | show buffer, damage rectangles (0 = all), last `CONFIGURE` serial handled |
| `C_SET_TITLE` | `m_title` | |
| `C_WINDOW_OP` | `m_op` | `OP_MINIMIZE`, `OP_MAXIMIZE` (toggle), `OP_CLOSE`, `OP_FOCUS`, `OP_RESTORE` |
| `C_SET_CLIPBOARD` | `m_clip` + data | the clipboard (MIME type, at most `CLIP_MAX` bytes) |
| `C_GET_CLIPBOARD` | `m_clip` (MIME only) | answered with `S_CLIPBOARD` |
| `C_LAUNCH` | `m_launch` | start a program in `/system/bin` with one argument; a running single-instance app gets `S_OPEN` instead |
| `C_SET_THEME` | `m_theme` | 0 light, 1 dark, 2 high contrast; `S_THEME` to every client |
| `C_SET_MODE` | `m_size` | display mode; `S_SCREEN` to every client when it changed |
| `C_SET_KEYMAP` | `m_name` | keyboard layout; `S_SETTINGS` to every client |
| `C_SET_REPEAT` | `m_repeat` | key repeat; `S_SETTINGS` to every client |
| `C_GET_SETTINGS` | - | answered with `S_SETTINGS` |
| `C_POWER` | `m_op` | 1 restart, 2 power off, 3 suspend; other values do nothing |
| `C_TEXT_CURSOR` | `m_rect` | caret position (input-method placement) |
| `C_DRAG_START` | `m_drag` + data | start a drag while the app holds the pointer button; the app gets `S_DRAG_END`, the target `S_DROP` |
| `C_A11Y_QUERY` | `m_a11y_query` | accessibility trees of one window or all; answered with `S_A11Y_TREE` per window |
| `C_A11Y_TREE` | `m_a11y_tree` + nodes | an app's answer to `S_A11Y_QUERY` |
| `C_SET_IME` | `m_name` | input-method engine (`direct`, `kana`); any engine but `direct` also turns the input method on |
| `C_LOGIN` | `m_login` | the login screen only; answered with `S_LOGIN_RESULT` (refused while a session runs) |
| `C_NOTIFY` (40, 2.4, minor 2) | `m_notify` | post to the notification centre: app, title, body (UTF-8); `flags` and `spare` zero |
| `C_A11Y_WATCH` (41, 2.4) | `m_op` | `op` 1: send this client `S_A11Y_EVENT`s (a screen reader), 0: stop |

Server to app (`S_*`, numbered from 64):

| Type | Payload | Meaning |
|---|---|---|
| `S_WELCOME` (64) | `m_welcome` | protocol version, screen size, work area, theme |
| `S_CONFIGURE` | `m_configure` | new content size and state; attach buffers of that size, commit with its serial |
| `S_CLOSE_REQUEST` | - | the user asked to close window `win` (Ctrl+W, the close button) |
| `S_FOCUS` | `m_focus` | keyboard focus gained or lost |
| `S_KEY` | `m_key` | every key press and release (key code, scan code, modifiers, repeat) |
| `S_TEXT` | `m_text` | UTF-8 text the keymap or input method produced |
| `S_MOUSE` | `m_mouse` | down, up, move, wheel, leave (content coordinates, click count) |
| `S_RELEASE` | `m_release` | the server no longer reads a buffer |
| `S_CLIPBOARD` | `m_clip` + data | answer to `C_GET_CLIPBOARD` |
| `S_THEME` | `m_theme` | theme changed |
| `S_SCREEN` | `m_screen` | screen size, work area, mode generation |
| `S_SETTINGS` | `m_settings` | keymaps, repeat, modes, theme, input methods, outputs |
| `S_ERROR` | `m_name` | what was refused (`version`, a program that could not start, ...) |
| `S_OPEN` | `m_launch` | a launch for this single-instance app |
| `S_DROP` | `m_drop` + data | something was dropped on window `win` |
| `S_DRAG_END` | `m_drag_end` | the drag this app started is over (dropped or not) |
| `S_A11Y_QUERY` | `m_a11y_query` | describe window `win` (answer `C_A11Y_TREE`) |
| `S_A11Y_TREE` | `m_a11y_tree` + nodes | a forwarded answer to this app's `C_A11Y_QUERY` |
| `S_LOGIN_RESULT` | `m_login_result` | answer to `C_LOGIN` |
| `S_A11Y_EVENT` (100, 2.4) | `m_a11y_event` | to `C_A11Y_WATCH` clients: `A11Y_EV_FOCUS` (text = window title), `_KEY` (a key went to the focused window), `_NOTIFY` ("title: body"), `_MENU` (selected item), `_DESK` ("Desktop N"), `_QUIT` |

2.4 values are fixed (like `C_SET_OSK = 60`) so that messages other
branches append to the enums cannot move them (D-2.4-3).

## Surfaces

A window's content is a buffer the app attaches (`C_ATTACH`: id, width,
height, stride in pixels; pixel format XRGB8888, little-endian 32-bit).
The app draws only into a buffer it holds: after `C_COMMIT` of buffer B
the server reads B until it sends `S_RELEASE` for it (which it does when
another buffer is committed). Resizing: the server sends `S_CONFIGURE(w, h,
serial)`; until the app commits a buffer of that size with `ack_serial` =
serial the server keeps showing the old one. Decorations are the server's.

## Clipboard and drag and drop

One clipboard, one MIME type per content (`text/plain;charset=utf-8` in
the 1.0 apps), at most `CLIP_MAX` (60,000) bytes. Drag payloads are at
most `DRAG_MAX` (4,096) bytes, `text/uri-list` (absolute paths, one per
line) or `text/plain;charset=utf-8`.

## Display device

The server is the only opener of `/dev/display` and `/dev/input`
([devices.md](devices.md)); apps never touch them.
