/* 0.9: minimal setjmp/longjmp for expected-fault recovery in the hardening
 * self-tests (core/harden.c). struct kjmp: rbx rbp r12 r13 r14 r15 rsp rip. */
    .section .text

/* int kfault_setjmp(struct kjmp *j): 0 now, 1 when resumed by longjmp. */
    .global kfault_setjmp
    .type kfault_setjmp, @function
kfault_setjmp:
    mov %rbx, 0(%rdi)
    mov %rbp, 8(%rdi)
    mov %r12, 16(%rdi)
    mov %r13, 24(%rdi)
    mov %r14, 32(%rdi)
    mov %r15, 40(%rdi)
    lea 8(%rsp), %rax       /* RSP after our return */
    mov %rax, 48(%rdi)
    mov (%rsp), %rax        /* return address */
    mov %rax, 56(%rdi)
    xor %eax, %eax
    ret
    .size kfault_setjmp, . - kfault_setjmp

/* void kfault_longjmp(struct kjmp *j) (also entered through an iretq from
 * the exception path, with RDI = j). */
    .global kfault_longjmp
    .type kfault_longjmp, @function
kfault_longjmp:
    mov 0(%rdi), %rbx
    mov 8(%rdi), %rbp
    mov 16(%rdi), %r12
    mov 24(%rdi), %r13
    mov 32(%rdi), %r14
    mov 40(%rdi), %r15
    mov 48(%rdi), %rsp
    mov $1, %eax
    jmp *56(%rdi)
    .size kfault_longjmp, . - kfault_longjmp

/* Executable test targets for SMEP is the user page itself; for NX the
 * self-test copies a RET byte into a data, stack or heap buffer. */

    .section .note.GNU-stack, "", @progbits
