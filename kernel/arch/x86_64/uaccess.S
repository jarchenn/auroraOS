/* 0.9a: the only kernel code that may touch user pages directly.
 *
 * With CR4.SMAP set, a supervisor access to a page with U=1 faults unless
 * RFLAGS.AC is set. STAC/CLAC (which toggle AC) appear in this file and
 * nowhere else in the kernel; `make check` disassembles kernel.elf and
 * verifies that every STAC/CLAC lies inside the uaccess_* symbols below.
 * Callers validate the user range first (mm_prepare: pages present, and
 * private + writable for writes), so these copies never fault.
 *
 * uaccess_smap is 1 once SMAP is enabled (cpu.c); before that, or on a CPU
 * without SMAP, STAC/CLAC would be #UD, so they are skipped. */
    .section .data
    .global uaccess_smap
uaccess_smap:
    .long 0

    .section .text

/* void uaccess_copy_to(uint64_t udst, const void *src, size_t n) */
    .global uaccess_copy_to
    .type uaccess_copy_to, @function
uaccess_copy_to:
    mov %rdx, %rcx
    testl $1, uaccess_smap(%rip)
    jz 1f
    stac
    rep movsb
    clac
    ret
1:  rep movsb
    ret
    .size uaccess_copy_to, . - uaccess_copy_to

/* void uaccess_copy_from(void *dst, uint64_t usrc, size_t n) */
    .global uaccess_copy_from
    .type uaccess_copy_from, @function
uaccess_copy_from:
    mov %rdx, %rcx
    testl $1, uaccess_smap(%rip)
    jz 1f
    stac
    rep movsb
    clac
    ret
1:  rep movsb
    ret
    .size uaccess_copy_from, . - uaccess_copy_from

/* size_t uaccess_strnlen(uint64_t usrc, size_t max): bytes before the
 * first NUL within [usrc, usrc+max), or max. */
    .global uaccess_strnlen
    .type uaccess_strnlen, @function
uaccess_strnlen:
    xor %eax, %eax
    testl $1, uaccess_smap(%rip)
    jz 2f
    stac
1:  cmp %rsi, %rax
    jae 3f
    cmpb $0, (%rdi,%rax)
    je 3f
    inc %rax
    jmp 1b
3:  clac
    ret
2:  cmp %rsi, %rax
    jae 4f
    cmpb $0, (%rdi,%rax)
    je 4f
    inc %rax
    jmp 2b
4:  ret
    .size uaccess_strnlen, . - uaccess_strnlen

/* void uaccess_clac_entry(void): clears AC on kernel entry (user mode can
 * set AC with POPF; an interrupt does not clear it). Called from
 * isr_common. Preserves every register except flags. */
    .global uaccess_clac_entry
    .type uaccess_clac_entry, @function
uaccess_clac_entry:
    testl $1, uaccess_smap(%rip)
    jz 1f
    clac
1:  ret
    .size uaccess_clac_entry, . - uaccess_clac_entry

    .section .note.GNU-stack, "", @progbits
