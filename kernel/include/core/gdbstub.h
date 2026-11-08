#ifndef AURORA_GDBSTUB_H
#define AURORA_GDBSTUB_H
#include "types.h"

/* 1.8 GDB remote stub on COM2 (core/gdbstub.c, docs/observability.md).
 * Enabled with `gdb=com2` on the kernel command line. Threads are CPUs
 * (thread id = CPU index + 1). A byte from the debugger (Ctrl-C or the
 * first packet) interrupts the machine through COM2's IRQ; int3
 * breakpoints and single steps (TF) arrive as #BP and #DB. While stopped,
 * the CPU talking to the debugger runs the protocol with interrupts off
 * and every other CPU waits inside its NMI handler.
 *
 * Memory goes through gdb_mem_read/gdb_mem_write: the address is
 * translated through the page tables and accessed through the direct map,
 * so a bad address returns an error instead of faulting, user pages need
 * no SMAP window, and breakpoints can be written into read-only kernel
 * text without changing its mapping (W^X stays intact). */
struct interrupt_frame;

void gdbstub_init(void);  /* after apic_init: COM2 and its IRQ */
bool gdbstub_active(void);
/* #BP / #DB taken in kernel mode: true if the stub handled it. */
bool gdbstub_trap(struct interrupt_frame *f);
/* NMI: true if this CPU was parked for a stop. */
bool gdbstub_nmi(struct interrupt_frame *f);
/* COM2 IRQ with the interrupted frame. */
void gdbstub_irq(struct interrupt_frame *f);
/* True while a single step is in progress (dispatch must not preempt). */
bool gdbstub_stepping(void);

/* Safe accessors (also used by the crash dump): bytes copied, < n on an
 * unmapped page. */
size_t gdb_mem_read(uint64_t va, void *out, size_t n);
size_t gdb_mem_write(uint64_t va, const void *in, size_t n);

/* Breakpoint target for the acceptance test (/dev/kdebug "bp"). */
uint64_t gdbstub_test_target(uint64_t arg);

#endif
