#ifndef AURORA_BOOTCOUNT_H
#define AURORA_BOOTCOUNT_H
#include "types.h"

/* 2.3 boot counting and automatic rollback (core/bootcount.c). */
void bootcount_init(void);  /* after the disk drivers; may reset the machine */
void bootcount_nodes(void); /* /dev/bootstate */
bool bootcount_reboot_on_panic(void);

#endif
