#ifndef AURORA_CONSOLE_H
#define AURORA_CONSOLE_H
#include "types.h"

/* Framebuffer diagnostic console used during early boot and for panics.
 * Draws directly to the framebuffer, never allocates. */
void console_init(void);
void console_write(const char *s);
/* D-OSK-6: keeps the bottom px of the screen for the boot passphrase
 * keypad (0 = the whole screen again); the console wraps above it. */
void console_reserve_bottom(int32_t px);
/* Clears the screen to the panic colour scheme and resets the cursor. */
void console_begin_panic(void);

#endif
