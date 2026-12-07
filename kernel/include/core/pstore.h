#ifndef AURORA_PSTORE_H
#define AURORA_PSTORE_H
#include "types.h"

/* Persistent kernel log and panic record in reserved RAM (0.8b). */
void pstore_init(void);                       /* after the heap is up */
void pstore_log(const char *s, size_t n);     /* log lock held */
uint64_t pstore_ring_head(void);
/* Copies log bytes from absolute offset `from`; *dropped = bytes lost to
 * ring overwrite. */
size_t pstore_ring_read(uint64_t from, char *buf, size_t cap, uint64_t *dropped);
void pstore_panic_begin(void);
void pstore_panic_append(const char *s);
size_t pstore_prev_read(uint64_t off, void *buf, size_t len);
bool pstore_present(void);
uint64_t pstore_boot_seq(void);

#endif
