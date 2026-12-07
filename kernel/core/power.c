/* Restart, power-off and (1.4) suspend. Task 0 waits here for a request
 * from SYS_POWER (root), /dev/power or the ACPI power button and lid, syncs
 * /home and resets, powers off or suspends the machine.
 *
 * 1.4 adds the power event stream /dev/power: every reader gets every event
 * posted after it opened the node ("suspend", "resume", "button power",
 * "lid open", "battery ... pct=N", ...), one line per event. Writing a
 * command to it (root) requests an action or changes a policy:
 *   suspend | poweroff | reboot | button=poweroff|suspend|ignore |
 *   lid=suspend|ignore | backlight=N | cpufreq=performance|powersave|N
 * /dev/powerinfo is a text summary (batteries, AC, lid, backlight, sleep,
 * CPU idle and frequency). */
#include "core/power.h"
#include "core/sched.h"
#include "core/log.h"
#include "core/devnode.h"
#include "core/file.h"
#include "core/process.h"
#include "core/spinlock.h"
#include "core/time.h"
#include "arch/cpu.h"
#include "arch/x86_64/io.h"
#include "drivers/acpi.h"
#include "drivers/acpi_aml.h"
#include "drivers/cpuidle.h"
#include "core/devpm.h"
#include "fs/vfs.h"
#include "memory/heap.h"
#include "abi/aurora_abi.h"
#include "lib.h"

static volatile int requested;
static volatile int button_pending;
static struct task *power_task;
static int button_action = POWER_OFF;
static int lid_action = POWER_SUSPEND;

void power_request(int how)
{
    if (how != POWER_RESTART && how != POWER_OFF && how != POWER_SUSPEND)
        return;
    requested = how;
    sched_wake(power_task); /* IRQ-safe */
}

void power_button_event(void)
{
    __atomic_store_n(&button_pending, 1, __ATOMIC_RELEASE);
    sched_wake(power_task); /* IRQ-safe; the event is posted by the power task */
}

/* ---- the event stream ------------------------------------------------------ */
#define EV_MAX 64
#define EV_LEN 112
#define MAX_READERS 16
static struct {
    uint64_t seq;
    char text[EV_LEN];
} evs[EV_MAX];
static uint64_t ev_seq; /* last event posted */
static DEFINE_SPINLOCK(ev_lock, "power-ev");
struct reader {
    bool used;
    uint64_t next; /* next sequence number to deliver */
};
static struct reader readers[MAX_READERS];

uint64_t power_event_seq(void) { return __atomic_load_n(&ev_seq, __ATOMIC_ACQUIRE); }

void power_event(const char *fmt, ...)
{
    char buf[EV_LEN];
    va_list ap;
    va_start(ap, fmt);
    k_vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    uint64_t f = spin_lock_irqsave(&ev_lock);
    uint64_t s = ++ev_seq;
    evs[s % EV_MAX].seq = s;
    str_copy(evs[s % EV_MAX].text, buf, EV_LEN);
    spin_unlock_irqrestore(&ev_lock, f);
    klog("power: event %llu: %s", (unsigned long long)s, buf);
    TEST_EVENT("POWER_EVENT seq=%llu %s", (unsigned long long)s, buf);
    sched_wake_all(&ev_seq);
    file_poll_wake();
}

void power_lid_event(bool open)
{
    power_event("lid %s", open ? "open" : "closed");
    if (!open && lid_action == POWER_SUSPEND)
        power_request(POWER_SUSPEND);
}

static int pw_open(void *ctx, struct file *f)
{
    UNUSED(ctx);
    uint64_t fl = spin_lock_irqsave(&ev_lock);
    for (int i = 0; i < MAX_READERS; i++)
        if (!readers[i].used) {
            readers[i].used = true;
            readers[i].next = ev_seq + 1;
            f->dev8_priv = &readers[i];
            spin_unlock_irqrestore(&ev_lock, fl);
            return 0;
        }
    spin_unlock_irqrestore(&ev_lock, fl);
    return AE_BUSY;
}

static void pw_close(void *ctx, struct file *f)
{
    UNUSED(ctx);
    struct reader *r = f->dev8_priv;
    if (r) {
        uint64_t fl = spin_lock_irqsave(&ev_lock);
        r->used = false;
        spin_unlock_irqrestore(&ev_lock, fl);
    }
}

/* Copies whole lines of pending events; returns bytes (0 if none). */
static size_t take_events(struct reader *r, char *buf, size_t len)
{
    size_t n = 0;
    uint64_t fl = spin_lock_irqsave(&ev_lock);
    if (ev_seq >= EV_MAX && r->next <= ev_seq - EV_MAX) {
        uint64_t lost = ev_seq - EV_MAX + 1 - r->next;
        int k = k_snprintf(buf, len, "dropped %llu\n", (unsigned long long)lost);
        if (k > 0 && (size_t)k < len) {
            n = (size_t)k;
            r->next = ev_seq - EV_MAX + 1;
        }
    }
    while (r->next <= ev_seq) {
        const char *t = evs[r->next % EV_MAX].text;
        size_t l = strlen(t);
        if (n + l + 1 > len)
            break;
        memcpy(buf + n, t, l);
        buf[n + l] = '\n';
        n += l + 1;
        r->next++;
    }
    spin_unlock_irqrestore(&ev_lock, fl);
    return n;
}

static long pw_read(void *ctx, struct file *f, uint64_t pos, void *buf, size_t len)
{
    UNUSED(ctx);
    UNUSED(pos);
    struct reader *r = f->dev8_priv;
    for (;;) {
        uint64_t fl = irq_save();
        sched_set_wait(&ev_seq);
        size_t n = take_events(r, buf, len);
        if (n) {
            sched_set_wait(NULL);
            irq_restore(fl);
            return (long)n;
        }
        if (f->flags & AURORA_O_NONBLOCK) {
            sched_set_wait(NULL);
            irq_restore(fl);
            return AE_AGAIN;
        }
        sched_block(0);
        irq_restore(fl);
        if (task_interrupted(sched_current()))
            return AE_INTR;
    }
}

static int pw_poll(void *ctx, struct file *f, int events)
{
    UNUSED(ctx);
    struct reader *r = f->dev8_priv;
    uint64_t fl = spin_lock_irqsave(&ev_lock);
    bool ready = r && r->next <= ev_seq;
    spin_unlock_irqrestore(&ev_lock, fl);
    return (ready ? AURORA_POLLIN : 0) | (events & AURORA_POLLOUT);
}

static bool word_is(const char *s, size_t n, const char *w)
{
    size_t l = strlen(w);
    return n == l && !memcmp(s, w, l);
}

static long pw_write(void *ctx, struct file *f, uint64_t pos, const void *buf, size_t len)
{
    UNUSED(ctx);
    UNUSED(pos);
    UNUSED(f);
    struct process *p = sched_current()->proc;
    if (p && p->uid != 0)
        return AE_PERM;
    const char *s = buf;
    size_t n = len;
    while (n && (s[n - 1] == '\n' || s[n - 1] == ' '))
        n--;
    if (word_is(s, n, "suspend") || word_is(s, n, "mem") || word_is(s, n, "sleep")) {
        if (!suspend_supported())
            return AE_NOSYS;
        power_request(POWER_SUSPEND);
    } else if (word_is(s, n, "poweroff")) {
        power_request(POWER_OFF);
    } else if (word_is(s, n, "reboot")) {
        power_request(POWER_RESTART);
    } else if (n > 7 && !memcmp(s, "button=", 7)) {
        if (word_is(s + 7, n - 7, "poweroff"))
            button_action = POWER_OFF;
        else if (word_is(s + 7, n - 7, "suspend"))
            button_action = POWER_SUSPEND;
        else if (word_is(s + 7, n - 7, "ignore"))
            button_action = 0;
        else
            return AE_INVAL;
        power_event("policy button=%s", button_action == POWER_OFF ? "poweroff"
                                        : button_action == POWER_SUSPEND ? "suspend" : "ignore");
    } else if (n > 4 && !memcmp(s, "lid=", 4)) {
        if (word_is(s + 4, n - 4, "suspend"))
            lid_action = POWER_SUSPEND;
        else if (word_is(s + 4, n - 4, "ignore"))
            lid_action = 0;
        else
            return AE_INVAL;
        power_event("policy lid=%s", lid_action ? "suspend" : "ignore");
    } else if (n > 8 && !memcmp(s, "cpufreq=", 8)) {
        int r = cpufreq_set_policy(s + 8, n - 8);
        if (r < 0)
            return r;
        power_event("policy cpufreq=%.*s", (int)(n - 8), s + 8);
    } else if (n > 10 && !memcmp(s, "backlight=", 10)) {
        int v = 0;
        for (size_t i = 10; i < n; i++) {
            if (s[i] < '0' || s[i] > '9' || v > 1000)
                return AE_INVAL;
            v = v * 10 + (s[i] - '0');
        }
        int r = acpi_backlight_set(v);
        if (r < 0)
            return r;
    } else {
        return AE_INVAL;
    }
    return (long)len;
}

static const struct dev8_ops power_ops = { .open = pw_open, .close = pw_close, .read = pw_read,
                                           .write = pw_write, .poll = pw_poll };

/* Readers that have not yet consumed event `seq`. */
static int readers_behind(uint64_t seq)
{
    int behind = 0;
    uint64_t fl = spin_lock_irqsave(&ev_lock);
    for (int i = 0; i < MAX_READERS; i++)
        if (readers[i].used && readers[i].next <= seq)
            behind++;
    spin_unlock_irqrestore(&ev_lock, fl);
    return behind;
}

/* ---- /dev/powerinfo -------------------------------------------------------------- */
static long info_read(void *ctx, struct file *f, uint64_t pos, void *buf, size_t len)
{
    UNUSED(ctx);
    UNUSED(f);
    size_t cap = 8192;
    char *t = kmalloc(cap);
    if (!t)
        return AE_NOMEM;
    struct acpi_power_snapshot *sn = kmalloc(sizeof *sn);
    if (!sn) {
        kfree(t);
        return AE_NOMEM;
    }
    acpi_power_snapshot(sn);
    const struct suspend_stats *ss = suspend_stats();
    size_t n = 0;
    n += (size_t)k_snprintf(t + n, cap - n, "sleep s3=%d cycles=%u failures=%u last_suspend_ms=%llu last_resume_ms=%llu%s%s\n",
                            suspend_supported() ? 1 : 0, ss->cycles, ss->failures,
                            (unsigned long long)ss->last_suspend_ms, (unsigned long long)ss->last_resume_ms,
                            ss->last_error[0] ? " last_error=" : "", ss->last_error);
    for (int i = 0; i < sn->nbatteries; i++)
        n += (size_t)k_snprintf(t + n, cap - n,
                                "battery path=%s present=%d pct=%d state=%u rate=%u remaining=%u full=%u design=%u "
                                "voltage=%u unit=%s model=%s\n",
                                sn->bat[i].path, sn->bat[i].present, sn->bat[i].percent, sn->bat[i].st.state,
                                sn->bat[i].st.rate, sn->bat[i].st.remaining, sn->bat[i].info.last_full_capacity,
                                sn->bat[i].info.design_capacity, sn->bat[i].st.voltage,
                                sn->bat[i].info.power_unit ? "mAh" : "mWh",
                                sn->bat[i].info.model[0] ? sn->bat[i].info.model : "-");
    if (sn->have_ac)
        n += (size_t)k_snprintf(t + n, cap - n, "ac online=%d\n", sn->ac_online);
    if (sn->have_lid)
        n += (size_t)k_snprintf(t + n, cap - n, "lid open=%d\n", sn->lid_open);
    if (sn->have_backlight)
        n += (size_t)k_snprintf(t + n, cap - n, "backlight level=%d levels=%d min=%u max=%u\n", sn->brightness,
                                sn->bl.count, sn->bl.level[0], sn->bl.level[sn->bl.count - 1]);
    n += (size_t)k_snprintf(t + n, cap - n, "policy button=%s lid=%s\n",
                            button_action == POWER_OFF ? "poweroff" : button_action == POWER_SUSPEND ? "suspend" : "ignore",
                            lid_action ? "suspend" : "ignore");
    n += (size_t)k_snprintf(t + n, cap - n, "acpi aml=%d sci=%llu notifies=%llu polls=%llu work=%llu work_dropped=%llu events=%llu\n",
                            acpi_aml_ready() ? 1 : 0, (unsigned long long)sn->sci, (unsigned long long)sn->notifies,
                            (unsigned long long)sn->polls, (unsigned long long)acpi_work_done(),
                            (unsigned long long)acpi_work_dropped(),
                            (unsigned long long)power_event_seq());
    n += cpuidle_info(t + n, cap - n);
    n += devpm_info(t + n, cap - n);
    kfree(sn);
    long r = 0;
    if (pos < n) {
        r = (long)MIN((uint64_t)len, n - pos);
        memcpy(buf, t + pos, (size_t)r);
    }
    kfree(t);
    return r;
}

static const struct dev8_ops info_ops = { .read = info_read };

void power_init(void)
{
    dev8_register("/dev/power", &power_ops, NULL, DEV8_STREAM);
    dev8_register("/dev/powerinfo", &info_ops, NULL, 0);
}

/* ---- actions ------------------------------------------------------------------- */
static void do_reboot(void)
{
    int sr = vfs_sync();
    klog("power: restart requested (sync %s; %s)", sr ? vfs_strerror(sr) : "ok",
         vfs_home_persistent() ? "/home is on the data disk" : "RAM files in /home will be lost");
    TEST_EVENT("REBOOT");
    machine_reset(false);
}

/* 2.3: also the panic path of a trial boot (no ACPI there: it logs and
 * may map memory). */
NORETURN void machine_reset(bool from_panic)
{
    /* 1. ACPI FADT reset register */
    if (!from_panic)
        acpi_reset();
    cpu_cli();
    /* 2. 8042 controller reset line pulse */
    for (int i = 0; i < 100000 && (inb(0x64) & 2); i++)
        io_wait();
    outb(0x64, 0xFE);
    for (int i = 0; i < 1000000; i++)
        io_wait();
    /* 3. Fallback: triple fault via an empty IDT */
    if (!from_panic)
        klog("power: 8042 reset failed; forcing triple fault");
    struct PACKED { uint16_t limit; uint64_t base; } idtr = { 0, 0 };
    __asm__ volatile("lidt %0; int3" : : "m"(idtr));
    for (;;)
        cpu_hlt();
}

static void do_poweroff(void)
{
    int s = vfs_sync();
    klog("power: power off requested (sync %s)", s ? vfs_strerror(s) : "ok");
    TEST_EVENT("POWEROFF");
    acpi_poweroff();
    outw(0x604, 0x2000); /* QEMU PIIX4 PM fallback */
    klog("power: power-off did not take effect; it is safe to turn the machine off");
}

static void do_suspend(void)
{
    if (!suspend_supported()) {
        klog("power: suspend requested but S3 is not available");
        power_event("suspend-failed unsupported");
        return;
    }
    int s = vfs_sync();
    if (s)
        klog("power: sync before suspend: %s", vfs_strerror(s));
    power_event("suspend");
    /* Give event readers (the mixer, the menu bar) a chance to see the
     * event before their processes are frozen; bounded, never required. */
    uint64_t seq = power_event_seq(), t0 = time_ms();
    int behind;
    while ((behind = readers_behind(seq)) && time_ms() - t0 < 2000)
        sched_sleep_ms(10); /* the BKL is dropped while this task sleeps */
    if (behind)
        klog("power: %d reader(s) had not read the suspend event after 2000 ms", behind);
    int r = suspend_enter();
    if (r)
        power_event("suspend-failed %s", suspend_stats()->last_error);
    else
        power_event("resume cycle=%u", suspend_stats()->cycles);
}

void power_main(void)
{
    power_task = sched_current();
    power_task->pin_cpu = 0; /* suspend and resume run on the boot CPU */
    for (;;) {
        cpu_cli();
        if (!requested && !button_pending)
            sched_block(0);
        cpu_sti();
        if (__atomic_exchange_n(&button_pending, 0, __ATOMIC_ACQ_REL)) {
            klog("acpi: power button pressed"); /* the 0.5 message (make smp waits for it) */
            power_event("button power");
            if (button_action)
                requested = button_action;
        }
        int how = requested;
        requested = 0;
        if (how == POWER_RESTART)
            do_reboot();
        else if (how == POWER_OFF)
            do_poweroff();
        else if (how == POWER_SUSPEND)
            do_suspend();
    }
}
