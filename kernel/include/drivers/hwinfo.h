#ifndef AURORA_HWINFO_H
#define AURORA_HWINFO_H
#include "types.h"

/* Drivers append "subsystem key=value ...\n" lines to /dev/hwinfo. */
typedef size_t (*hwinfo_fn)(char *buf, size_t cap);
void hwinfo_register(hwinfo_fn fn);

#endif
