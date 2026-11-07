#ifndef AURORA_HARDEN_H
#define AURORA_HARDEN_H
#include "types.h"
#include "abi/aurora_abi.h"

/* 0.9 hardening: stack-protector support, expected-fault recovery for the
 * self-tests, and the SYS_HARDEN system call (core/harden.c).
 *
 * Expected faults: a self-test arms a recovery point on its CPU
 * (kfault_setjmp); a kernel-mode CPU exception, a failed stack canary, a
 * heap debug check or a UBSan report on that CPU then records what
 * happened and resumes at the recovery point instead of panicking. Nothing
 * else ever arms one, so outside the self-tests these are all fatal (or,
 * for UBSan, logged). */

struct kjmp {
    uint64_t rbx, rbp, r12, r13, r14, r15, rsp, rip;
};
int kfault_setjmp(struct kjmp *j) __attribute__((returns_twice));
NORETURN void kfault_longjmp(struct kjmp *j);

struct interrupt_frame;
/* Kernel-mode exception: true if a self-test expected it (frame redirected). */
bool harden_catch_fault(struct interrupt_frame *f);
/* A software check failed (kind AURORA_HF_*): resumes an armed self-test,
 * otherwise panics. */
NORETURN void harden_soft_fault(int kind, const char *what, uint64_t addr);
/* UBSan: true if a self-test is armed on this CPU (the report is recorded
 * and execution resumes at the recovery point). */
bool harden_ubsan_armed(void);
void harden_ubsan_report(const char *what);

/* Randomizes __stack_chk_guard; called first thing at boot. */
void harden_init_canary(void);
/* Boot log line with the protection state. */
void harden_report(void);

struct process;
long sys_harden(struct process *p, uint64_t op, uint64_t arg, uint64_t out);

#endif
