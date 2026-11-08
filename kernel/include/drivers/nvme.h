#ifndef AURORA_NVME_H
#define AURORA_NVME_H
#include "types.h"

struct nvme_stats {
    int mode, nvec, nioq;
    uint64_t admin_cmds, io_cmds[2], irqs[4];
    uint64_t irq_waits, irq_missed, prp_list_cmds;
    uint64_t flushes, flush_errors; /* NVM Flush commands issued / failed */
    bool vwc;                       /* the controller reports a volatile write cache */
};

void nvme_init(void);
bool nvme_present(void);
void nvme_stats(struct nvme_stats *s);

#endif
