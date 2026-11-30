#ifndef AURORA_CRASHLOG_H
#define AURORA_CRASHLOG_H
/* 2.4: user-process crash records, /dev/crashlog (core/crashlog.c). */
#include "types.h"

struct process;
struct interrupt_frame;

void crashlog_init(void);
bool crashlog_signal(int sig); /* a signal whose default action means a crash */
/* In the dying process's context, with its user frame. */
void crashlog_record(struct process *p, const struct interrupt_frame *f, int sig);

#endif
