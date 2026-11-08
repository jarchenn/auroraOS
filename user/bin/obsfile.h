/* 1.8: container written by `trace record` and `prof record` (to a file
 * or a raw disk such as /dev/disk/nvme0) and read by `trace view`,
 * `prof view` and the host tools (tools/trace2chrome.py,
 * tools/aurora_prof.py). Sector 0: this header; records from byte 512,
 * little-endian, rec_size bytes each. */
#ifndef AURORA_OBSFILE_H
#define AURORA_OBSFILE_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

#define OBS_TRACE_MAGIC "AURTRACE"
#define OBS_PROF_MAGIC "AURPROF1"

struct obs_header {
    char magic[8];
    uint32_t version, rec_size;
    uint64_t nrec;
    uint64_t tsc_hz;
    uint32_t ncpus, param;     /* trace: category mask; prof: rate in Hz */
    uint64_t written[16];      /* trace: records written; prof: NMIs */
    uint64_t lost[16];         /* records/samples dropped because a ring was full */
    uint64_t read[16];         /* trace: records read; prof: samples */
    uint64_t duration_ms;
    uint8_t pad[512 - 8 - 8 - 8 - 8 - 8 - 3 * 128 - 8];
};
_Static_assert(sizeof(struct obs_header) == 512, "obs header is one sector");

/* Sector-aligned buffered writer (raw disks accept only whole sectors). */
struct obs_writer {
    int fd;
    uint8_t buf[65536];
    size_t n;
    uint64_t off;
    int err;
};

static inline void obs_flush(struct obs_writer *w, int final)
{
    size_t len = final ? (w->n + 511) & ~(size_t)511 : w->n & ~(size_t)511;
    if (!len)
        return;
    if (len > w->n)
        memset(w->buf + w->n, 0, len - w->n);
    if (lseek(w->fd, (off_t)w->off, SEEK_SET) < 0 || write(w->fd, w->buf, len) != (ssize_t)len)
        w->err = 1;
    w->off += len;
    size_t keep = w->n > len ? w->n - len : 0;
    memmove(w->buf, w->buf + len, keep);
    w->n = keep;
}

static inline void obs_put(struct obs_writer *w, const void *p, size_t n)
{
    const uint8_t *b = p;
    while (n) {
        size_t k = sizeof w->buf - w->n < n ? sizeof w->buf - w->n : n;
        memcpy(w->buf + w->n, b, k);
        w->n += k;
        b += k;
        n -= k;
        if (w->n == sizeof w->buf)
            obs_flush(w, 0);
    }
}

static inline int obs_write_header(int fd, const struct obs_header *h)
{
    return lseek(fd, 0, SEEK_SET) == 0 && write(fd, h, sizeof *h) == (ssize_t)sizeof *h ? 0 : -1;
}

/* Reader: whole sectors through a 64 KiB window. */
struct obs_reader {
    int fd;
    uint8_t buf[65536];
    size_t n, pos;
    uint64_t off;
};

static inline int obs_get(struct obs_reader *r, void *out, size_t len)
{
    uint8_t *o = out;
    while (len) {
        if (r->pos == r->n) {
            if (lseek(r->fd, (off_t)r->off, SEEK_SET) < 0)
                return -1;
            ssize_t got = read(r->fd, r->buf, sizeof r->buf);
            if (got <= 0)
                return -1;
            r->off += (uint64_t)got;
            r->n = (size_t)got;
            r->pos = 0;
        }
        size_t k = r->n - r->pos < len ? r->n - r->pos : len;
        memcpy(o, r->buf + r->pos, k);
        r->pos += k;
        o += k;
        len -= k;
    }
    return 0;
}

static inline int obs_open_read(struct obs_reader *r, const char *path, struct obs_header *h)
{
    r->fd = open(path, O_RDONLY);
    if (r->fd < 0)
        return -1;
    r->n = r->pos = 0;
    r->off = 0;
    uint8_t sec[512];
    if (obs_get(r, sec, sizeof sec))
        return -1;
    memcpy(h, sec, sizeof *h);
    return 0;
}

#endif
