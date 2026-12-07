#ifndef AURORA_DEVPM_H
#define AURORA_DEVPM_H
#include "types.h"

/* 1.4: driver suspend/resume hooks (D-1.4-3). Drivers register once after
 * a successful init. Suspend runs in ascending `order` (storage first:
 * AHCI 10, NVMe 20, xHCI 30, e1000e 40, HDA 50, virtio 60, display 70,
 * PS/2 80) with every other task frozen; resume runs in the reverse order
 * after the PCI configuration space and the interrupt controllers are back.
 * A suspend hook that fails aborts the cycle: the hooks already run are
 * resumed in reverse. Resume hooks reprogram the device from scratch (S3
 * resets it) and must not allocate memory. */
struct devpm_ops {
    const char *name;
    int order;
    int (*suspend)(void); /* 0 or AE_* */
    int (*resume)(void);  /* 0 or AE_*: the device stays unusable */
};

bool devpm_register(const struct devpm_ops *ops);
/* Returns 0, or the error of the hook that failed (*failed = its name). */
int devpm_suspend_all(const char **failed);
/* Resumes every suspended driver; returns how many reported an error. */
int devpm_resume_all(void);
size_t devpm_info(char *buf, size_t cap);

#endif
