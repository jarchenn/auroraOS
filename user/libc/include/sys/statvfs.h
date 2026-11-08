/* Aurora (1.1): file system statistics. Aurora has no statfs system call;
 * statvfs() reports the free physical memory for the RAM file systems
 * (/, /tmp, /work and a RAM /home) and is approximate on a PFS /home. */
#ifndef _SYS_STATVFS_H
#define _SYS_STATVFS_H
#include <sys/types.h>
#ifdef __cplusplus
extern "C" {
#endif
/* fsblkcnt_t and fsfilcnt_t come from <sys/types.h> (newlib) */
struct statvfs {
    unsigned long f_bsize, f_frsize;
    fsblkcnt_t f_blocks, f_bfree, f_bavail;
    fsfilcnt_t f_files, f_ffree, f_favail;
    unsigned long f_fsid, f_flag, f_namemax;
    unsigned long f_flags; /* BSD-style copy of the flags (MNT_LOCAL) */
};
#define ST_RDONLY 1
#define ST_NOSUID 2
#define MNT_LOCAL 0x1000 /* every Aurora file system is local */
int statvfs(const char *__restrict path, struct statvfs *__restrict buf);
int fstatvfs(int fd, struct statvfs *buf);
#ifdef __cplusplus
}
#endif
#endif
