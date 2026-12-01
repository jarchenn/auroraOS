#ifndef AURORA_BOOTPAD_H
#define AURORA_BOOTPAD_H
/* D-OSK-6: an on-screen keypad for the boot passphrase prompt (1.7's
 * encrypted /home, fs/crypt_boot.c). The prompt runs in the kernel before
 * the display server, on the framebuffer console, so the display server's
 * on-screen keyboard cannot help there; and a Bluetooth keyboard cannot
 * type there either (its stack starts later). The keypad is drawn at the
 * bottom of the screen with its own mouse cursor; PS/2 and USB mice move
 * it, a click on a key gives the character. A physical keyboard still
 * works at the same time. */
#include "types.h"

/* Draws the keypad (if there is a framebuffer) and keeps the console
 * above it. */
void bootpad_open(void);
/* Erases it and gives the console its full height back. */
void bootpad_close(void);
/* Redraws after the console wrote over the screen (it wraps to the top). */
void bootpad_redraw(void);
/* One pointer report (screen-oriented deltas, buttons bit 0 = left).
 * Returns a character when a key was clicked: printable ASCII, '\n'
 * (Enter) or '\b' (Backspace); 0 otherwise. */
char bootpad_pointer(int32_t dx, int32_t dy, uint8_t buttons);

#endif
