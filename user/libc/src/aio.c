/* 2.0d: ring set-up and tear-down for <aurora_aio.h> (the rest of the
 * library is inline in the header). */
#include "sys.h"
#include <aurora_aio.h>
#include <sys/mman.h>
#include <unistd.h>

int aring_queue_init_params(struct aring *r, struct aurora_aio_params *p)
{
    long fd = aring_sys_setup(p);
    if (fd < 0)
        return (int)fd;
    aring_attach(r, (int)fd, p);
    return 0;
}

int aring_queue_init(unsigned entries, struct aring *r, unsigned flags)
{
    struct aurora_aio_params p;
    memset(&p, 0, sizeof p);
    p.sq_entries = entries;
    p.flags = flags;
    return aring_queue_init_params(r, &p);
}

void aring_queue_exit(struct aring *r)
{
    if (r->map)
        munmap(r->map, r->map_size);
    if (r->fd >= 0)
        close(r->fd);
    memset(r, 0, sizeof *r);
    r->fd = -1;
}
