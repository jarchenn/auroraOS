/* 1.5: getrandom() (Linux-compatible flags) on SYS_GETRANDOM. Until 0.9's
 * kernel CSPRNG is merged the kernel's source is the 0.6 xorshift/TSC
 * generator: a stopgap, not cryptographically strong (D-1.5-4). */
#ifndef _SYS_RANDOM_H
#define _SYS_RANDOM_H
#include <sys/types.h>
#ifdef __cplusplus
extern "C" {
#endif
#define GRND_NONBLOCK 0x01
#define GRND_RANDOM 0x02
ssize_t getrandom(void *buf, size_t len, unsigned int flags);
#ifdef __cplusplus
}
#endif
#endif
