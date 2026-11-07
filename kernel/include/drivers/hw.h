#ifndef AURORA_HW_H
#define AURORA_HW_H
#include "types.h"

/* 0.8 hardware bring-up, called from kmain (drivers/hw.c). */
void sysnodes_init(void);
void boot_keep_kernel_file(void); /* right after pmm_reclaim_bootloader */   /* /dev/pstore and /dev/boot files (core/sysnodes.c) */
void hw_init_storage(void); /* AHCI, NVMe; GPT partitions */
bool hw_attach_home(void);  /* /home on an Aurora GPT partition */
void hw_init_late(void);    /* USB (xHCI), audio (HDA) */

#endif
