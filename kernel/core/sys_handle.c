/* 2.0b: the handle system calls (300-306; device handles in core/hdev.c,
 * SYS_HANDLE_SANDBOX in core/sys_users.c). The dispatcher has already
 * checked the rights in core/handle.c's table. Runs under the BKL. */
#include "core/handle.h"
#include "core/file.h"
#include "core/process.h"
#include "core/local.h"
#include "core/hdev.h"
#include "memory/uvm.h"
#include "kerr.h"
#include "lib.h"

long sys_handle_dup(struct process *p, int h, uint64_t mask, uint64_t flags)
{
    if (flags & ~(uint64_t)AURORA_O_CLOEXEC)
        return AE_INVAL;
    int err;
    struct file *f = proc_handle_get(p, h, AURORA_RIGHT_DUP, &err);
    if (!f)
        return err;
    uint32_t rights = p->fds[proc_fd_slot(p, h)].rights & (uint32_t)mask;
    file_ref(f);
    int s = proc_fd_install_r(p, f, 0, (flags & AURORA_O_CLOEXEC) != 0, rights);
    if (s < 0) {
        file_put(f);
        return s;
    }
    return ht_value(p->fds, s);
}

long sys_handle_reduce(struct process *p, int h, uint64_t mask)
{
    return ht_reduce(p->fds, PROC_MAX_FDS, h, (uint32_t)mask);
}

long sys_handle_info(struct process *p, int h, uint64_t uout)
{
    int s = proc_fd_slot(p, h);
    if (s < 0)
        return AE_BADF;
    const struct fdesc *e = &p->fds[s];
    struct aurora_handle_info in;
    memset(&in, 0, sizeof in);
    in.handle = ht_value(p->fds, s);
    in.fd = s;
    in.kind = file_handle_kind(e->f);
    in.rights = e->rights;
    in.object = e->f->ino;
    if (e->f->kind == FK_SHM) {
        in.flags = e->f->shm->hflags;
        in.size = e->f->shm->npages * PAGE_SIZE;
        in.dma_addr = e->f->shm->dma_addr;
    } else if (e->f->kind == FK_IRQ) {
        in.size = e->f->hirq->count;
    }
    return copy_to_user(p, uout, &in, sizeof in);
}

static int hmsg_in(struct process *p, uint64_t umsg, struct aurora_hmsg *m)
{
    if (copy_from_user(p, m, umsg, sizeof *m))
        return AE_FAULT;
    if (!abi_spare_zero(m->spare, sizeof m->spare) || (m->flags & ~AURORA_MSG_DONTWAIT))
        return AE_INVAL;
    return 0;
}

long sys_handle_send(struct process *p, int sock, uint64_t umsg)
{
    struct file *f = proc_fd_get(p, sock);
    if (!f)
        return AE_BADF;
    struct aurora_hmsg m;
    int32_t hs[AURORA_HMSG_MAX];
    uint32_t masks[AURORA_HMSG_MAX];
    long r = hmsg_in(p, umsg, &m);
    if (r)
        return r;
    if (m.nhandles > AURORA_HMSG_MAX)
        return AE_INVAL;
    if (m.nhandles && copy_from_user(p, hs, m.handles, m.nhandles * sizeof hs[0]))
        return AE_FAULT;
    if (m.nhandles && m.rights && copy_from_user(p, masks, m.rights, m.nhandles * sizeof masks[0]))
        return AE_FAULT;
    file_ref(f); /* survive a concurrent close during a block */
    r = local_send(p, f, m.buf, m.len, hs, m.rights ? masks : NULL, m.nhandles, (m.flags & AURORA_MSG_DONTWAIT) != 0);
    file_put(f);
    return r;
}

long sys_handle_recv(struct process *p, int sock, uint64_t umsg)
{
    struct file *f = proc_fd_get(p, sock);
    if (!f)
        return AE_BADF;
    struct aurora_hmsg m;
    long r = hmsg_in(p, umsg, &m);
    if (r)
        return r;
    uint32_t n = MIN(m.nhandles, (uint32_t)AURORA_HMSG_MAX), flags = 0;
    file_ref(f);
    r = local_recv(p, f, m.buf, m.len, m.handles, m.rights, true, &n, &flags, (m.flags & AURORA_MSG_DONTWAIT) != 0);
    file_put(f);
    if (r < 0)
        return r;
    m.nhandles = n;
    m.flags = flags;
    return copy_to_user(p, umsg, &m, sizeof m) ? AE_FAULT : r;
}
