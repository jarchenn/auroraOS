/* 1.4 S3: saving and restoring the suspending task's register context.
 *
 * int wake_save(struct wake_ctx *c)
 *   Saves the callee-saved registers, RSP, the return address and RFLAGS;
 *   returns 0. After the machine wakes up, wake_restore(c) makes this call
 *   return a second time, with 1, on the same stack (like setjmp/longjmp).
 *   Layout (struct wake_ctx in core/suspend.c): rbx rbp r12 r13 r14 r15 rsp
 *   rip rflags, 8 bytes each. */
    .section .text
    .global wake_save
    .type wake_save, @function
wake_save:
    mov %rbx, 0(%rdi)
    mov %rbp, 8(%rdi)
    mov %r12, 16(%rdi)
    mov %r13, 24(%rdi)
    mov %r14, 32(%rdi)
    mov %r15, 40(%rdi)
    lea 8(%rsp), %rax       /* RSP as the caller sees it after the return */
    mov %rax, 48(%rdi)
    mov (%rsp), %rax        /* return address */
    mov %rax, 56(%rdi)
    pushfq
    pop %rax
    mov %rax, 64(%rdi)
    xor %eax, %eax
    ret
    .size wake_save, . - wake_save

/* NORETURN void wake_restore(const struct wake_ctx *c) */
    .global wake_restore
    .type wake_restore, @function
wake_restore:
    mov 0(%rdi), %rbx
    mov 8(%rdi), %rbp
    mov 16(%rdi), %r12
    mov 24(%rdi), %r13
    mov 32(%rdi), %r14
    mov 40(%rdi), %r15
    mov 48(%rdi), %rsp
    pushq 64(%rdi)
    popfq                   /* the saved RFLAGS has IF clear (saved under cli) */
    mov $1, %eax
    jmp *56(%rdi)
    .size wake_restore, . - wake_restore

    .section .note.GNU-stack, "", @progbits
