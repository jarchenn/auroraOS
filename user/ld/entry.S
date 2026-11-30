/* ld.so entry and the lazy-binding trampoline (1.2). */

/* The kernel enters here with the program's initial stack (argc at RSP).
 * ld_main loads and relocates everything and returns the program's entry
 * point, which is entered with the same stack, as if the kernel had. */
    .section .text._start
    .global _start
    .type _start, @function
_start:
    xor %ebp, %ebp
    mov %rsp, %rbx          /* callee-saved: the initial stack */
    mov %rsp, %rdi
    and $-16, %rsp
    call ld_main
    mov %rbx, %rsp
    xor %edx, %edx          /* no fini function for the program's _start */
    jmp *%rax
    .size _start, . - _start

/* A PLT slot that was not bound yet lands here through the PLT header:
 *   (%rsp) = the object (GOT[1]), 8(%rsp) = relocation index,
 *   16(%rsp) = the caller's return address.
 * Every argument register (and %rax, the vector count of a variadic call,
 * and %r10) is preserved; %r11 is scratch at a call boundary. */
    .text
    .global _dl_runtime_resolve
    .hidden _dl_runtime_resolve
    .type _dl_runtime_resolve, @function
_dl_runtime_resolve:
    push %rax
    push %rcx
    push %rdx
    push %rsi
    push %rdi
    push %r8
    push %r9
    push %r10               /* RSP was 8 mod 16 on entry; 8 pushes keep it so */
    sub $136, %rsp          /* xmm0-7 and 8 bytes of padding: aligned for the call */
    movdqu %xmm0, 0(%rsp)
    movdqu %xmm1, 16(%rsp)
    movdqu %xmm2, 32(%rsp)
    movdqu %xmm3, 48(%rsp)
    movdqu %xmm4, 64(%rsp)
    movdqu %xmm5, 80(%rsp)
    movdqu %xmm6, 96(%rsp)
    movdqu %xmm7, 112(%rsp)
    mov 200(%rsp), %rdi     /* the object */
    mov 208(%rsp), %rsi     /* the relocation index */
    call _dl_fixup
    mov %rax, %r11
    movdqu 0(%rsp), %xmm0
    movdqu 16(%rsp), %xmm1
    movdqu 32(%rsp), %xmm2
    movdqu 48(%rsp), %xmm3
    movdqu 64(%rsp), %xmm4
    movdqu 80(%rsp), %xmm5
    movdqu 96(%rsp), %xmm6
    movdqu 112(%rsp), %xmm7
    add $136, %rsp
    pop %r10
    pop %r9
    pop %r8
    pop %rdi
    pop %rsi
    pop %rdx
    pop %rcx
    pop %rax
    add $16, %rsp           /* the object and the index */
    jmp *%r11
    .size _dl_runtime_resolve, . - _dl_runtime_resolve

    .section .note.GNU-stack, "", @progbits
