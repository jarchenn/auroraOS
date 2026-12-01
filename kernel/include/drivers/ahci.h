#ifndef AURORA_AHCI_H
#define AURORA_AHCI_H
#include "types.h"
void ahci_init(void);
int ahci_port_count(void);
void ahci_stats(int i, uint64_t *cmds, uint64_t *irq_waits, uint64_t *missed, int *mode);
#endif
