/* 1.4: AML interpreter fuzzer. The input is the body of a DSDT (AML byte
 * code). The harness wraps it in RSDP/XSDT/FADT/FACS/DSDT tables in host
 * memory and runs what the kernel runs on a real machine (drivers/acpi_aml.c):
 * uACPI initialisation, namespace load and _STA/_INI, the \_Sx packages,
 * _PTS(3)/_WAK(3), every device's _PRT (with link-device _CRS), battery
 * _BIF/_BIX/_BST, _LID, _PSR, backlight _BCL/_BCM, processor _PSS/_PCT,
 * each decoded by kernel/drivers/acpi_power.c; then a few SCIs (status
 * registers read the fuzzer's stable pseudo-random values) and queued
 * Notify/GPE work. Everything is torn down with uacpi_state_reset, so
 * ASan sees leaks and use-after-free across the whole lifecycle. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uacpi/acpi.h>
#include <uacpi/uacpi.h>
#include <uacpi/context.h>
#include <uacpi/event.h>
#include <uacpi/notify.h>
#include <uacpi/sleep.h>
#include <uacpi/namespace.h>
#include <uacpi/resources.h>
#include <uacpi/utilities.h>
#include "fuzz_aml.h"
#include "drivers/acpi_power.h"

static uint8_t csum(const void *p, size_t n)
{
    const uint8_t *b = p;
    uint8_t s = 0;
    for (size_t i = 0; i < n; i++)
        s += b[i];
    return (uint8_t)(0x100 - s);
}

static void hdr(struct acpi_sdt_hdr *h, const char *sig, uint32_t len, uint8_t rev)
{
    memcpy(h->signature, sig, 4);
    h->length = len;
    h->revision = rev;
    memcpy(h->oemid, "AURORA", 6);
    memcpy(h->oem_table_id, "FUZZTBL ", 8);
}

static uacpi_status on_notify(uacpi_handle ctx, uacpi_namespace_node *node, uacpi_u64 value)
{
    (void)ctx;
    (void)node;
    (void)value;
    return UACPI_STATUS_OK;
}

static uacpi_interrupt_ret on_button(uacpi_handle ctx)
{
    (void)ctx;
    return UACPI_INTERRUPT_HANDLED;
}

/* What drivers/acpi_aml.c evaluates, with the same decoders. */
static uacpi_iteration_decision per_device(void *u, uacpi_namespace_node *n, uacpi_u32 depth)
{
    (void)u;
    (void)depth;
    uacpi_object *o = NULL;
    struct acpi_battery_info bi;
    struct acpi_battery_status bs;
    struct acpi_backlight_levels bl;
    struct acpi_pstate ps[ACPI_MAX_PSTATES];
    struct acpi_perf_reg ctl, sts;
    uacpi_u64 v;
    if (uacpi_eval_simple_package(n, "_BIX", &o) == UACPI_STATUS_OK)
        acpi_decode_bix(o, &bi);
    uacpi_object_unref(o);
    o = NULL;
    if (uacpi_eval_simple_package(n, "_BIF", &o) == UACPI_STATUS_OK && !acpi_decode_bif(o, &bi)) {
        uacpi_object_unref(o);
        o = NULL;
        if (uacpi_eval_simple_package(n, "_BST", &o) == UACPI_STATUS_OK && !acpi_decode_bst(o, &bs))
            acpi_battery_percent(&bi, &bs);
    }
    uacpi_object_unref(o);
    o = NULL;
    uacpi_eval_simple_integer(n, "_LID", &v);
    uacpi_eval_simple_integer(n, "_PSR", &v);
    uacpi_eval_simple_integer(n, "_STA", &v);
    if (uacpi_eval_simple_package(n, "_BCL", &o) == UACPI_STATUS_OK && !acpi_decode_bcl(o, &bl)) {
        uacpi_object *arg = uacpi_object_create_integer(bl.level[0]);
        if (arg) {
            uacpi_object_array args = { &arg, 1 };
            uacpi_eval(n, "_BCM", &args, NULL);
            uacpi_object_unref(arg);
        }
        uacpi_eval_simple_integer(n, "_BQC", &v);
    }
    uacpi_object_unref(o);
    o = NULL;
    if (uacpi_eval_simple_package(n, "_PSS", &o) == UACPI_STATUS_OK)
        acpi_decode_pss(o, ps, ACPI_MAX_PSTATES);
    uacpi_object_unref(o);
    o = NULL;
    if (uacpi_eval_simple_package(n, "_PCT", &o) == UACPI_STATUS_OK)
        acpi_decode_pct(o, &ctl, &sts);
    uacpi_object_unref(o);
    uacpi_pci_routing_table *t = NULL;
    if (uacpi_get_pci_routing_table(n, &t) == UACPI_STATUS_OK && t) {
        for (size_t i = 0; i < t->num_entries && i < 8; i++)
            if (t->entries[i].source) {
                uacpi_resources *r = NULL;
                if (uacpi_get_current_resources(t->entries[i].source, &r) == UACPI_STATUS_OK && r)
                    uacpi_free_resources(r);
            }
        uacpi_free_pci_routing_table(t);
    }
    fuzz_aml_drain_work();
    return UACPI_ITERATION_DECISION_CONTINUE;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size > (1u << 20))
        return 0;
    static uint8_t early[4096];
    struct acpi_rsdp *rsdp = calloc(1, sizeof *rsdp);
    struct { struct acpi_sdt_hdr h; uint64_t ent[1]; } __attribute__((packed)) *xsdt = calloc(1, sizeof *xsdt);
    struct acpi_fadt *fadt = calloc(1, sizeof *fadt);
    struct acpi_facs *facs = calloc(1, sizeof *facs);
    size_t dlen = sizeof(struct acpi_sdt_hdr) + size;
    uint8_t *dsdt = calloc(1, dlen);
    if (!rsdp || !xsdt || !fadt || !facs || !dsdt)
        abort();
    memcpy(dsdt + sizeof(struct acpi_sdt_hdr), data, size);
    hdr((struct acpi_sdt_hdr *)dsdt, "DSDT", (uint32_t)dlen, 2);
    ((struct acpi_sdt_hdr *)dsdt)->checksum = csum(dsdt, dlen);
    memcpy(facs->signature, "FACS", 4);
    facs->length = sizeof *facs;
    hdr(&fadt->hdr, "FACP", sizeof *fadt, 6);
    fadt->pm1a_evt_blk = 0x600;
    fadt->pm1_evt_len = 4;
    fadt->pm1a_cnt_blk = 0x604;
    fadt->pm1_cnt_len = 2;
    fadt->pm_tmr_blk = 0x608;
    fadt->pm_tmr_len = 4;
    fadt->gpe0_blk = 0xAFE0;
    fadt->gpe0_blk_len = 4;
    fadt->sci_int = 9;
    fadt->x_dsdt = (uint64_t)(uintptr_t)dsdt;
    fadt->x_firmware_ctrl = (uint64_t)(uintptr_t)facs;
    fadt->hdr.checksum = csum(fadt, sizeof *fadt);
    hdr(&xsdt->h, "XSDT", sizeof *xsdt, 1);
    xsdt->ent[0] = (uint64_t)(uintptr_t)fadt;
    xsdt->h.checksum = csum(xsdt, sizeof *xsdt);
    memcpy(rsdp->signature, "RSD PTR ", 8);
    memcpy(rsdp->oemid, "AURORA", 6);
    rsdp->revision = 2;
    rsdp->length = sizeof *rsdp;
    rsdp->xsdt_addr = (uint64_t)(uintptr_t)xsdt;
    rsdp->checksum = csum(rsdp, 20);
    rsdp->extended_checksum = csum(rsdp, sizeof *rsdp);
    fuzz_nblobs = 0;
    struct fuzz_blob b[] = { { rsdp, sizeof *rsdp }, { xsdt, sizeof *xsdt }, { fadt, sizeof *fadt },
                             { facs, sizeof *facs }, { dsdt, dlen } };
    for (size_t i = 0; i < sizeof b / sizeof b[0]; i++)
        fuzz_blobs[fuzz_nblobs++] = b[i];
    fuzz_rsdp_addr = (uint64_t)(uintptr_t)rsdp;
    fuzz_io_seed = size ? (uint32_t)data[size / 2] * 0x01000193u ^ (uint32_t)size : 1;
    (void)early;

    uacpi_context_set_loop_timeout(1);
    if (uacpi_initialize(UACPI_FLAG_NO_ACPI_MODE) == UACPI_STATUS_OK) {
        uacpi_install_notify_handler(uacpi_namespace_root(), on_notify, NULL);
        if (uacpi_namespace_load() == UACPI_STATUS_OK) {
            uacpi_set_interrupt_model(UACPI_INTERRUPT_MODEL_IOAPIC);
            if (uacpi_namespace_initialize() == UACPI_STATUS_OK) {
                uacpi_install_fixed_event_handler(UACPI_FIXED_EVENT_POWER_BUTTON, on_button, NULL);
                uacpi_finalize_gpe_initialization();
                for (int i = 0; i <= 5; i++) {
                    char name[6] = { '\\', '_', 'S', (char)('0' + i), '_', 0 };
                    uacpi_object *o = NULL;
                    uacpi_eval_simple_package(NULL, name, &o);
                    uacpi_object_unref(o);
                }
                uacpi_namespace_for_each_child(uacpi_namespace_root(), per_device, NULL,
                                               UACPI_OBJECT_DEVICE_BIT | UACPI_OBJECT_PROCESSOR_BIT,
                                               UACPI_MAX_DEPTH_ANY, NULL);
                uacpi_prepare_for_sleep_state(UACPI_SLEEP_STATE_S3);
                uacpi_prepare_for_wake_from_sleep_state(UACPI_SLEEP_STATE_S3);
                uacpi_wake_from_sleep_state(UACPI_SLEEP_STATE_S3);
                for (int k = 0; k < 3 && fuzz_sci_fn; k++) {
                    fuzz_io_seed = fuzz_io_seed * 1103515245u + 12345u;
                    fuzz_sci_fn(fuzz_sci_ctx);
                    fuzz_aml_drain_work();
                }
            }
        }
    }
    fuzz_aml_drain_work();
    uacpi_state_reset();
    fuzz_aml_free_scratch();
    free(rsdp);
    free(xsdt);
    free(fadt);
    free(facs);
    free(dsdt);
    return 0;
}
