#ifndef AURORA_HANDLE_H
#define AURORA_HANDLE_H
/* 2.0b: capability handles (docs/capabilities.md, D-2.0b-*).
 *
 * A process's handle table is its 0.6 descriptor table with rights bits and
 * a tag per entry. An entry is named by its slot (the POSIX descriptor) or
 * by its handle value: AURORA_HANDLE_TAG | tag << 8 | slot. The tag is
 * random, never zero, and drawn anew whenever a slot is filled, so a value
 * from another process, a guessed one or one whose slot was closed and
 * reused does not resolve (EBADF).
 *
 * This file and core/handle.c are portable (host tests, fuzz target): the
 * table logic and the rights each system call and ring operation needs.
 * Reference counting of the objects stays with the caller. */
#include "types.h"
#include "kerr.h"
#include "abi/aurora_abi.h"

struct file;

struct fdesc {
    struct file *f;
    bool cloexec;
    uint32_t rights; /* AURORA_RIGHT_* */
    uint32_t tag;    /* HANDLE_TAG_BITS bits, nonzero while f is set */
};

#define HANDLE_TAG_BITS 22
#define HANDLE_TAG_MASK ((1u << HANDLE_TAG_BITS) - 1)
#define HANDLE_SLOT_BITS 8

/* The handle value of a live slot. */
int32_t ht_value(const struct fdesc *t, int slot);
/* The slot named by v (descriptor number or handle value), or -1 if v
 * names nothing live in this table. */
int ht_slot(const struct fdesc *t, int n, int64_t v);
/* Fills the lowest free slot >= min; the tag comes from rnd. Returns the
 * slot or AE_MFILE. */
int ht_install(struct fdesc *t, int n, struct file *f, int min, bool cloexec, uint32_t rights, uint32_t rnd);
/* 0 and *slot when v is live and holds every bit of need; AE_BADF when it
 * is not live; AE_ACCES when a right is missing. */
int ht_check(const struct fdesc *t, int n, int64_t v, uint32_t need, int *slot);
/* A copy of v's entry with rights & mask at the lowest free slot >= min
 * (needs AURORA_RIGHT_DUP). The caller takes a reference on the object.
 * Returns the new slot or an AE_ error. */
int ht_dup(struct fdesc *t, int n, int64_t v, uint32_t mask, int min, bool cloexec, uint32_t rnd);
/* rights &= mask in place (needs no right). */
int ht_reduce(struct fdesc *t, int n, int64_t v, uint32_t mask);
/* Empties a slot and returns its object (the caller drops the reference). */
struct file *ht_take(struct fdesc *t, int slot);

/* The rights a system call needs on the handle in one of its arguments:
 * returns the rights and sets *argi (0..5), or returns 0 (no handle
 * argument, or no right needed). args are the raw argument registers. */
uint32_t handle_sys_rights(uint64_t nr, const uint64_t args[6], int *argi);
/* The rights a 2.0d ring operation needs on sqe.fd (0: none / no fd). */
uint32_t handle_aio_rights(unsigned opcode);
/* Default rights of a new handle to an object opened with access mode
 * acc (AURORA_O_RDONLY/WRONLY/RDWR); map: the object can be mapped. */
uint32_t handle_default_rights(uint32_t acc, bool map);

/* System calls (core/sys_handle.c; SYS_HANDLE_SANDBOX in sys_users.c). */
struct process;
long sys_handle_dup(struct process *p, int h, uint64_t mask, uint64_t flags);
long sys_handle_reduce(struct process *p, int h, uint64_t mask);
long sys_handle_info(struct process *p, int h, uint64_t uout);
long sys_handle_send(struct process *p, int sock, uint64_t umsg);
long sys_handle_recv(struct process *p, int sock, uint64_t umsg);
long sys_handle_sandbox(struct process *p, uint64_t usb, uint64_t ugrants, uint64_t n);

#endif
