/* 1.4: ACPI namespace services on top of uACPI (see drivers/acpi_aml.h).
 *
 * Context rules: everything here runs in task context under the BKL (task 0
 * at boot, the power task for sleep, the "acpi" worker for GPE methods,
 * Notify handlers and the device poll), except the fixed power-button
 * handler, which runs in the SCI and only posts an event. Device state is
 * protected by `dev_lock` so snapshots can be taken from system calls. */
#include <uacpi/uacpi.h>
#include <uacpi/event.h>
#include <uacpi/notify.h>
#include <uacpi/sleep.h>
#include <uacpi/utilities.h>
#include <uacpi/namespace.h>
#include <uacpi/resources.h>
#include <uacpi/status.h>
#include "drivers/acpi_aml.h"
#include "drivers/acpi.h"
#include "drivers/acpi_tables.h"
#include "drivers/apic.h"
#include "core/power.h"
#include "core/log.h"
#include "core/sched.h"
#include "core/spinlock.h"
#include "core/time.h"
#include "arch/x86_64/io.h"
#include "lib.h"

static bool ready;
static DEFINE_SPINLOCK(dev_lock, "acpi-dev");

bool acpi_aml_ready(void) { return ready; }

#define POLL_MS 1000

struct battery {
    uacpi_namespace_node *node;
    char path[32];
    bool present, info_dirty;
    struct acpi_battery_info info;
    struct acpi_battery_status st;
    int percent;
};
static struct battery bats[2];
static int nbats;
static uacpi_namespace_node *lid_node, *ac_node, *bl_node, *cpu0_node;
static bool lid_open = true, ac_online, lid_known, ac_known;
static struct acpi_backlight_levels bl_levels;
static int brightness = -1;
static volatile bool dirty = true;
static uint64_t next_poll, polls, notifies, gpes_seen;

static const char *st_str(uacpi_status s) { return uacpi_status_to_string(s); }

static void node_path(uacpi_namespace_node *n, char *buf, size_t cap)
{
    const uacpi_char *p = uacpi_namespace_node_generate_absolute_path(n);
    str_copy(buf, p ? p : "?", cap);
    if (p)
        uacpi_free_absolute_path(p);
}

/* ---- events -------------------------------------------------------------- */
static uacpi_interrupt_ret on_power_button(uacpi_handle ctx)
{
    UNUSED(ctx);
    power_button_event(); /* IRQ-safe */
    return UACPI_INTERRUPT_HANDLED;
}

/* Every Notify() in the namespace arrives here (installed on the root),
 * in the "acpi" worker. */
static uacpi_status on_notify(uacpi_handle ctx, uacpi_namespace_node *node, uacpi_u64 value)
{
    UNUSED(ctx);
    char path[40];
    node_path(node, path, sizeof path);
    notifies++;
    klog("acpi: Notify(%s, 0x%llx)", path, (unsigned long long)value);
    power_event("notify %s 0x%llx", path, (unsigned long long)value);
    TEST_EVENT("ACPI_NOTIFY node=%s value=0x%llx", path, (unsigned long long)value);
    for (int i = 0; i < nbats; i++)
        if (node == bats[i].node && value == 0x81)
            bats[i].info_dirty = true;
    dirty = true; /* re-read devices at the end of this work item */
    return UACPI_STATUS_OK;
}

/* ---- device discovery ------------------------------------------------------ */
static uacpi_iteration_decision found_battery(void *u, uacpi_namespace_node *n, uacpi_u32 depth)
{
    UNUSED(u);
    UNUSED(depth);
    if (nbats < (int)ARRAY_LEN(bats)) {
        bats[nbats].node = n;
        bats[nbats].info_dirty = true;
        bats[nbats].percent = -1;
        node_path(n, bats[nbats].path, sizeof bats[nbats].path);
        klog("acpi: battery %s", bats[nbats].path);
        nbats++;
    }
    return UACPI_ITERATION_DECISION_CONTINUE;
}

static uacpi_iteration_decision found_one(void *u, uacpi_namespace_node *n, uacpi_u32 depth)
{
    UNUSED(depth);
    uacpi_namespace_node **slot = u;
    if (!*slot)
        *slot = n;
    return UACPI_ITERATION_DECISION_CONTINUE;
}

static bool has_child(uacpi_namespace_node *n, const char *name)
{
    uacpi_namespace_node *c = NULL;
    return uacpi_namespace_node_find(n, name, &c) == UACPI_STATUS_OK && c;
}

static uacpi_iteration_decision find_backlight(void *u, uacpi_namespace_node *n, uacpi_u32 depth)
{
    UNUSED(u);
    UNUSED(depth);
    if (!bl_node && has_child(n, "_BCL") && has_child(n, "_BCM"))
        bl_node = n;
    if (!cpu0_node && has_child(n, "_PSS") && has_child(n, "_PCT"))
        cpu0_node = n;
    return UACPI_ITERATION_DECISION_CONTINUE;
}

static void discover_devices(void)
{
    uacpi_find_devices("PNP0C0A", found_battery, NULL);
    uacpi_find_devices("PNP0C0D", found_one, &lid_node);
    uacpi_find_devices("ACPI0003", found_one, &ac_node);
    uacpi_namespace_for_each_child(uacpi_namespace_root(), find_backlight, NULL,
                                   UACPI_OBJECT_DEVICE_BIT | UACPI_OBJECT_PROCESSOR_BIT, UACPI_MAX_DEPTH_ANY, NULL);
    char p[40];
    if (lid_node) {
        node_path(lid_node, p, sizeof p);
        klog("acpi: lid %s", p);
    }
    if (ac_node) {
        node_path(ac_node, p, sizeof p);
        klog("acpi: AC adapter %s", p);
    }
    if (bl_node) {
        uacpi_object *o = NULL;
        if (uacpi_eval_simple_package(bl_node, "_BCL", &o) == UACPI_STATUS_OK && !acpi_decode_bcl(o, &bl_levels)) {
            node_path(bl_node, p, sizeof p);
            klog("acpi: backlight %s, %d levels %u-%u", p, bl_levels.count, bl_levels.level[0],
                 bl_levels.level[bl_levels.count - 1]);
        } else {
            klog("acpi: backlight _BCL unusable; ignored");
            bl_node = NULL;
        }
        uacpi_object_unref(o);
        uint64_t cur;
        if (bl_node && uacpi_eval_simple_integer(bl_node, "_BQC", &cur) == UACPI_STATUS_OK && cur <= 100)
            brightness = (int)cur;
    }
    if (cpu0_node) {
        node_path(cpu0_node, p, sizeof p);
        klog("acpi: processor performance objects (_PSS/_PCT) on %s", p);
    }
    TEST_EVENT("ACPI_DEVICES batteries=%d lid=%d ac=%d backlight=%d pss=%d", nbats, lid_node ? 1 : 0,
               ac_node ? 1 : 0, bl_node ? 1 : 0, cpu0_node ? 1 : 0);
}

/* ---- polling ---------------------------------------------------------------- */
static void poll_battery(struct battery *b)
{
    uint64_t sta = 0xF;
    uacpi_status s = uacpi_eval_simple_integer(b->node, "_STA", &sta);
    bool present = (s == UACPI_STATUS_NOT_FOUND) || (s == UACPI_STATUS_OK && (sta & 0x10));
    if (present != b->present) {
        b->present = present;
        b->info_dirty = true;
        power_event("battery %s %s", b->path, present ? "inserted" : "removed");
    }
    if (!present) {
        uint64_t f = spin_lock_irqsave(&dev_lock);
        b->percent = -1;
        b->st.valid = false;
        spin_unlock_irqrestore(&dev_lock, f);
        return;
    }
    if (b->info_dirty) {
        struct acpi_battery_info bi;
        uacpi_object *o = NULL;
        int r = -1;
        if (uacpi_eval_simple_package(b->node, "_BIX", &o) == UACPI_STATUS_OK)
            r = acpi_decode_bix(o, &bi);
        uacpi_object_unref(o);
        o = NULL;
        if (r && uacpi_eval_simple_package(b->node, "_BIF", &o) == UACPI_STATUS_OK)
            r = acpi_decode_bif(o, &bi);
        uacpi_object_unref(o);
        if (r)
            klog("acpi: %s: no usable _BIX/_BIF (%d)", b->path, r);
        uint64_t f = spin_lock_irqsave(&dev_lock);
        if (!r)
            b->info = bi;
        b->info_dirty = false;
        spin_unlock_irqrestore(&dev_lock, f);
        if (!r)
            klog("acpi: %s: %s, design %u, full %u %s, model \"%s\"", b->path, bi.bix ? "_BIX" : "_BIF",
                 bi.design_capacity, bi.last_full_capacity, bi.power_unit ? "mAh" : "mWh", bi.model);
    }
    struct acpi_battery_status bs;
    uacpi_object *o = NULL;
    int r = -1;
    if (uacpi_eval_simple_package(b->node, "_BST", &o) == UACPI_STATUS_OK)
        r = acpi_decode_bst(o, &bs);
    uacpi_object_unref(o);
    if (r)
        return;
    uint64_t f = spin_lock_irqsave(&dev_lock);
    struct acpi_battery_status old = b->st;
    int oldpct = b->percent;
    b->st = bs;
    b->percent = acpi_battery_percent(&b->info, &bs);
    int pct = b->percent;
    spin_unlock_irqrestore(&dev_lock, f);
    if (!old.valid || old.state != bs.state || oldpct != pct) {
        const char *state = (bs.state & ACPI_BST_CHARGING) ? "charging"
                            : (bs.state & ACPI_BST_DISCHARGING) ? "discharging" : "idle";
        power_event("battery %s pct=%d state=%s%s", b->path, pct, state,
                    (bs.state & ACPI_BST_CRITICAL) ? " critical" : "");
    }
}

static void poll_devices(void)
{
    polls++;
    uint64_t v;
    if (lid_node && uacpi_eval_simple_integer(lid_node, "_LID", &v) == UACPI_STATUS_OK) {
        bool open = v != 0;
        if (!lid_known || open != lid_open) {
            bool first = !lid_known;
            uint64_t f = spin_lock_irqsave(&dev_lock);
            lid_open = open;
            lid_known = true;
            spin_unlock_irqrestore(&dev_lock, f);
            if (!first)
                power_lid_event(open);
            else
                klog("acpi: lid is %s", open ? "open" : "closed");
        }
    }
    if (ac_node && uacpi_eval_simple_integer(ac_node, "_PSR", &v) == UACPI_STATUS_OK) {
        bool on = v != 0;
        if (!ac_known || on != ac_online) {
            uint64_t f = spin_lock_irqsave(&dev_lock);
            ac_online = on;
            ac_known = true;
            spin_unlock_irqrestore(&dev_lock, f);
            power_event("ac %s", on ? "online" : "offline");
        }
    }
    for (int i = 0; i < nbats; i++)
        poll_battery(&bats[i]);
}

uint64_t acpi_aml_poll(void)
{
    if (!ready)
        return 0;
    if (!lid_node && !ac_node && !nbats)
        return 0; /* nothing to watch: block until work arrives */
    uint64_t now = time_ms();
    if (dirty || now >= next_poll) {
        dirty = false;
        poll_devices();
        next_poll = time_ms() + POLL_MS;
        now = time_ms();
    }
    return next_poll > now ? next_poll - now : 1;
}

/* ---- PCI interrupt routing (_PRT) ----------------------------------------- */
#define MAX_ROUTES 64
#define MAX_LINKS 8
static struct link {
    uacpi_namespace_node *node;
    uacpi_resources *crs; /* current settings, re-applied by _SRS after S3 */
    uint32_t gsi;
    bool level, active_low, ok;
} links[MAX_LINKS];
static int nlinks;
static struct route {
    uint8_t dev, pin; /* pin 0-3 */
    uint32_t gsi;
    bool level, active_low;
} routes[MAX_ROUTES];
static int nroutes;

static struct link *link_for(uacpi_namespace_node *n)
{
    for (int i = 0; i < nlinks; i++)
        if (links[i].node == n)
            return &links[i];
    if (nlinks >= MAX_LINKS)
        return NULL;
    struct link *l = &links[nlinks++];
    l->node = n;
    uacpi_resources *res = NULL;
    if (uacpi_get_current_resources(n, &res) != UACPI_STATUS_OK || !res)
        return l;
    for (uacpi_resource *r = res->entries; (uint8_t *)r < (uint8_t *)res->entries + res->length;
         r = UACPI_NEXT_RESOURCE(r)) {
        if (r->type == UACPI_RESOURCE_TYPE_END_TAG || !r->length)
            break;
        if (r->type == UACPI_RESOURCE_TYPE_IRQ && r->irq.num_irqs) {
            l->gsi = r->irq.irqs[0];
            l->level = r->irq.triggering == UACPI_TRIGGERING_LEVEL;
            l->active_low = r->irq.polarity == UACPI_POLARITY_ACTIVE_LOW;
            l->ok = true;
            break;
        }
        if (r->type == UACPI_RESOURCE_TYPE_EXTENDED_IRQ && r->extended_irq.num_irqs) {
            l->gsi = r->extended_irq.irqs[0];
            l->level = r->extended_irq.triggering == UACPI_TRIGGERING_LEVEL;
            l->active_low = r->extended_irq.polarity == UACPI_POLARITY_ACTIVE_LOW;
            l->ok = true;
            break;
        }
    }
    l->crs = res;
    return l;
}

static void load_prt(void)
{
    uacpi_namespace_node *root = NULL;
    uacpi_find_devices("PNP0A03", found_one, &root);
    if (!root)
        uacpi_find_devices("PNP0A08", found_one, &root);
    if (!root)
        return;
    uacpi_pci_routing_table *t = NULL;
    uacpi_status s = uacpi_get_pci_routing_table(root, &t);
    if (s != UACPI_STATUS_OK || !t) {
        klog("acpi: no _PRT on the PCI root bridge (%s)", st_str(s));
        return;
    }
    for (size_t i = 0; i < t->num_entries && nroutes < MAX_ROUTES; i++) {
        uacpi_pci_routing_table_entry *e = &t->entries[i];
        struct route r = { .dev = (uint8_t)(e->address >> 16), .pin = e->pin };
        if (e->pin > 3 || (e->address & 0xFFFF) != 0xFFFF)
            continue;
        if (e->source) {
            struct link *l = link_for(e->source);
            if (!l || !l->ok)
                continue;
            r.gsi = l->gsi;
            r.level = l->level;
            r.active_low = l->active_low;
        } else {
            r.gsi = e->index; /* hard-wired GSI: level, active low (ACPI 6.2.13) */
            r.level = true;
            r.active_low = true;
        }
        routes[nroutes++] = r;
    }
    uacpi_free_pci_routing_table(t);
    klog("acpi: _PRT: %d route(s) through %d link device(s)", nroutes, nlinks);
}

bool acpi_pci_route(uint8_t bus, uint8_t dev, uint8_t pin, uint32_t *gsi, bool *level, bool *active_low)
{
    if (!ready || bus != 0 || pin < 1 || pin > 4)
        return false; /* devices behind bridges: not routed (no bridge _PRT walk) */
    for (int i = 0; i < nroutes; i++)
        if (routes[i].dev == dev && routes[i].pin == pin - 1) {
            *gsi = routes[i].gsi;
            *level = routes[i].level;
            *active_low = routes[i].active_low;
            return true;
        }
    return false;
}

/* Link devices lose their programming in S3 (the chipset is reset):
 * write back the settings read at boot through _SRS. */
static void restore_links(void)
{
    for (int i = 0; i < nlinks; i++) {
        if (!links[i].crs || !has_child(links[i].node, "_SRS"))
            continue;
        uacpi_status s = uacpi_set_resources(links[i].node, links[i].crs);
        if (s != UACPI_STATUS_OK) {
            char p[40];
            node_path(links[i].node, p, sizeof p);
            klog("acpi: _SRS on %s failed after resume (%s)", p, st_str(s));
        }
    }
}

/* ---- sleep ----------------------------------------------------------------- */
static bool sx_supported[6];

bool acpi_sleep_state_supported(int state) { return ready && state >= 0 && state <= 5 && sx_supported[state]; }

int acpi_sleep_prepare(int state)
{
    uacpi_status s = uacpi_prepare_for_sleep_state((uacpi_sleep_state)state);
    if (s != UACPI_STATUS_OK) {
        klog("acpi: preparing for S%d failed: %s", state, st_str(s));
        return -1;
    }
    /* Only wake-capable GPEs stay armed while asleep. */
    uacpi_disable_all_gpes();
    uacpi_enable_all_wake_gpes();
    return 0;
}

int acpi_sleep_enter(int state, uint32_t waking_vector)
{
    if (state == 3) {
        uacpi_status s = uacpi_set_waking_vector(waking_vector, 0);
        if (s != UACPI_STATUS_OK) {
            klog("acpi: cannot set the FACS waking vector: %s", st_str(s));
            return -1;
        }
    }
    uacpi_status s = uacpi_enter_sleep_state((uacpi_sleep_state)state);
    /* S1-S3 return here only on failure (on QEMU and real machines the CPU
     * stops at the SLP_EN write and comes back through the waking vector). */
    return s == UACPI_STATUS_OK ? 0 : -1;
}

void acpi_sleep_early_wake(int state)
{
    /* SCI_EN is cleared by the reset; firmware normally sets it again, but
     * re-enter ACPI mode if it did not. */
    const struct acpi_info *ai = acpi_info();
    if (ai && ai->pm1a_cnt && ai->smi_cmd && ai->acpi_enable && !(inw((uint16_t)ai->pm1a_cnt) & 1)) {
        outb((uint16_t)ai->smi_cmd, ai->acpi_enable);
        for (int i = 0; i < 100000 && !(inw((uint16_t)ai->pm1a_cnt) & 1); i++)
            io_wait();
    }
    uacpi_prepare_for_wake_from_sleep_state((uacpi_sleep_state)state);
}

void acpi_sleep_finish_wake(int state)
{
    restore_links();
    uacpi_status s = uacpi_wake_from_sleep_state((uacpi_sleep_state)state);
    if (s != UACPI_STATUS_OK)
        klog("acpi: _WAK failed: %s", st_str(s));
    uacpi_disable_all_gpes();
    uacpi_enable_all_runtime_gpes();
    uacpi_enable_fixed_event(UACPI_FIXED_EVENT_POWER_BUTTON);
    acpi_os_resume_sci();
    for (int i = 0; i < nbats; i++)
        bats[i].info_dirty = true;
    dirty = true;
    acpi_os_kick_worker();
}

void acpi_poweroff_aml(void)
{
    if (!acpi_sleep_state_supported(5))
        return;
    if (uacpi_prepare_for_sleep_state(UACPI_SLEEP_STATE_S5) != UACPI_STATUS_OK)
        return;
    klog("acpi: entering S5 through uACPI");
    cpu_cli();
    uacpi_enter_sleep_state(UACPI_SLEEP_STATE_S5);
    cpu_sti();
}

/* ---- status ------------------------------------------------------------------ */
void acpi_power_snapshot(struct acpi_power_snapshot *out)
{
    memset(out, 0, sizeof *out);
    out->brightness = -1;
    if (!ready)
        return;
    uint64_t f = spin_lock_irqsave(&dev_lock);
    out->nbatteries = nbats;
    for (int i = 0; i < nbats; i++) {
        out->bat[i].present = bats[i].present;
        out->bat[i].percent = bats[i].percent;
        out->bat[i].info = bats[i].info;
        out->bat[i].st = bats[i].st;
        str_copy(out->bat[i].path, bats[i].path, sizeof out->bat[i].path);
    }
    out->have_ac = ac_node && ac_known;
    out->ac_online = ac_online;
    out->have_lid = lid_node && lid_known;
    out->lid_open = lid_open;
    out->have_backlight = bl_node != NULL;
    out->bl = bl_levels;
    out->brightness = brightness;
    out->polls = polls;
    out->notifies = notifies;
    out->gpes = gpes_seen;
    spin_unlock_irqrestore(&dev_lock, f);
    out->sci = acpi_sci_count();
}

int acpi_backlight_set(int level)
{
    if (!bl_node || !bl_levels.count)
        return AE_NODEV;
    if (level < 0 || level > 100)
        return AE_INVAL;
    int best = bl_levels.level[0];
    for (int i = 0; i < bl_levels.count; i++) {
        int d = bl_levels.level[i] - level, bd = best - level;
        if ((d < 0 ? -d : d) < (bd < 0 ? -bd : bd))
            best = bl_levels.level[i];
    }
    uacpi_object *arg = uacpi_object_create_integer((uint64_t)best);
    if (!arg)
        return AE_NOMEM;
    uacpi_object_array args = { &arg, 1 };
    uacpi_status s = uacpi_eval(bl_node, "_BCM", &args, NULL);
    uacpi_object_unref(arg);
    if (s != UACPI_STATUS_OK) {
        klog("acpi: _BCM(%d) failed: %s", best, st_str(s));
        return AE_IO;
    }
    uint64_t cur = (uint64_t)best;
    if (has_child(bl_node, "_BQC") && uacpi_eval_simple_integer(bl_node, "_BQC", &cur) != UACPI_STATUS_OK)
        cur = (uint64_t)best;
    uint64_t f = spin_lock_irqsave(&dev_lock);
    brightness = (int)(cur <= 100 ? cur : (uint64_t)best);
    spin_unlock_irqrestore(&dev_lock, f);
    power_event("backlight %d", brightness);
    return brightness;
}

int acpi_cpu_pstates(struct acpi_pstate *out, int max, struct acpi_perf_reg *ctl, struct acpi_perf_reg *sts)
{
    if (!cpu0_node)
        return 0;
    uacpi_object *o = NULL;
    int n = -1;
    if (uacpi_eval_simple_package(cpu0_node, "_PSS", &o) == UACPI_STATUS_OK)
        n = acpi_decode_pss(o, out, max);
    uacpi_object_unref(o);
    if (n <= 0)
        return n;
    o = NULL;
    int r = -1;
    if (uacpi_eval_simple_package(cpu0_node, "_PCT", &o) == UACPI_STATUS_OK)
        r = acpi_decode_pct(o, ctl, sts);
    uacpi_object_unref(o);
    return r ? r : n;
}

/* ---- initialisation ---------------------------------------------------------- */
bool acpi_aml_init(void)
{
    if (!acpi_rsdp_phys()) {
        klog("acpi: no RSDP; AML interpreter not started");
        return false;
    }
    uint64_t t0 = time_ms();
    uacpi_status s = uacpi_initialize(0);
    if (s != UACPI_STATUS_OK) {
        klog("acpi: uacpi_initialize failed: %s", st_str(s));
        return false;
    }
    if (!acpi_os_start_worker()) {
        klog("acpi: cannot start the acpi task");
        return false;
    }
    s = uacpi_namespace_load();
    if (s != UACPI_STATUS_OK) {
        klog("acpi: loading the namespace failed: %s", st_str(s));
        return false;
    }
    if (apic_active())
        uacpi_set_interrupt_model(UACPI_INTERRUPT_MODEL_IOAPIC); /* \_PIC(1) */
    s = uacpi_namespace_initialize();
    if (s != UACPI_STATUS_OK) {
        klog("acpi: initializing the namespace failed: %s", st_str(s));
        return false;
    }
    uacpi_install_notify_handler(uacpi_namespace_root(), on_notify, NULL);
    s = uacpi_install_fixed_event_handler(UACPI_FIXED_EVENT_POWER_BUTTON, on_power_button, NULL);
    if (s != UACPI_STATUS_OK)
        klog("acpi: fixed power button not available: %s", st_str(s));
    s = uacpi_finalize_gpe_initialization();
    if (s != UACPI_STATUS_OK)
        klog("acpi: GPE initialization: %s", st_str(s));
    for (int i = 0; i <= 5; i++) {
        char name[6] = { '\\', '_', 'S', (char)('0' + i), '_', 0 };
        uacpi_object *o = NULL;
        sx_supported[i] = uacpi_eval_simple_package(NULL, name, &o) == UACPI_STATUS_OK;
        uacpi_object_unref(o);
    }
    load_prt();
    discover_devices();
    ready = true;
    acpi_os_kick_worker();
    klog("acpi: uACPI %s: namespace ready in %llu ms; sleep states:%s%s%s%s", "6.1.1",
         (unsigned long long)(time_ms() - t0), sx_supported[1] ? " S1" : "", sx_supported[3] ? " S3" : "",
         sx_supported[4] ? " S4" : "", sx_supported[5] ? " S5" : "");
    TEST_EVENT("ACPI_AML ok=1 s3=%d s5=%d prt=%d links=%d", sx_supported[3] ? 1 : 0, sx_supported[5] ? 1 : 0,
               nroutes, nlinks);
    return true;
}
