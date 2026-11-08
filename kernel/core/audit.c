/* 1.3: the audit log (core/users.h, D-1.3-9).
 *
 * One line per event, appended to /home/.aurora/audit.log through the VFS
 * as the kernel (root, 0600; the directory is root 0700). Every event is
 * opened, written and closed, so it is committed to the data disk before
 * the system call that caused it returns. A log that would grow past
 * AUDIT_ROTATE bytes is renamed to audit.log.1 (replacing the previous
 * one) first: PFS files are limited to 64 KiB. The system call layer
 * refuses every change to these files from user space (audit_protected),
 * root included, apart from reading; only this writer appends.
 *
 * Portable over the VFS (host-tested with the RAM filesystem). */
#include "core/users.h"
#include "lib.h"
#ifndef AURORA_HOST
#include "core/log.h"
#include "core/process.h"
#include "core/time.h"
static int64_t kernel_clock(void) { return (int64_t)(process_boot_epoch() + time_ms() / 1000); }
#define DEFAULT_CLOCK kernel_clock
#else
#define DEFAULT_CLOCK NULL
#endif

static uint64_t seq, events, failures;
static int64_t (*clock_fn)(void) = DEFAULT_CLOCK;

void audit_set_clock(int64_t (*now)(void)) { clock_fn = now; }

bool audit_protected(const char *norm)
{
    return sb_within(ACCT_DIR, norm);
}

static int append(const char *line, size_t n)
{
    struct vfs_stat st;
    int r;
    if (vfs_stat(ACCT_DIR, &st) != VFS_OK) {
        struct vfs_cred dir = { 0, 0, 0700 };
        r = vfs_mkdir_as(ACCT_DIR, &dir);
        if (r && r != VFS_EEXIST)
            return r;
    }
    if (vfs_stat(AUDIT_FILE, &st) == VFS_OK && st.size + n > AUDIT_ROTATE) {
        r = vfs_rename(AUDIT_FILE, AUDIT_OLD);
        if (r)
            return r;
    }
    struct vfs_cred file = { 0, 0, 0600 };
    int fd = vfs_open_as(AUDIT_FILE, VFS_O_WRITE | VFS_O_CREATE | VFS_O_APPEND, &file);
    if (fd < 0)
        return fd;
    int w = vfs_write(fd, line, n);
    int c = vfs_close(fd); /* commits the line */
    if (w < 0)
        return w;
    if ((size_t)w != n)
        return VFS_ENOSPC;
    return c;
}

void audit_event(const char *fmt, ...)
{
    char text[AUDIT_LINE_MAX - 48], line[AUDIT_LINE_MAX];
    va_list ap;
    va_start(ap, fmt);
    k_vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    /* One event per line: control characters cannot forge another line. */
    for (char *c = text; *c; c++)
        if ((unsigned char)*c < 32 || *c == 127)
            *c = '?';
    seq++;
    int64_t now = clock_fn ? clock_fn() : 0;
    int n = k_snprintf(line, sizeof line, "%lld seq=%llu %s\n", (long long)now, (unsigned long long)seq, text);
    if (n < 0)
        return;
    if ((size_t)n >= sizeof line) {
        n = (int)sizeof line - 1;
        line[n - 1] = '\n';
    }
    int r = append(line, (size_t)n);
    events++;
    if (r)
        failures++;
#ifndef AURORA_HOST
    line[n - 1] = 0;
    klog("audit: %s%s", line, r ? " (not stored)" : "");
    TEST_EVENT("AUDIT stored=%d %s", r ? 0 : 1, line);
#endif
}

void audit_stats(struct aurora_audit_stats *out)
{
    memset(out, 0, sizeof *out);
    out->events = events;
    out->failures = failures;
    out->seq = seq;
    out->persistent = vfs_home_persistent() ? 1 : 0;
}
