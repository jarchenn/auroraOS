#ifndef AURORA_SERVER_IME_H
#define AURORA_SERVER_IME_H
/* 1.6: the input-method framework (D-1.6-5). It sits in the display
 * server between the keymap and the S_TEXT events: an engine sees every
 * key press while it is on, keeps a composition (pre-edit) that the server
 * draws at the focused window's text caret, and commits finished text,
 * which reaches the app as ordinary S_TEXT events. Apps need no change;
 * a C_TEXT_CURSOR hint only places the composition window.
 *
 * Engines: "direct" (no composition) and "kana" (romaji to hiragana /
 * katakana with dictionary conversion to kanji, ime_kana.c). Ctrl+Space
 * turns the selected engine on and off. */
#include "server.h"

struct ime_engine {
    const char *name;    /* "kana" */
    const char *label;   /* human-readable */
    const char *badge;   /* menu bar indicator while on (UTF-8) */
    void (*reset)(void);
    /* Returns true if the engine consumed the key. */
    bool (*key)(const struct key_out *o);
    /* The composition: text, and the candidate list (may be empty). */
    const char *(*preedit)(void);
    int (*candidates)(const char **out, int max, int *selected);
};

/* Engine side. */
void ime_commit(const char *utf8);   /* finished text for the focused window */
void ime_changed(void);              /* the composition changed: redraw */

/* Server side (main.c). */
void ime_init(void);
bool ime_select(const char *name);   /* "direct" or an engine name; false if unknown */
const char *ime_selected(void);
int ime_list(char names[][32], int max);
bool ime_on(void);
void ime_toggle(void);
bool ime_key(const struct key_out *o);   /* true = consumed */
void ime_focus_changed(void);            /* commits any composition to the old window */
void ime_set_caret(struct rect screen);  /* where the caret is on screen */
struct rect ime_rect(void);              /* area the composition window covers (for damage) */
void ime_paint(struct surface *s);
const char *ime_badge(void);

/* Provided by main.c: deliver committed text to the focused window. */
void ime_deliver(const char *utf8);

extern const struct ime_engine ime_kana;

#endif
