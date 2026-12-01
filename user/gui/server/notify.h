#ifndef AURORA_NOTIFY_H
#define AURORA_NOTIFY_H
/* 2.4: the notification centre (notify.c). */
#include "server.h"

void notify_post(const char *app, const char *title, const char *body);
void notify_toggle(void);
bool notify_panel_open(void);
int notify_count(void);
int notify_unread(void);
bool notify_key(const struct key_event *e);   /* true: the open centre used the key */
bool notify_press(int32_t x, int32_t y);      /* true: the click was inside the centre */
void notify_tick(uint64_t now);
void notify_paint(struct surface *s);
void notify_paint_bell(struct surface *s, struct rect r);

#endif
