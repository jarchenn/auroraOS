/* 1.8 crash dumps to a reserved GPT partition (see core/crashdump.h).
 *
 * Runs on the panic path: no heap, no locks, interrupts off, the other
 * CPUs halted. Memory is read through gdb_mem_read (page-table walk and
 * the direct map), so an unmapped page is skipped rather than faulting.
 * The disk is written through the driver's panic_write operation, which
 * polls for completion without interrupts or timers. */
#include "core/crashdump.h"
#include "core/gdbstub.h"
#include "core/devnode.h"
#include "core/process.h"
#include "core/sched.h"
#include "core/panic.h"
#include "core/time.h"
#include "core/log.h"
#include "arch/cpu.h"
#include "arch/percpu.h"
#include "arch/x86_64/io.h"
#include "drivers/apic.h"
#include "drivers/blkdev.h"
#include "drivers/serial.h"
#include "fs/gpt.h"
#include "kerr.h"
#include "lib.h"

const uint8_t GPT_TYPE_CRASHDUMP[16] = { 0x2D, 0x3C, 0x5B, 0x6A, 0x1F, 0x8E, 0x7B, 0x4A,
                                         0x9C, 0x0D, 0x43, 0x52, 0x41, 0x53, 0x48, 0x4B };

static struct blkdev *part, *root;
static uint64_t root_start; /* partition start on the root device */
static struct crashdump_header prev;
static bool prev_valid;

static struct interrupt_frame saved[MAX_CPUS];
static volatile bool stopped[MAX_CPUS];

/* ---- CPUs stopped by a panic ------------------------------------------------ */

NORETURN void crash_cpu_stop(struct interrupt_frame *f)
{
    uint32_t me = this_cpu()->index;
    if (me < MAX_CPUS && f) {
        saved[me] = *f;
        __atomic_store_n(&stopped[me], true, __ATOMIC_RELEASE);
    }
    for (;;) {
        cpu_cli();
        cpu_hlt();
    }
}

bool crash_nmi(struct interrupt_frame *f)
{
    if (!panic_in_progress())
        return false;
    crash_cpu_stop(f);
}

/* ---- ELF core writer ----------------------------------------------------------- */

#define EM_X86_64 62
#define PT_LOAD 1
#define PT_NOTE 4
#define NT_PRSTATUS 1
#define NT_PRPSINFO 3
#define MAX_SEGS 40

struct ehdr {
    uint8_t ident[16];
    uint16_t type, machine;
    uint32_t version;
    uint64_t entry, phoff, shoff;
    uint32_t flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};
struct phdr {
    uint32_t type, flags;
    uint64_t offset, vaddr, paddr, filesz, memsz, align;
};
/* Linux x86-64 layouts, which GDB and LLDB read for any "CORE" note. */
struct prstatus {
    int32_t si_signo, si_code, si_errno;
    int16_t cursig, pad0;
    uint64_t sigpend, sighold;
    int32_t pid, ppid, pgrp, sid;
    uint64_t times[8];
    uint64_t regs[27];
    int32_t fpvalid, pad1;
};
struct prpsinfo {
    char state, sname, zomb, nice;
    uint32_t pad0;
    uint64_t flag;
    uint32_t uid, gid;
    int32_t pid, ppid, pgrp, sid;
    char fname[16];
    char psargs[80];
};
_Static_assert(sizeof(struct prstatus) == 336, "prstatus layout");
_Static_assert(sizeof(struct prpsinfo) == 136, "prpsinfo layout");

struct seg { uint64_t va, size; };
static struct seg segs[MAX_SEGS];
static int nsegs;
static uint8_t hdrbuf[16384];
static uint8_t stage[65536] __attribute__((aligned(4096)));
static size_t staged;
static uint64_t disk_off; /* bytes from the partition start */
static bool io_failed;
static uint32_t elf_crc;
static uint64_t elf_bytes;

extern char __kernel_start[], __kernel_end[];

static void flush_stage(void)
{
    if (!staged || io_failed)
        return;
    size_t n = ALIGN_UP(staged, 512);
    memset(stage + staged, 0, n - staged);
    uint64_t lba = root_start + disk_off / 512;
    if (disk_off + n > part->sectors * 512 || root->ops->panic_write(root, lba, (uint32_t)(n / 512), stage))
        io_failed = true;
    disk_off += n;
    staged = 0;
}

static void emit(const void *p, size_t n)
{
    const uint8_t *b = p;
    elf_crc = crc32_update(elf_crc, p, n);
    elf_bytes += n;
    while (n) {
        size_t k = MIN(n, sizeof stage - staged);
        memcpy(stage + staged, b, k);
        staged += k;
        b += k;
        n -= k;
        if (staged == sizeof stage)
            flush_stage();
    }
}

static void emit_memory(uint64_t va, uint64_t size)
{
    uint8_t page[512];
    for (uint64_t off = 0; off < size; off += sizeof page) {
        size_t got = gdb_mem_read(va + off, page, sizeof page);
        if (got < sizeof page)
            memset(page + got, 0, sizeof page - got);
        emit(page, sizeof page);
    }
}

static bool page_mapped(uint64_t va)
{
    uint8_t b;
    return gdb_mem_read(va, &b, 1) == 1;
}

static void add_seg(uint64_t lo, uint64_t hi)
{
    uint64_t ks = (uint64_t)(uintptr_t)__kernel_start, ke = ALIGN_UP((uint64_t)(uintptr_t)__kernel_end, 4096);
    if (lo >= ks && hi <= ke)
        return; /* already in the image segment (IST stacks, boot stack) */
    for (int i = 0; i < nsegs; i++)
        if (lo < segs[i].va + segs[i].size && hi > segs[i].va) {
            uint64_t a = MIN(lo, segs[i].va), b = MAX(hi, segs[i].va + segs[i].size);
            segs[i].va = a;
            segs[i].size = b - a;
            return;
        }
    if (nsegs < MAX_SEGS) {
        segs[nsegs].va = lo;
        segs[nsegs].size = hi - lo;
        nsegs++;
    }
}

/* The stack around rsp: whole mapped pages from rsp's page up to 64 KiB
 * (task stacks sit above unmapped guard pages, so the walk stops at the
 * next stack's guard). */
static void add_stack(uint64_t rsp)
{
    if (rsp < 0xffff800000000000ull)
        return;
    uint64_t lo = rsp & ~0xFFFull, hi = lo;
    while (hi - lo < 65536 && page_mapped(hi))
        hi += 4096;
    if (hi > lo)
        add_seg(lo, hi);
}

static void regs_of(const struct interrupt_frame *f, uint64_t r[27])
{
    memset(r, 0, 27 * 8);
    r[0] = f->r15; r[1] = f->r14; r[2] = f->r13; r[3] = f->r12;
    r[4] = f->rbp; r[5] = f->rbx; r[6] = f->r11; r[7] = f->r10;
    r[8] = f->r9; r[9] = f->r8; r[10] = f->rax; r[11] = f->rcx;
    r[12] = f->rdx; r[13] = f->rsi; r[14] = f->rdi; r[15] = (uint64_t)-1;
    r[16] = f->rip; r[17] = f->cs; r[18] = f->rflags; r[19] = f->rsp; r[20] = f->ss;
}

static size_t put_note(uint8_t *at, uint32_t type, const void *desc, uint32_t dsz)
{
    uint32_t h[3] = { 5, dsz, type };
    memcpy(at, h, 12);
    memcpy(at + 12, "CORE\0\0\0\0", 8);
    memcpy(at + 20, desc, dsz);
    return 20 + ALIGN_UP(dsz, 4);
}

void crashdump_write(const struct interrupt_frame *f, const char *message)
{
    if (!part)
        return;
    uint32_t me = this_cpu()->index;
    saved[me] = *f;
    stopped[me] = true;
    /* CPUs that ignored the halt IPI (interrupts off) get an NMI. */
    for (uint64_t k = 0; k < 50000000ull; k++) {
        bool all = true;
        for (uint32_t i = 0; i < g_ncpus; i++)
            if (g_cpus[i].online && !__atomic_load_n(&stopped[i], __ATOMIC_ACQUIRE))
                all = false;
        if (all)
            break;
        if (k == 1000000 && apic_active() && g_ncpus_online > 1)
            lapic_broadcast_nmi();
        cpu_pause();
    }
    static const char msg_start[] = "crashdump: writing an ELF core dump\n";
    serial_write(msg_start, sizeof msg_start - 1);

    nsegs = 0;
    uint64_t ks = (uint64_t)(uintptr_t)__kernel_start, ke = ALIGN_UP((uint64_t)(uintptr_t)__kernel_end, 4096);
    segs[nsegs].va = ks;
    segs[nsegs].size = ke - ks;
    nsegs++;
    uint32_t ncpu = 0;
    for (uint32_t i = 0; i < g_ncpus && i < MAX_CPUS; i++)
        if (stopped[i]) {
            add_stack(saved[i].rsp);
            ncpu++;
        }

    /* Header area: ELF header, program headers, notes. */
    memset(hdrbuf, 0, sizeof hdrbuf);
    struct ehdr *eh = (struct ehdr *)hdrbuf;
    memcpy(eh->ident, "\x7f" "ELF\x02\x01\x01", 7);
    /* EI_OSABI = GNU/Linux: GDB and LLDB pick their x86-64 "CORE" note
     * parsers (NT_PRSTATUS layout) by OS; LLDB refuses an unknown one. */
    eh->ident[7] = 3;
    eh->type = 4; /* ET_CORE */
    eh->machine = EM_X86_64;
    eh->version = 1;
    eh->phoff = sizeof *eh;
    eh->ehsize = sizeof *eh;
    eh->phentsize = sizeof(struct phdr);
    eh->phnum = (uint16_t)(1 + nsegs);
    struct phdr *ph = (struct phdr *)(hdrbuf + sizeof *eh);
    uint8_t *notes = (uint8_t *)(ph + 1 + nsegs);
    size_t nlen = 0;
    struct prpsinfo ps;
    memset(&ps, 0, sizeof ps);
    ps.state = 0;
    ps.sname = 'R';
    ps.pid = (int32_t)me + 1;
    str_copy(ps.fname, "aurora-kernel", sizeof ps.fname);
    str_copy(ps.psargs, message, sizeof ps.psargs);
    nlen += put_note(notes + nlen, NT_PRPSINFO, &ps, sizeof ps);
    /* NT_AUXV with AT_ENTRY: debuggers compute the executable's load
     * offset from it (kernel.elf's entry point: no offset). */
    extern char _start[];
    uint64_t auxv[6] = { 6 /* AT_PAGESZ */, 4096, 9 /* AT_ENTRY */, (uint64_t)(uintptr_t)_start, 0, 0 };
    nlen += put_note(notes + nlen, 6 /* NT_AUXV */, auxv, sizeof auxv);
    /* The panicking CPU first: debuggers select the first thread. */
    for (uint32_t pass = 0; pass < 2; pass++)
        for (uint32_t i = 0; i < g_ncpus && i < MAX_CPUS; i++) {
            if (!stopped[i] || (pass == 0) != (i == me))
                continue;
            struct prstatus pr;
            memset(&pr, 0, sizeof pr);
            pr.si_signo = pr.cursig = (i == me) ? 6 : 19; /* SIGABRT / SIGSTOP */
            pr.pid = (int32_t)i + 1;
            pr.ppid = 0;
            regs_of(&saved[i], pr.regs);
            nlen += put_note(notes + nlen, NT_PRSTATUS, &pr, sizeof pr);
        }
    size_t hdr_end = (size_t)(notes - hdrbuf) + nlen;
    size_t data_off = ALIGN_UP(hdr_end, 4096);
    ph[0].type = PT_NOTE;
    ph[0].offset = (uint64_t)(notes - hdrbuf);
    ph[0].filesz = nlen;
    ph[0].align = 4;
    uint64_t off = data_off;
    for (int i = 0; i < nsegs; i++) {
        struct phdr *p = &ph[1 + i];
        p->type = PT_LOAD;
        p->flags = 7;
        p->offset = off;
        p->vaddr = segs[i].va;
        p->filesz = p->memsz = segs[i].size;
        p->align = 4096;
        off += segs[i].size;
    }

    staged = 0;
    disk_off = CRASHDUMP_ELF_OFFSET;
    io_failed = false;
    elf_crc = 0;
    elf_bytes = 0;
    emit(hdrbuf, data_off);
    for (int i = 0; i < nsegs; i++)
        emit_memory(segs[i].va, segs[i].size);
    flush_stage();

    struct crashdump_header *h = (struct crashdump_header *)stage;
    memset(stage, 0, 512);
    memcpy(h->magic, CRASHDUMP_MAGIC, 8);
    h->version = 1;
    h->header_size = sizeof *h;
    h->elf_size = elf_bytes;
    h->elf_crc32 = elf_crc;
    h->cpu = me;
    h->ncpus = ncpu;
    h->uptime_ms = time_ms();
    str_copy(h->build_id, AURORA_BUILD_ID, sizeof h->build_id);
    str_copy(h->message, message, sizeof h->message);
    h->header_crc32 = crc32(h, __builtin_offsetof(struct crashdump_header, header_crc32));
    if (!io_failed && root->ops->panic_write(root, root_start, 1, stage))
        io_failed = true;
    if (!io_failed)
        root->ops->panic_write(root, 0, 0, NULL); /* count 0: flush */
    char line[160];
    k_snprintf(line, sizeof line, "crashdump: %s %llu bytes (%u CPUs, %d segments) to %s\n",
               io_failed ? "FAILED writing" : "wrote", (unsigned long long)elf_bytes, ncpu, nsegs + 1, part->name);
    serial_write(line, strlen(line));
}

/* ---- boot side ------------------------------------------------------------------ */

static long cd_read(void *ctx, struct file *f, uint64_t pos, void *buf, size_t len)
{
    UNUSED(ctx);
    UNUSED(f);
    if (!prev_valid || pos >= prev.elf_size)
        return 0;
    size_t n = (size_t)MIN((uint64_t)len, prev.elf_size - pos);
    uint64_t abs = CRASHDUMP_ELF_OFFSET + pos;
    uint64_t first = abs / 512, last = (abs + n + 511) / 512;
    static uint8_t tmp[8192];
    if (last - first > sizeof tmp / 512) {
        last = first + sizeof tmp / 512;
        n = (size_t)MIN((uint64_t)n, last * 512 - abs);
    }
    if (blk_read(part, first, last - first, tmp))
        return AE_IO;
    memcpy(buf, tmp + (abs - first * 512), n);
    return (long)n;
}

static uint64_t cd_size(void *ctx)
{
    UNUSED(ctx);
    return prev_valid ? prev.elf_size : 0;
}

static const struct dev8_ops cd_ops = { .read = cd_read, .size = cd_size };

void crashdump_init(void)
{
    for (int i = 0; i < blkdev_count(); i++) {
        struct blkdev *d = blkdev_at(i);
        if (!d->parent || !gpt_guid_eq(d->type_guid, GPT_TYPE_CRASHDUMP))
            continue;
        uint64_t lba = 0;
        struct blkdev *r = d;
        while (r->parent) {
            lba += r->start;
            r = r->parent;
        }
        if (!r->ops->panic_write) {
            klog("crashdump: %s has the dump type but %s cannot write from the panic path", d->name, r->name);
            continue;
        }
        part = d;
        root = r;
        root_start = lba;
        break;
    }
    if (!part) {
        klog("crashdump: no crash-dump partition; panics are not dumped");
        return;
    }
    klog("crashdump: partition %s (%llu MiB on %s) receives ELF core dumps", part->name,
         (unsigned long long)(part->sectors / 2048), root->name);
    uint8_t sec[512];
    if (blk_read(part, 0, 1, sec) == 0) {
        memcpy(&prev, sec, sizeof prev);
        prev_valid = !memcmp(prev.magic, CRASHDUMP_MAGIC, 8) &&
                     prev.header_crc32 == crc32(&prev, __builtin_offsetof(struct crashdump_header, header_crc32)) &&
                     prev.elf_size <= (part->sectors * 512) - CRASHDUMP_ELF_OFFSET;
        prev.message[sizeof prev.message - 1] = 0;
        if (prev_valid)
            klog("crashdump: previous dump: %llu bytes, cpu %u, build %.16s, \"%s\" (/dev/crashdump)",
                 (unsigned long long)prev.elf_size, prev.cpu, prev.build_id, prev.message);
    }
    dev8_register("/dev/crashdump", &cd_ops, NULL, DEV8_ROOT_ONLY);
}

/* ---- /dev/kdebug ---------------------------------------------------------------- */

__attribute__((noinline)) static void crashtest_level3(int depth)
{
    panic("crashdump test: forced panic at depth %d", depth);
}

__attribute__((noinline)) static void crashtest_level2(int depth)
{
    crashtest_level3(depth + 1);
    __asm__ volatile("" ::: "memory"); /* not a tail call */
}

__attribute__((noinline)) static void crashtest_level1(int depth)
{
    crashtest_level2(depth + 1);
    __asm__ volatile("" ::: "memory");
}

static long kd_write(void *ctx, struct file *f, uint64_t pos, const void *buf, size_t len)
{
    UNUSED(ctx);
    UNUSED(f);
    UNUSED(pos);
    if (len >= 2 && !memcmp(buf, "bp", 2)) {
        uint64_t v = gdbstub_test_target(len);
        klog("kdebug: gdbstub_test_target returned %llu", (unsigned long long)v);
        return (long)len;
    }
    if (len >= 5 && !memcmp(buf, "crash", 5))
        crashtest_level1(1);
    return AE_INVAL;
}

static const struct dev8_ops kd_ops = { .write = kd_write };

void kdebug_init(void) { dev8_register("/dev/kdebug", &kd_ops, NULL, DEV8_ROOT_ONLY); }
