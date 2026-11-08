/* 1.4: the kernel side of uACPI (uacpi/kernel_api.h, D-1.4-1).
 *
 * Memory: ACPI tables and NVS are in the HHDM (NVS read-write since 1.4);
 * anything else (operation regions over MMIO) goes through the deduplicated
 * MMIO window. Unmapping is a no-op: both kinds of mapping are permanent.
 * Locks: uACPI mutexes and events sleep (they are taken from task context,
 * normally the "acpi" worker or the power task, both under the BKL, which is
 * dropped while a task is switched out); its spinlocks are irq-save kernel
 * spinlocks. Work (GPE methods and Notify handlers) runs in the "acpi" kernel
 * task, never in the SCI handler. */
#include <uacpi/kernel_api.h>
#include <uacpi/status.h>
#include <uacpi/log.h>
#include "drivers/acpi.h"
#include "drivers/acpi_aml.h"
#include "drivers/hpet.h"
#include "drivers/pci.h"
#include "core/boot.h"
#include "core/log.h"
#include "core/sched.h"
#include "core/spinlock.h"
#include "core/time.h"
#include "core/panic.h"
#include "memory/virtual.h"
#include "memory/heap.h"
#include "arch/cpu.h"
#include "arch/x86_64/io.h"
#include "lib.h"

uacpi_status uacpi_kernel_get_rsdp(uacpi_phys_addr *out)
{
    uint64_t p = acpi_rsdp_phys();
    if (!p)
        return UACPI_STATUS_NOT_FOUND;
    *out = p;
    return UACPI_STATUS_OK;
}

/* Memory map type of every page of [a, a+len): -1 if they differ or a
 * page is not described at all (device memory). */
static int range_type(uint64_t a, uint64_t len)
{
    int type = -2;
    for (uint64_t p = ALIGN_DOWN(a, PAGE_SIZE); p < a + len; p += PAGE_SIZE) {
        int t = -1;
        for (size_t i = 0; i < g_boot.memmap_count; i++) {
            const struct boot_mem_region *r = &g_boot.memmap[i];
            if (p >= r->base && p < r->base + r->length) {
                t = (int)r->type;
                break;
            }
        }
        if (type == -2)
            type = t;
        else if (type != t)
            return -1;
    }
    return type;
}

/* The HHDM maps RAM, ACPI tables and NVS read-write; "reserved mapped"
 * firmware memory there is read-only, so it (SeaBIOS keeps the FACS in
 * it) gets its own writable write-back mapping. Everything else is device
 * memory: uncached. */
void *uacpi_kernel_map(uacpi_phys_addr addr, uacpi_size len)
{
    if (!len || addr + len < addr || len > (16u << 20))
        return UACPI_MAP_FAILED;
    int t = range_type(addr, len);
    if (t == BOOT_MEM_USABLE || t == BOOT_MEM_ACPI_RECLAIMABLE || t == BOOT_MEM_ACPI_NVS ||
        t == BOOT_MEM_BOOTLOADER_RECLAIMABLE || t == BOOT_MEM_KERNEL_AND_MODULES) {
        bool in_hhdm = true;
        for (uint64_t p = ALIGN_DOWN(addr, PAGE_SIZE); p < addr + len; p += PAGE_SIZE)
            if (!vmm_translate(p + g_boot.hhdm_offset)) {
                in_hhdm = false;
                break;
            }
        if (in_hhdm)
            return phys_to_virt(addr);
    }
    bool ram = t == BOOT_MEM_RESERVED_MAPPED || t == BOOT_MEM_ACPI_RECLAIMABLE || t == BOOT_MEM_ACPI_NVS;
    void *v = vmm_map_phys(addr, len, true, ram);
    return v ? v : UACPI_MAP_FAILED;
}

void uacpi_kernel_unmap(void *addr, uacpi_size len)
{
    UNUSED(addr);
    UNUSED(len);
}

void uacpi_kernel_log(uacpi_log_level lvl, const uacpi_char *msg)
{
    size_t n = strlen(msg);
    char buf[200];
    str_copy(buf, msg, sizeof buf);
    if (n && n < sizeof buf && buf[n - 1] == '\n')
        buf[n - 1] = 0;
    klog("uacpi%s: %s", lvl <= UACPI_LOG_ERROR ? " error" : lvl == UACPI_LOG_WARN ? " warn" : "", buf);
}

/* ---- PCI configuration (mechanism #1: offsets < 256 only) --------------- */
struct pci_handle {
    struct pci_dev d;
};

uacpi_status uacpi_kernel_pci_device_open(uacpi_pci_address a, uacpi_handle *out)
{
    if (a.segment != 0 || a.device > 31 || a.function > 7)
        return UACPI_STATUS_UNIMPLEMENTED;
    struct pci_handle *h = kzalloc(sizeof *h);
    if (!h)
        return UACPI_STATUS_OUT_OF_MEMORY;
    h->d.bus = a.bus;
    h->d.dev = a.device;
    h->d.fn = a.function;
    *out = h;
    return UACPI_STATUS_OK;
}

void uacpi_kernel_pci_device_close(uacpi_handle h) { kfree(h); }

#define PCI_DEV(h) (&((struct pci_handle *)(h))->d)
#define CHECK_OFF(off, w) \
    if ((off) + (w) > 256) \
        return UACPI_STATUS_INVALID_ARGUMENT

uacpi_status uacpi_kernel_pci_read8(uacpi_handle h, uacpi_size off, uacpi_u8 *v)
{
    CHECK_OFF(off, 1);
    *v = pci_read8(PCI_DEV(h), (uint8_t)off);
    return UACPI_STATUS_OK;
}
uacpi_status uacpi_kernel_pci_read16(uacpi_handle h, uacpi_size off, uacpi_u16 *v)
{
    CHECK_OFF(off, 2);
    *v = pci_read16(PCI_DEV(h), (uint8_t)off);
    return UACPI_STATUS_OK;
}
uacpi_status uacpi_kernel_pci_read32(uacpi_handle h, uacpi_size off, uacpi_u32 *v)
{
    CHECK_OFF(off, 4);
    *v = pci_read32(PCI_DEV(h), (uint8_t)off);
    return UACPI_STATUS_OK;
}
uacpi_status uacpi_kernel_pci_write8(uacpi_handle h, uacpi_size off, uacpi_u8 v)
{
    CHECK_OFF(off, 1);
    pci_write8(PCI_DEV(h), (uint8_t)off, v);
    return UACPI_STATUS_OK;
}
uacpi_status uacpi_kernel_pci_write16(uacpi_handle h, uacpi_size off, uacpi_u16 v)
{
    CHECK_OFF(off, 2);
    pci_write16(PCI_DEV(h), (uint8_t)off, v);
    return UACPI_STATUS_OK;
}
uacpi_status uacpi_kernel_pci_write32(uacpi_handle h, uacpi_size off, uacpi_u32 v)
{
    CHECK_OFF(off, 4);
    pci_write32(PCI_DEV(h), (uint8_t)off, v);
    return UACPI_STATUS_OK;
}

/* ---- port I/O: the handle is the base port ------------------------------ */
uacpi_status uacpi_kernel_io_map(uacpi_io_addr base, uacpi_size len, uacpi_handle *out)
{
    if (base > 0xFFFF || base + len > 0x10000)
        return UACPI_STATUS_INVALID_ARGUMENT;
    *out = (uacpi_handle)(uintptr_t)(base + 1); /* never NULL */
    return UACPI_STATUS_OK;
}
void uacpi_kernel_io_unmap(uacpi_handle h) { UNUSED(h); }
#define PORT(h, off) ((uint16_t)((uintptr_t)(h) - 1 + (off)))
uacpi_status uacpi_kernel_io_read8(uacpi_handle h, uacpi_size off, uacpi_u8 *v)
{
    *v = inb(PORT(h, off));
    return UACPI_STATUS_OK;
}
uacpi_status uacpi_kernel_io_read16(uacpi_handle h, uacpi_size off, uacpi_u16 *v)
{
    *v = inw(PORT(h, off));
    return UACPI_STATUS_OK;
}
uacpi_status uacpi_kernel_io_read32(uacpi_handle h, uacpi_size off, uacpi_u32 *v)
{
    *v = inl(PORT(h, off));
    return UACPI_STATUS_OK;
}
uacpi_status uacpi_kernel_io_write8(uacpi_handle h, uacpi_size off, uacpi_u8 v)
{
    outb(PORT(h, off), v);
    return UACPI_STATUS_OK;
}
uacpi_status uacpi_kernel_io_write16(uacpi_handle h, uacpi_size off, uacpi_u16 v)
{
    outw(PORT(h, off), v);
    return UACPI_STATUS_OK;
}
uacpi_status uacpi_kernel_io_write32(uacpi_handle h, uacpi_size off, uacpi_u32 v)
{
    outl(PORT(h, off), v);
    return UACPI_STATUS_OK;
}

/* ---- memory, time ------------------------------------------------------- */
void *uacpi_kernel_alloc(uacpi_size size) { return size ? kmalloc(size) : NULL; }
void uacpi_kernel_free(void *mem) { kfree(mem); }

uacpi_u64 uacpi_kernel_get_nanoseconds_since_boot(void) { return hpet_ns(); }

void uacpi_kernel_stall(uacpi_u8 usec)
{
    if (!hpet_present()) {
        for (unsigned i = 0; i < usec; i++)
            io_wait(); /* port 0x80: about 1 us */
        return;
    }
    uint64_t end = hpet_ns() + (uint64_t)usec * 1000;
    while (hpet_ns() < end)
        cpu_pause();
}

void uacpi_kernel_sleep(uacpi_u64 msec)
{
    if (cpu_flags() & (1u << 9))
        sched_sleep_ms(msec);
    else
        for (uint64_t i = 0; i < msec * 4; i++)
            uacpi_kernel_stall(250);
}

/* ---- mutexes and events (sleeping) ------------------------------------- */
struct kmutex {
    struct task *owner;
    uint32_t depth;
};

uacpi_handle uacpi_kernel_create_mutex(void) { return kzalloc(sizeof(struct kmutex)); }
void uacpi_kernel_free_mutex(uacpi_handle h) { kfree(h); }

/* Waits on `obj` until cond() holds or `ms` elapse (0xFFFF: forever). The
 * wait object is registered before the condition is checked, so a wakeup
 * between the check and the block is not lost (sched_block returns at once
 * when a wakeup is pending). */
static bool wait_until(void *obj, bool (*cond)(void *), uacpi_u16 ms)
{
    uint64_t deadline = ms == 0xFFFF ? 0 : time_ms() + ms;
    for (;;) {
        uint64_t f = irq_save();
        sched_set_wait(obj);
        if (cond(obj)) {
            sched_set_wait(NULL);
            irq_restore(f);
            return true;
        }
        uint64_t left = 0;
        if (deadline) {
            uint64_t now = time_ms();
            if (now >= deadline) {
                sched_set_wait(NULL);
                irq_restore(f);
                return false;
            }
            left = deadline - now;
        }
        /* bounded steps: also covers wakeups from contexts that cannot
         * call sched_wake_all (none today) */
        sched_block(left && left < 50 ? left : 50);
        irq_restore(f);
    }
}

static bool mutex_try(void *o)
{
    struct kmutex *m = o;
    struct task *me = sched_current(), *none = NULL;
    if (__atomic_compare_exchange_n(&m->owner, &none, me, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        m->depth = 1;
        return true;
    }
    return false;
}

uacpi_status uacpi_kernel_acquire_mutex(uacpi_handle h, uacpi_u16 timeout)
{
    struct kmutex *m = h;
    if (__atomic_load_n(&m->owner, __ATOMIC_ACQUIRE) == sched_current()) {
        m->depth++;
        return UACPI_STATUS_OK;
    }
    if (mutex_try(m))
        return UACPI_STATUS_OK;
    if (!timeout)
        return UACPI_STATUS_TIMEOUT;
    return wait_until(m, mutex_try, timeout) ? UACPI_STATUS_OK : UACPI_STATUS_TIMEOUT;
}

void uacpi_kernel_release_mutex(uacpi_handle h)
{
    struct kmutex *m = h;
    if (m->owner != sched_current())
        panic("uacpi: mutex released by a task that does not own it");
    if (--m->depth)
        return;
    __atomic_store_n(&m->owner, NULL, __ATOMIC_RELEASE);
    sched_wake_all(m);
}

struct kevent {
    volatile uint32_t count;
};

uacpi_handle uacpi_kernel_create_event(void) { return kzalloc(sizeof(struct kevent)); }
void uacpi_kernel_free_event(uacpi_handle h) { kfree(h); }

static bool event_take(void *o)
{
    struct kevent *e = o;
    uint32_t c = __atomic_load_n(&e->count, __ATOMIC_ACQUIRE);
    while (c) {
        if (__atomic_compare_exchange_n(&e->count, &c, c - 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return true;
    }
    return false;
}

uacpi_bool uacpi_kernel_wait_for_event(uacpi_handle h, uacpi_u16 timeout)
{
    if (event_take(h))
        return UACPI_TRUE;
    if (!timeout)
        return UACPI_FALSE;
    return wait_until(h, event_take, timeout);
}

void uacpi_kernel_signal_event(uacpi_handle h)
{
    struct kevent *e = h;
    __atomic_add_fetch(&e->count, 1, __ATOMIC_ACQ_REL);
    sched_wake_all(e);
}

void uacpi_kernel_reset_event(uacpi_handle h) { __atomic_store_n(&((struct kevent *)h)->count, 0, __ATOMIC_RELEASE); }

uacpi_thread_id uacpi_kernel_get_thread_id(void) { return sched_current(); }

uacpi_interrupt_state uacpi_kernel_disable_interrupts(void) { return (uacpi_interrupt_state)irq_save(); }
void uacpi_kernel_restore_interrupts(uacpi_interrupt_state s) { irq_restore((uint64_t)s); }

uacpi_status uacpi_kernel_handle_firmware_request(uacpi_firmware_request *r)
{
    if (r->type == UACPI_FIRMWARE_REQUEST_TYPE_FATAL)
        klog("acpi: AML Fatal(type %u, code %u, arg %llu)", r->fatal.type, r->fatal.code,
             (unsigned long long)r->fatal.arg);
    else
        klog("acpi: AML Breakpoint");
    return UACPI_STATUS_OK;
}

/* ---- the SCI -------------------------------------------------------------- */
static uacpi_interrupt_handler sci_fn;
static uacpi_handle sci_ctx;
static uint32_t sci_irq_no;
static uint64_t sci_count;

static void sci_entry(void)
{
    __atomic_add_fetch(&sci_count, 1, __ATOMIC_RELAXED);
    if (sci_fn)
        sci_fn(sci_ctx);
}

uint64_t acpi_sci_count(void) { return __atomic_load_n(&sci_count, __ATOMIC_RELAXED); }

uacpi_status uacpi_kernel_install_interrupt_handler(uacpi_u32 irq, uacpi_interrupt_handler fn, uacpi_handle ctx,
                                                    uacpi_handle *out)
{
    if (irq >= 16 || sci_fn)
        return UACPI_STATUS_UNIMPLEMENTED; /* the SCI is an ISA IRQ on every supported machine */
    sci_ctx = ctx;
    sci_irq_no = irq;
    __atomic_store_n(&sci_fn, fn, __ATOMIC_RELEASE);
    irq_install(irq, sci_entry);
    irq_enable(irq);
    *out = (uacpi_handle)(uintptr_t)(irq + 1);
    klog("acpi: SCI on IRQ %u handled by uACPI", irq);
    return UACPI_STATUS_OK;
}

uacpi_status uacpi_kernel_uninstall_interrupt_handler(uacpi_interrupt_handler fn, uacpi_handle h)
{
    UNUSED(fn);
    UNUSED(h);
    __atomic_store_n(&sci_fn, NULL, __ATOMIC_RELEASE);
    return UACPI_STATUS_OK;
}

/* Re-arms the SCI line after S3 (the IOAPIC/PIC were reset). */
void acpi_os_resume_sci(void)
{
    if (sci_fn)
        irq_enable(sci_irq_no);
}

/* ---- spinlocks -------------------------------------------------------------- */
/* Each lock gets its own lockdep class (from a small pool), so nesting two
 * different uACPI locks is not mistaken for recursion. */
static struct lock_class uacpi_classes[8] = {
    { "uacpi0", -1 }, { "uacpi1", -1 }, { "uacpi2", -1 }, { "uacpi3", -1 },
    { "uacpi4", -1 }, { "uacpi5", -1 }, { "uacpi6", -1 }, { "uacpi7", -1 },
};
static uint32_t nclasses;

uacpi_handle uacpi_kernel_create_spinlock(void)
{
    struct spinlock *l = kzalloc(sizeof *l);
    if (!l)
        return NULL;
    uint32_t i = __atomic_fetch_add(&nclasses, 1, __ATOMIC_RELAXED);
    l->cls = &uacpi_classes[i % ARRAY_LEN(uacpi_classes)];
    l->holder_cpu = -1;
    return l;
}
void uacpi_kernel_free_spinlock(uacpi_handle h) { kfree(h); }
uacpi_cpu_flags uacpi_kernel_lock_spinlock(uacpi_handle h) { return (uacpi_cpu_flags)spin_lock_irqsave(h); }
void uacpi_kernel_unlock_spinlock(uacpi_handle h, uacpi_cpu_flags f) { spin_unlock_irqrestore(h, (uint64_t)f); }

/* ---- deferred work: the "acpi" task ------------------------------------------ */
#define WORK_MAX 64
static struct {
    uacpi_work_handler fn;
    uacpi_handle ctx;
} work[WORK_MAX];
static uint32_t work_head, work_tail; /* head: next to run; tail: next free */
static volatile uint32_t work_running;
static DEFINE_SPINLOCK(work_lock, "acpi-work");
static struct task *worker;
static uint64_t work_done, work_dropped;
static int work_wait_obj; /* address = wait object for completion waiters */

uacpi_status uacpi_kernel_schedule_work(uacpi_work_type type, uacpi_work_handler fn, uacpi_handle ctx)
{
    UNUSED(type);
    uint64_t f = spin_lock_irqsave(&work_lock);
    if (work_tail - work_head >= WORK_MAX) {
        work_dropped++;
        spin_unlock_irqrestore(&work_lock, f);
        return UACPI_STATUS_OUT_OF_MEMORY;
    }
    work[work_tail % WORK_MAX].fn = fn;
    work[work_tail % WORK_MAX].ctx = ctx;
    work_tail++;
    spin_unlock_irqrestore(&work_lock, f);
    sched_wake(worker); /* IRQ-safe */
    return UACPI_STATUS_OK;
}

static bool work_idle(void *o)
{
    UNUSED(o);
    uint64_t f = spin_lock_irqsave(&work_lock);
    bool idle = work_head == work_tail && !work_running;
    spin_unlock_irqrestore(&work_lock, f);
    return idle;
}

uacpi_status uacpi_kernel_wait_for_work_completion(void)
{
    if (sched_current() == worker)
        return UACPI_STATUS_OK; /* called from a work item: would wait for itself */
    wait_until(&work_wait_obj, work_idle, 0xFFFF);
    return UACPI_STATUS_OK;
}

uint64_t acpi_work_done(void) { return work_done; }
uint64_t acpi_work_dropped(void) { return work_dropped; }

/* Runs one queued item if there is one (also used by the poller). */
static bool run_one(void)
{
    uint64_t f = spin_lock_irqsave(&work_lock);
    if (work_head == work_tail) {
        spin_unlock_irqrestore(&work_lock, f);
        return false;
    }
    uacpi_work_handler fn = work[work_head % WORK_MAX].fn;
    uacpi_handle ctx = work[work_head % WORK_MAX].ctx;
    work_head++;
    work_running = 1;
    spin_unlock_irqrestore(&work_lock, f);
    fn(ctx);
    f = spin_lock_irqsave(&work_lock);
    work_running = 0;
    work_done++;
    spin_unlock_irqrestore(&work_lock, f);
    sched_wake_all(&work_wait_obj);
    return true;
}

/* The worker also drives the periodic device poll (acpi_aml.c). */
static void worker_main(void *arg)
{
    UNUSED(arg);
    for (;;) {
        while (run_one())
            ;
        uint64_t wait = acpi_aml_poll(); /* ms until the next poll, 0 = none */
        uint64_t f = irq_save();
        uint64_t pf = spin_lock_irqsave(&work_lock);
        bool empty = work_head == work_tail;
        spin_unlock_irqrestore(&work_lock, pf);
        if (empty)
            sched_block(wait);
        irq_restore(f);
    }
}

bool acpi_os_start_worker(void)
{
    worker = task_create("acpi", worker_main, NULL, NULL);
    /* GPE methods and Notify handlers must be able to finish while the
     * other tasks are frozen for S3: uACPI waits for them when it disables
     * GPEs before sleep (Linux keeps kacpid running for the same reason). */
    if (worker)
        worker->freeze_exempt = true;
    return worker != NULL;
}

void acpi_os_kick_worker(void) { sched_wake(worker); }
