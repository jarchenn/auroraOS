# Memory

## Physical vs virtual

`phys_addr_t` values are plain integers and are never dereferenced. They are
converted with `phys_to_virt()` (adds the Limine HHDM offset). All page-table
and allocator code goes through this conversion.

## Physical allocator (`memory/physical.c`)

* One bit per 4 KiB page from address 0 to the highest *usable* or
  *bootloader-reclaimable* byte (1 = in use). The bitmap is placed in the first
  usable region large enough and marks itself used.
* Initially everything is used; only `USABLE` ranges (shrunk inwards to whole
  pages) are freed. Page 0 is never handed out, so `0` means "no page".
* Reserved, ACPI, framebuffer, bad and kernel/module memory are never in the
  free set. `BOOTLOADER_RECLAIMABLE` memory is freed only after
  `kmain_stage2` runs on Aurora's own stack and page tables, when every
  bootloader response has been copied (`pmm_reclaim_bootloader`).
* Allocation is next-fit over 64-bit words; pages are zeroed on allocation.
* `pmm_free_page` panics on unaligned / out-of-range / bitmap-owned addresses
  and on double frees (the portable core reports them as status codes, which
  the host tests check).

## Virtual layout (4-level paging)

| Range | Mapping | Permissions |
|---|---|---|
| `0x0` – `0x00007fffffffffff` | the current user process (kernel tasks: nothing) | user pages U, W/X per ELF segment; NULL page never mapped |
| HHDM (Limine offset, `0xffff800000000000` on QEMU) | usable, bootloader-reclaimable and kernel+module RAM (2 MiB pages where aligned) | RW, NX |
| HHDM + framebuffer phys | framebuffer, 4 KiB pages | RW, NX, WC (PAT5) or UC |
| `0xffffc00000000000` | kernel heap, mapped on demand | RW, NX |
| `0xffffd00000000000` | guard page (unmapped) | — |
| `0xffffd00000001000` | 64 KiB boot/desktop kernel stack | RW, NX |
| `0xffffd00000100000` and up | 32 KiB per-task kernel stacks in fixed slots, each with an unmapped guard page | RW, NX |
| HHDM + ACPI/reserved phys | ACPI reclaimable/NVS and reserved regions, for table parsing | R, NX |
| `0xffffe00000000000` | local APIC MMIO page | RW, NX, UC |
| `0xffffffff80000000` | kernel image | `.limine_requests` RW+NX, `.text` RX, `.rodata` R+NX, `.data/.bss` RW+NX |

ACPI and reserved regions are mapped read-only (for ACPI table parsing),
never writable. The kernel checks that
the HHDM does not collide with the heap region before switching.

NX is set only if CPUID reports it and Limine enabled `EFER.NXE`; otherwise
the bit would be a reserved-bit fault. CR0.WP (set by Limine) makes RO kernel
pages read-only for the kernel too.

## 0.9 protections

Right after the kernel's page tables are installed, `cpu_enable_protections`
sets CR0.WP and, when the CPU supports them, CR4.SMEP, CR4.SMAP and CR4.UMIP
(APs copy CR0/CR4 from the boot CPU). With SMAP, a supervisor access to a
user page faults unless RFLAGS.AC is set, and `stac`/`clac` appear only in
`kernel/arch/x86_64/uaccess.S` — the three helpers (`uaccess_copy_to`,
`uaccess_copy_from`, `uaccess_strnlen`) that every `copy_to/from_user` goes
through; `make check` disassembles the kernel and fails on any `stac`/`clac`
elsewhere. Every interrupt entry clears AC first. The kernel is built with
`-fstack-protector-strong` and a global guard randomised at boot.

Every kernel and IST stack sits above an unmapped guard page: the boot and
per-task kernel stacks (`0xffffd0…`), and each CPU's #DF and NMI/#MC IST
stacks (`vmm_ist_alloc`, above the task-stack slots). A stack overflow faults
on the guard page instead of corrupting the neighbour.

User address spaces are randomised per `exec` (ASLR): a position-independent
executable's image base, and the stack top, heap start and mmap search base.
Non-executable stacks and W^X hold for every user mapping; `MAP_JIT` is a
reserved opt-in that is refused. Per-process `RLIMIT_AS` caps resident user
pages; when a page cannot be allocated the out-of-memory killer logs and
kills the largest non-init process instead of panicking.

In test and fuzz builds the kernel heap runs in debug mode (redzone after
each allocation, `0xBE` fresh / `0xDD` freed poison, a quarantine that
detects writes to freed blocks, and double-free detection; blocks over
64 KiB keep their redzone but skip poison and quarantine, so the heap lock is
never held for long); most of the
kernel is compiled with a minimal UBSan runtime. See `docs/decisions.md`
(D-0.9-1, D-0.9-3, D-0.9-4, D-0.9-5, D-0.9-10) and `docs/threat-model.md`.

## Cache policy

Limine documents its PAT layout (PAT0 = WB … PAT5 = WC). Aurora does **not**
reprogram the PAT. Before using write-combining for the framebuffer it reads
`IA32_PAT` and checks that entry 5 is WC (type 1); otherwise it uses
PCD|PWT (uncached). The chosen mode is logged and shown in About. On QEMU
the check passes (`fb=768 pages (write-combining)`).

## TLB

The CR3 load flushes all non-global entries (no global pages are used).
`paging_unmap_4k` issues `invlpg`. New mappings of previously non-present
pages need no invalidation.

## Stacks

| Stack | Size | Location |
|---|---|---|
| Limine boot stack | ≥ 64 KiB | used only until `switch_stack_and_call`, then reclaimed |
| Kernel stack | 64 KiB | `0xffffd00000001000`, guard page below |
| IST1 (#DF) | 16 KiB per CPU | kernel .bss |
| IST2 (NMI, #MC) | 16 KiB per CPU | kernel .bss |
| AP start-up stack | the AP's idle-task stack | task stack slot |

A kernel stack overflow faults on the guard page; the resulting #DF runs on
IST1 and reaches the panic handler.

## Heap (`memory/heap.c`, `memory/kmalloc.c`)

* Boundary-tag allocator: 32-byte headers with magic, size and previous-block
  size; payloads 16-byte aligned; O(1) coalescing with both neighbours;
  first-fit free list.
* Grows in ≥ 64 KiB steps by mapping fresh pages; growth failure rolls back.
* Bounded: limit = usable RAM (after reclaiming bootloader memory) / 3,
  clamped to 8–96 MiB. Measured under QEMU/OVMF: 40 MiB with `-m 128M`,
  83 MiB with `-m 256M`, 96 MiB with `-m 512M`. Requests over 64 MiB,
  zero-size requests and arithmetic overflow return NULL.
* Invalid frees, interior pointers and double frees are detected (kernel:
  panic). `heap_check` walks every block and cross-checks the statistics.
* Statistics (`mem` in Terminal, About): mapped bytes, bytes in use, peak,
  live allocations, failures.
* Task context only; never called from IRQ handlers. The kernel is not
  preemptible, so no locking is needed.

User processes each have their own lower half (see
[processes.md](processes.md)). The built-in apps are kernel code and are not
protected from one another.

## SMP

The page allocator, the heap and kernel page-table updates each have a
spinlock (order heap → vmm → pmm). Freeing a task's kernel stack unmaps it,
sends a TLB shootdown to the other CPUs, and only then returns the pages
(`memory/tlb.c`). One page below 1 MiB is reserved at boot for the AP
trampoline.

## DMA memory

VirtIO queues and buffers come from `pmm_alloc_contig` (physically contiguous
runs) and are accessed through the HHDM.
