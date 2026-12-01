#ifndef AURORA_SERVER_OSK_H
#define AURORA_SERVER_OSK_H
/* On-screen keyboard (D-OSK-1..6). Part of the display server, like the
 * menu bar and the input method's composition window: it is drawn by the
 * compositor above the windows, is not a window, never takes the focus,
 * and its key presses enter the server's normal key path (handle_key)
 * as scan codes of the loaded layout, exactly like a physical keyboard's.
 * Only the server's own pointer (from /dev/input) can press its keys; no
 * client message can type through it.
 *
 * Shown automatically ("auto" mode) while no physical keyboard has sent a
 * key since boot (AURORA_INPUT_KEYS_SEEN), on the login screen and in the
 * session that follows; "on" always, "off" never on its own. The menu bar
 * button and the Aurora menu show or hide it at any time (until the next
 * boot). Windows are kept above it: the work area ends at its top edge. */
#include "server.h"

enum osk_mode { OSK_AUTO = 0, OSK_ON, OSK_OFF };

/* Setup and policy (main.c calls these). */
void osk_init(bool keyboard_seen);
void osk_set_mode(int mode);              /* persisted by main.c */
int osk_mode(void);
const char *osk_mode_name(int mode);      /* "auto", "on", "off" */
int osk_mode_from_name(const char *name); /* -1 if unknown */
void osk_show(bool on);                   /* the user's choice until the next boot */
void osk_toggle(void);
void osk_keyboard_seen(void);             /* a physical key arrived */
bool osk_keyboard_was_seen(void);
void osk_session(bool active, bool autologin);
void osk_layout(void);                    /* after a mode or session change */
void osk_keys_changed(void);              /* modifier or layout change: relabel */

bool osk_visible(void);
struct rect osk_rect(void);               /* empty while hidden */

/* Pointer (main.c's handle_press / handle_release / handle_motion). */
bool osk_contains(int32_t x, int32_t y);
bool osk_press(int32_t x, int32_t y);     /* true: the OSK took the press */
bool osk_captured(void);                  /* a press on the OSK is in progress */
void osk_release(int32_t x, int32_t y);

void osk_paint(struct surface *s);

/* Provided by main.c. */
void osk_inject(uint16_t scancode, bool pressed); /* into handle_key */
void osk_visibility_changed(void);                /* work area moved */
void osk_after_key(void);                         /* keep the focused window clear */

#endif
