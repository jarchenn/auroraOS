/* 1.4: uACPI's kernel API for the host-side AML fuzzer (fuzz_aml.c).
 *
 * Nothing touches real hardware: port and PCI reads return a value derived
 * from the access (stable per input), writes are dropped; memory outside
 * the tables the harness built is a zeroed scratch buffer per mapping, so
 * an operation region at any address the input names is safe. Time is a
 * counter that advances on every query, so AML loops and timeouts end
 * quickly. Work items (Notify handlers, GPE methods) are queued and run
 * by fuzz_aml_drain_work(). Single-threaded: locks only count. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uacpi/kernel_api.h>
#include <uacpi/status.h>
#include "fuzz_aml.h"

uint64_t fuzz_rsdp_addr;
struct fuzz_blob fuzz_blobs[FUZZ_MAX_BLOBS];
int fuzz_nblobs;
uint32_t fuzz_io_seed;

static uint64_t fake_ns;

uacpi_status uacpi_kernel_get_rsdp(uacpi_phys_addr *out)
{
    *out = fuzz_rsdp_addr;
    return UACPI_STATUS_OK;
}

#define MAX_SCRATCH 64
static struct {
    void *p;
} scratch[MAX_SCRATCH];

void *uacpi_kernel_map(uacpi_phys_addr addr, uacpi_size len)
{
    for (int i = 0; i < fuzz_nblobs; i++) {
        uint64_t b = (uint64_t)(uintptr_t)fuzz_blobs[i].p;
        if (addr >= b && addr + len >= addr && addr + len <= b + fuzz_blobs[i].len)
            return (void *)(uintptr_t)addr;
    }
    if (len == 0 || len > (1u << 20))
        return UACPI_MAP_FAILED;
    for (int i = 0; i < MAX_SCRATCH; i++)
        if (!scratch[i].p) {
            scratch[i].p = calloc(1, len);
            return scratch[i].p ? scratch[i].p : UACPI_MAP_FAILED;
        }
    return UACPI_MAP_FAILED;
}

void uacpi_kernel_unmap(void *addr, uacpi_size len)
{
    (void)len;
    for (int i = 0; i < MAX_SCRATCH; i++)
        if (scratch[i].p == addr) {
            free(scratch[i].p);
            scratch[i].p = NULL;
            return;
        }
}

void fuzz_aml_free_scratch(void)
{
    for (int i = 0; i < MAX_SCRATCH; i++) {
        free(scratch[i].p);
        scratch[i].p = NULL;
    }
}

void uacpi_kernel_log(uacpi_log_level lvl, const uacpi_char *msg)
{
    (void)lvl;
    (void)msg; /* quiet: the fuzzer runs millions of inputs */
}

static uint32_t mix(uint64_t a)
{
    a ^= fuzz_io_seed;
    a *= 0x9E3779B97F4A7C15ull;
    return (uint32_t)(a >> 32);
}

uacpi_status uacpi_kernel_pci_device_open(uacpi_pci_address a, uacpi_handle *out)
{
    *out = (uacpi_handle)(uintptr_t)(1 + ((uintptr_t)a.bus << 8 | a.device << 3 | a.function));
    return UACPI_STATUS_OK;
}
void uacpi_kernel_pci_device_close(uacpi_handle h) { (void)h; }
#define PCIRD(T, name)                                                              \
    uacpi_status name(uacpi_handle h, uacpi_size off, T *v)                         \
    {                                                                               \
        *v = (T)mix((uint64_t)(uintptr_t)h << 16 | off);                            \
        return UACPI_STATUS_OK;                                                     \
    }
#define PCIWR(T, name)                                                              \
    uacpi_status name(uacpi_handle h, uacpi_size off, T v)                          \
    {                                                                               \
        (void)h; (void)off; (void)v;                                                \
        return UACPI_STATUS_OK;                                                     \
    }
PCIRD(uacpi_u8, uacpi_kernel_pci_read8)
PCIRD(uacpi_u16, uacpi_kernel_pci_read16)
PCIRD(uacpi_u32, uacpi_kernel_pci_read32)
PCIWR(uacpi_u8, uacpi_kernel_pci_write8)
PCIWR(uacpi_u16, uacpi_kernel_pci_write16)
PCIWR(uacpi_u32, uacpi_kernel_pci_write32)

uacpi_status uacpi_kernel_io_map(uacpi_io_addr base, uacpi_size len, uacpi_handle *out)
{
    (void)len;
    *out = (uacpi_handle)(uintptr_t)(base + 1);
    return UACPI_STATUS_OK;
}
void uacpi_kernel_io_unmap(uacpi_handle h) { (void)h; }
#define IORD(T, name)                                                               \
    uacpi_status name(uacpi_handle h, uacpi_size off, T *v)                         \
    {                                                                               \
        *v = (T)mix(0x10000000ull | ((uintptr_t)h + off));                          \
        return UACPI_STATUS_OK;                                                     \
    }
IORD(uacpi_u8, uacpi_kernel_io_read8)
IORD(uacpi_u16, uacpi_kernel_io_read16)
IORD(uacpi_u32, uacpi_kernel_io_read32)
PCIWR(uacpi_u8, uacpi_kernel_io_write8)
PCIWR(uacpi_u16, uacpi_kernel_io_write16)
PCIWR(uacpi_u32, uacpi_kernel_io_write32)

void *uacpi_kernel_alloc(uacpi_size size) { return size ? malloc(size) : NULL; }
void uacpi_kernel_free(void *mem) { free(mem); }

uacpi_u64 uacpi_kernel_get_nanoseconds_since_boot(void) { return fake_ns += 1000000; }
void uacpi_kernel_stall(uacpi_u8 usec) { fake_ns += usec * 1000ull; }
void uacpi_kernel_sleep(uacpi_u64 msec) { fake_ns += msec * 1000000ull; }

struct cnt {
    int n;
};
uacpi_handle uacpi_kernel_create_mutex(void) { return calloc(1, sizeof(struct cnt)); }
void uacpi_kernel_free_mutex(uacpi_handle h) { free(h); }
uacpi_handle uacpi_kernel_create_event(void) { return calloc(1, sizeof(struct cnt)); }
void uacpi_kernel_free_event(uacpi_handle h) { free(h); }
uacpi_thread_id uacpi_kernel_get_thread_id(void) { return (uacpi_thread_id)(uintptr_t)1; }
uacpi_interrupt_state uacpi_kernel_disable_interrupts(void) { return 0; }
void uacpi_kernel_restore_interrupts(uacpi_interrupt_state s) { (void)s; }

uacpi_status uacpi_kernel_acquire_mutex(uacpi_handle h, uacpi_u16 timeout)
{
    struct cnt *c = h;
    if (c->n && timeout != 0xFFFF)
        return UACPI_STATUS_TIMEOUT; /* single thread: someone holds it forever */
    c->n++;
    return UACPI_STATUS_OK;
}
void uacpi_kernel_release_mutex(uacpi_handle h)
{
    struct cnt *c = h;
    if (c->n)
        c->n--;
}
uacpi_bool uacpi_kernel_wait_for_event(uacpi_handle h, uacpi_u16 timeout)
{
    (void)timeout;
    struct cnt *c = h;
    if (c->n) {
        c->n--;
        return UACPI_TRUE;
    }
    fake_ns += 1000000;
    return UACPI_FALSE;
}
void uacpi_kernel_signal_event(uacpi_handle h) { ((struct cnt *)h)->n++; }
void uacpi_kernel_reset_event(uacpi_handle h) { ((struct cnt *)h)->n = 0; }

uacpi_status uacpi_kernel_handle_firmware_request(uacpi_firmware_request *r)
{
    (void)r;
    return UACPI_STATUS_OK;
}

uacpi_interrupt_handler fuzz_sci_fn;
uacpi_handle fuzz_sci_ctx;

uacpi_status uacpi_kernel_install_interrupt_handler(uacpi_u32 irq, uacpi_interrupt_handler fn, uacpi_handle ctx,
                                                    uacpi_handle *out)
{
    fuzz_sci_fn = fn;
    fuzz_sci_ctx = ctx;
    *out = (uacpi_handle)(uintptr_t)(irq + 1);
    return UACPI_STATUS_OK;
}
uacpi_status uacpi_kernel_uninstall_interrupt_handler(uacpi_interrupt_handler fn, uacpi_handle h)
{
    (void)fn;
    (void)h;
    fuzz_sci_fn = NULL;
    return UACPI_STATUS_OK;
}

uacpi_handle uacpi_kernel_create_spinlock(void) { return calloc(1, 1); }
void uacpi_kernel_free_spinlock(uacpi_handle h) { free(h); }
uacpi_cpu_flags uacpi_kernel_lock_spinlock(uacpi_handle h)
{
    (void)h;
    return 0;
}
void uacpi_kernel_unlock_spinlock(uacpi_handle h, uacpi_cpu_flags f)
{
    (void)h;
    (void)f;
}

#define WORK_MAX 64
static struct {
    uacpi_work_handler fn;
    uacpi_handle ctx;
} work[WORK_MAX];
static int nwork;

uacpi_status uacpi_kernel_schedule_work(uacpi_work_type t, uacpi_work_handler fn, uacpi_handle ctx)
{
    (void)t;
    if (nwork >= WORK_MAX)
        return UACPI_STATUS_OUT_OF_MEMORY;
    work[nwork].fn = fn;
    work[nwork].ctx = ctx;
    nwork++;
    return UACPI_STATUS_OK;
}

void fuzz_aml_drain_work(void)
{
    for (int guard = 0; nwork && guard < 256; guard++) {
        uacpi_work_handler fn = work[0].fn;
        uacpi_handle ctx = work[0].ctx;
        memmove(&work[0], &work[1], (size_t)(nwork - 1) * sizeof work[0]);
        nwork--;
        fn(ctx);
    }
    nwork = 0;
}

uacpi_status uacpi_kernel_wait_for_work_completion(void)
{
    fuzz_aml_drain_work();
    return UACPI_STATUS_OK;
}
