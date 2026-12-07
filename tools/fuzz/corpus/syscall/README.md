# Syscall fuzzer findings

The coverage-guided syscall fuzzer (`tools/syscall_fuzz.py`, guest side
`user/bin/sysfuzz.c`) runs in QEMU. Kernel crashes it finds are fixed and
recorded here as regression notes; the fix lands in the kernel and the
existing guest suites (run at `-smp 4`) cover the behaviour.

## F-0.9-1: use-after-free in `local_recv` (blocking local sockets)

* Found: GP fault on `movq (%rax), %r15` in `local_recv` with `rax` holding
  the heap poison `0xdd..` (a freed `struct local_end`), at `-smp 4`.
* Cause: a blocking `recv`/`read`/`recvmsg` on a local socket reads
  `f->lend` again after `sched_wait_on` releases the big kernel lock; another
  thread closing the same fd meanwhile ran `local_end_close` and freed the
  end, because the syscall held no reference to the file across the sleep.
  The 0.9c poison-on-free turned the latent UAF into a clean fault.
* Fix: `SYS_READ`/`SYS_WRITE`/`SYS_SENDMSG`/`SYS_RECVMSG`/`SYS_ACCEPT` now
  take a `file_ref` across the (possibly blocking) call and `file_put` after
  (`kernel/core/syscall.c`). Verified: the fuzzer no longer reproduces it.

* Reproducer: `make hardening` scenario `regress-F-0.9-1-close-while-blocked`
  (`hardentest closeblock`): with the fix reverted it panics with the same GP
  fault; with the fix it passes 20/20.
