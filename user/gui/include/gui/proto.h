#ifndef AURORA_GUI_PROTO_H
#define AURORA_GUI_PROTO_H
/* Display protocol (0.7a). Apps connect to the local socket
 * DISPLAY_SOCKET; every message is one local-socket message starting with
 * struct msg_hdr. Pixels never travel in messages: a window's content lives
 * in shared-memory buffers the app attaches (the descriptor rides along
 * with ATTACH). The handoff is explicit:
 *
 *   app draws into a free buffer -> COMMIT(buffer, damage)
 *   server composites from that buffer and sends RELEASE for the one it
 *   showed before; the app may draw into a buffer only while it holds it.
 *
 * Resizing is a configure/redraw/acknowledge exchange: the server sends
 * CONFIGURE(w, h, serial); the app attaches buffers of that size, draws and
 * commits with ack_serial = serial. Until then the server keeps showing the
 * old buffer (clipped, the rest filled with the window background).
 *
 * Decorations (title bar, controls, shadow, border) are drawn by the server.
 * Keys arrive twice by design: KEY events for every press/release (shortcuts,
 * navigation) and TEXT events with the characters the keymap produced
 * (dead keys already composed), so an input method can sit in between later. */
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define DISPLAY_SOCKET "system.display"
/* 1.0b: every message carries the protocol version in its header
 * (msg_hdr.version = PROTO_VERSION). The major number changes only when
 * an existing message changes meaning or layout (not in 1.x); the minor
 * number counts additions (new message types, fields appended to a
 * payload). Receivers drop a message whose major number is not
 * PROTO_MAJOR (the server answers S_ERROR "version"), ignore message
 * types they do not know, and accept payloads longer than the structure
 * they know. Messages from before 1.0 have version 0 and are dropped.
 * docs/abi/display-protocol.md is the reference. */
#define PROTO_MAJOR 1
#define PROTO_MINOR 2 /* 1.1: C_SET_OSK, the m_settings_osk appendix; 2.4 (minor 2): C_NOTIFY, a11y events */
#define PROTO_VERSION ((PROTO_MAJOR << 8) | PROTO_MINOR)
#define PROTO_VERSION_MAJOR(v) ((unsigned)(v) >> 8)
#define PROTO_MAX_MSG 65536
#define CLIP_MAX 60000 /* clipboard payload per message */

enum msg_type {
    /* app -> server */
    C_HELLO = 1,
    C_CREATE,        /* struct m_create */
    C_DESTROY,
    C_ATTACH,        /* struct m_attach + 1 descriptor */
    C_COMMIT,        /* struct m_commit */
    C_SET_TITLE,     /* struct m_title */
    C_WINDOW_OP,     /* struct m_op: minimize, maximize, close, focus */
    C_SET_CLIPBOARD, /* struct m_clip + data */
    C_GET_CLIPBOARD, /* struct m_clip (mime only) */
    C_LAUNCH,        /* struct m_launch */
    C_SET_THEME,     /* struct m_theme */
    C_SET_MODE,      /* struct m_size */
    C_SET_KEYMAP,    /* struct m_name */
    C_SET_REPEAT,    /* struct m_repeat */
    C_GET_SETTINGS,
    C_POWER,         /* struct m_op (op = 1 restart, 2 power off) */
    /* 1.6 */
    C_TEXT_CURSOR,   /* struct m_rect: caret in content coordinates (input method placement) */
    C_DRAG_START,    /* struct m_drag + data: start dragging from the window holding the pointer */
    C_A11Y_QUERY,    /* struct m_a11y_query: ask for accessibility trees (any client) */
    C_A11Y_TREE,     /* struct m_a11y_tree + nodes: an app's reply to S_A11Y_QUERY */
    C_SET_IME,       /* struct m_name: input method engine ("direct", "kana") */
    C_LOGIN,         /* 1.3: struct m_login (the login screen; refused while a session runs) */
    /* OSK: a fixed value, clear of the ones later releases append above */
    C_SET_OSK = 60,  /* struct m_op: 0 auto, 1 on, 2 off (remembered); 3 show, 4 hide (until boot) */
    /* 2.4: fixed values too (other branches append above) */
    C_NOTIFY = 40,   /* struct m_notify: post to the notification centre */
    C_A11Y_WATCH = 41, /* struct m_op: 1 = send this client S_A11Y_EVENT (screen readers), 0 = stop */

    /* server -> app */
    S_WELCOME = 64,  /* struct m_welcome */
    S_CONFIGURE,     /* struct m_configure */
    S_CLOSE_REQUEST,
    S_FOCUS,         /* struct m_focus */
    S_KEY,           /* struct m_key */
    S_TEXT,          /* struct m_text */
    S_MOUSE,         /* struct m_mouse */
    S_RELEASE,       /* struct m_release */
    S_CLIPBOARD,     /* struct m_clip + data (reply to C_GET_CLIPBOARD) */
    S_THEME,         /* struct m_theme */
    S_SCREEN,        /* struct m_screen */
    S_SETTINGS,      /* struct m_settings (reply to C_GET_SETTINGS, and on change) */
    S_ERROR,         /* struct m_name: what was refused */
    S_OPEN,          /* struct m_launch: a launch for a single-instance app that is running */
    /* 1.6 */
    S_DROP,          /* struct m_drop + data: something was dropped on the window */
    S_DRAG_END,      /* struct m_drag_end: the drag this app started is over */
    S_A11Y_QUERY,    /* struct m_a11y_query: describe the window (reply C_A11Y_TREE) */
    S_A11Y_TREE,     /* struct m_a11y_tree + nodes: forwarded reply to a C_A11Y_QUERY */
    S_LOGIN_RESULT,  /* 1.3: struct m_login_result (reply to C_LOGIN) */
    S_A11Y_EVENT = 100, /* 2.4: struct m_a11y_event, to C_A11Y_WATCH clients */
};

struct msg_hdr {
    uint16_t type;
    uint16_t version; /* PROTO_VERSION (1.0b; was reserved, 0) */
    uint32_t win;     /* the app's window id (0 = none) */
};

#define WINF_RESIZABLE 1u
#define WINF_DIALOG 2u     /* centred, not counted for the dock indicator */

struct m_hello {
    uint32_t version;
    int32_t app;           /* enum app_id */
    int32_t pid;
    char name[32];
};
struct m_welcome {
    uint32_t version;
    int32_t screen_w, screen_h;
    struct { int32_t x, y, w, h; } work;
    uint8_t dark;
    uint8_t reserved[3];
};
struct m_create {
    int32_t w, h;          /* content size */
    int32_t min_w, min_h, max_w, max_h; /* 0 = no limit */
    uint32_t flags;
    char title[64];
};
struct m_attach {
    uint32_t buffer;       /* app-chosen id */
    uint32_t w, h, stride; /* stride in pixels */
};
#define COMMIT_RECTS 16
struct m_commit {
    uint32_t buffer;
    uint32_t ack_serial;   /* last CONFIGURE handled (0 if none) */
    uint32_t n;            /* damage rectangles in content coordinates; 0 = all */
    uint32_t reserved;
    struct { int32_t x, y, w, h; } r[COMMIT_RECTS];
};
struct m_release {
    uint32_t buffer;
};
struct m_title {
    char title[64];
};
enum win_op { OP_MINIMIZE = 1, OP_MAXIMIZE, OP_CLOSE, OP_FOCUS, OP_RESTORE };
struct m_op {
    uint32_t op;
};
enum win_state_proto { WS_NORMAL = 0, WS_MINIMIZED, WS_MAXIMIZED };
struct m_configure {
    int32_t w, h;
    uint32_t serial;
    uint32_t state;
};
struct m_focus {
    uint8_t focused;
};
struct m_key {
    uint16_t key;          /* enum keycode (gui/keys.h) */
    uint16_t scancode;
    uint8_t ascii;         /* the unmodified-layout ASCII character for KEY_CHAR, or 0 */
    uint8_t mods;          /* MOD_* */
    uint8_t pressed;
    uint8_t repeat;
};
struct m_text {
    char utf8[16];         /* NUL-terminated */
};
enum mouse_kind { MK_DOWN = 1, MK_UP, MK_MOVE, MK_WHEEL, MK_LEAVE };
struct m_mouse {
    int32_t x, y;          /* content coordinates */
    uint8_t kind;
    uint8_t buttons;
    uint8_t clicks;
    int8_t wheel;          /* + = up */
};
struct m_clip {
    char mime[32];         /* "text/plain;charset=utf-8" */
    uint32_t len;
    /* followed by len bytes */
};
struct m_launch {
    char program[32];      /* name in /system/bin */
    char arg[200];         /* one argument, may be empty */
};
struct m_theme {
    uint8_t dark;          /* 1.6: enum theme_mode (0 light, 1 dark, 2 high contrast) */
};
struct m_size {
    int32_t w, h;
};
struct m_screen {
    int32_t w, h;
    struct { int32_t x, y, w, h; } work;
    uint32_t generation;
};
struct m_name {
    char name[32];
};
struct m_repeat {
    uint32_t delay_ms, rate_hz; /* rate 0 = no repeat */
};
#define SETTINGS_MODES 16
struct m_settings {
    char keymap[32];
    char keymaps[8][32];   /* available layouts */
    uint32_t nkeymaps;
    uint32_t delay_ms, rate_hz;
    int32_t screen_w, screen_h;
    uint32_t can_set_mode, nmodes;
    struct { int32_t w, h; } modes[SETTINGS_MODES];
    uint8_t dark;          /* enum theme_mode */
    uint8_t reserved[3];
    /* 1.6 */
    char ime[32];          /* active input method engine */
    char imes[4][32];      /* available engines */
    uint32_t nimes;
    uint32_t noutputs;     /* displays */
};
/* proto 1.1 (OSK): appended to the S_SETTINGS payload after struct
 * m_settings (frozen at 1.0); all zero when a sender omits it */
struct m_settings_osk {
    uint8_t mode;          /* 0 auto, 1 on, 2 off */
    uint8_t visible;
    uint8_t keyboard_seen; /* a physical keyboard sent a key since boot */
    uint8_t reserved;
    uint32_t spare[3];
};

/* ---- 1.6 --------------------------------------------------------------------- */
struct m_rect {
    int32_t x, y, w, h;
};

/* Drag and drop: one payload per drag, offered in one MIME type.
 * "text/uri-list" carries absolute paths ("/home/notes/a.txt
"),
 * "text/plain;charset=utf-8" carries text. */
#define DRAG_MAX 4096
struct m_drag {
    char mime[32];
    char label[64];        /* shown next to the pointer while dragging */
    uint32_t len;          /* followed by len bytes */
};
struct m_drop {
    int32_t x, y;          /* content coordinates of the drop */
    char mime[32];
    uint32_t len;          /* followed by len bytes */
};
struct m_drag_end {
    uint8_t dropped;       /* 1 if a window took it */
    uint8_t reserved[3];
};

/* Accessibility (D-1.6-9): an app answers S_A11Y_QUERY with its window's
 * tree in pre-order; depth gives the structure. */
enum a11y_role {
    A11Y_WINDOW = 1, A11Y_LABEL, A11Y_BUTTON, A11Y_TEXT_FIELD, A11Y_LIST, A11Y_LIST_ITEM, A11Y_MENU_BUTTON,
    A11Y_PANE, A11Y_TEXT_AREA, A11Y_TAB, A11Y_IMAGE, A11Y_TERMINAL, A11Y_DIALOG, A11Y_NROLES
};
#define A11Y_FOCUSED 1u
#define A11Y_DISABLED 2u
#define A11Y_SELECTED 4u
#define A11Y_MAX_NODES 120
struct a11y_node {
    uint8_t role;          /* enum a11y_role */
    uint8_t depth;
    uint8_t state;         /* A11Y_* */
    uint8_t reserved;
    int32_t x, y, w, h;    /* content coordinates */
    char name[64];         /* accessible name (UTF-8) */
    char value[64];        /* current value: field text, selected item */
};
struct m_a11y_query {
    uint32_t window;       /* server window id, 0 = every window */
    uint32_t serial;
};
struct m_a11y_tree {
    uint32_t serial;
    uint32_t window;       /* server window id (filled in by the server) */
    uint32_t count;        /* followed by count struct a11y_node */
    char app[32];
};

/* 1.3: the login screen asks the server (root) to check a password with
 * the kernel (SYS_AUTH login) and start the session; with `create` the
 * first account is made first (only when no account can log in yet). */
struct m_login {
    char user[32];
    char password[128];
    uint32_t create;
    uint32_t reserved;
};
struct m_login_result {
    int32_t ok;
    int32_t err;           /* errno: EACCES wrong password, EAGAIN rate limited */
    char message[96];
};
/* 2.4: a notification (C_NOTIFY). Text is UTF-8, NUL-terminated. */
struct m_notify {
    char app[32];          /* who posts it (shown above the title) */
    char title[64];
    char body[160];
    uint32_t flags;        /* 0 */
    uint32_t spare[3];
};

/* 2.4: what changed, for a screen reader; it asks for the focused
 * window's tree (C_A11Y_QUERY) to say more. */
enum a11y_event_kind {
    A11Y_EV_FOCUS = 1,     /* another window has the focus: text = its title ("" = none) */
    A11Y_EV_KEY,           /* a key went to the focused window (its focus may have moved) */
    A11Y_EV_NOTIFY,        /* a notification: text = "title: body" */
    A11Y_EV_MENU,          /* a menu item is selected: text = its label */
    A11Y_EV_DESK,          /* text = "Desktop N" */
    A11Y_EV_QUIT,          /* the user turned the screen reader off (Ctrl+Alt+S) */
};
struct m_a11y_event {
    uint32_t kind;         /* enum a11y_event_kind */
    uint32_t window;       /* server window id, 0 = none */
    char app[32];
    char text[160];
    uint32_t spare[2];
};

/* Helpers (common/proto.c). send: -1 on error (peer gone). */
int proto_send(int fd, uint16_t type, uint32_t win, const void *payload, size_t len, const int *fds, unsigned nfds);
/* Receives one message into buf (>= PROTO_MAX_MSG); returns its length
 * (0 = peer closed, -1 = error/would block). Received descriptors land in
 * fds (room *nfds). */
long proto_recv(int fd, void *buf, size_t cap, int *fds, unsigned *nfds, bool nonblock);

#endif
