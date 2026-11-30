/* USB raw interface driver (2.1a, D-2.1-1): /dev/usbraw<N>.
 *
 * Claims one USB interface for a user-space driver: today the Bluetooth
 * HCI interface of an adapter (class E0/01/01, or a listed vendor:product
 * such as the MediaTek RZ608 0e8d:0608). The kernel arms the interrupt IN
 * endpoint (HCI events) and the bulk IN endpoint (ACL data) continuously
 * and queues every completed transfer as a record; user space reads the
 * records, writes bulk OUT records, and issues control transfers (HCI
 * commands, vendor requests such as MediaTek's firmware download) through
 * an ioctl. The queue is bounded: when it is nearly full an endpoint is
 * held (not re-armed, so the device NAKs) until the reader drains it, so
 * nothing is dropped while somebody is reading. With nobody reading,
 * transfers are dropped (the stack resets the controller when it starts).
 *
 * Every buffer the controller touches comes from the DMA API (granted to
 * the xHCI controller, 2.0a); data crosses to user space only through the
 * dev8 bounce buffers and copy_to_user/copy_from_user. Everything runs
 * under the BKL, like the rest of the USB core. 2.0c's driver framework is
 * meant to replace this node with a capability-based device handle. */
#include "drivers/usb.h"
#include "drivers/usb_desc.h"
#include "core/devnode.h"
#include "core/file.h"
#include "core/process.h"
#include "core/sched.h"
#include "core/log.h"
#include "memory/heap.h"
#include "arch/x86_64/io.h"
#include "abi/aurora_abi.h"
#include "kerr.h"
#include "lib.h"

#define RAW_NODES 2
#define RAW_SLOTS 128
#define RAW_SLOT_DATA 512

struct raw_slot {
    struct aurora_usbraw_rec h;
    uint8_t data[RAW_SLOT_DATA];
};

struct raw {
    bool registered;
    char path[24];
    struct usb_dev *dev;
    struct usb_ep *ein, *bin, *bout;
    uint8_t iface, cls, sub, proto;
    uint16_t vendor, product;
    int root_port;
    uint32_t gen;
    struct file *owner;
    struct raw_slot q[RAW_SLOTS];
    uint32_t qr, qw;
    int wq;
    uint64_t in_records, in_bytes, out_records, out_bytes, ctl, errors, held, resets, dropped;
};

static struct raw raws[RAW_NODES];
static uint32_t next_gen = 1;

/* Adapters bound by vendor:product even if their interface class says
 * otherwise (none today: the RZ608 reports E0/01/01 on interface 0, but the
 * list keeps the decision explicit, D-2.1-3). */
static const struct { uint16_t vid, pid; } known[] = {
    { 0x0e8d, 0x0608 }, /* MediaTek RZ608 (MT7921 family) */
    { 0x0a12, 0x0001 }, /* CSR8510 A10 (Cambridge Silicon Radio) */
};

static uint32_t qcount(const struct raw *r) { return r->qw - r->qr; }

static struct raw *raw_of(struct usb_dev *d)
{
    for (int i = 0; i < RAW_NODES; i++)
        if (raws[i].dev == d)
            return &raws[i];
    return NULL;
}

static void wake(struct raw *r)
{
    sched_wake_all(&r->wq);
    file_poll_wake();
}

static void in_cb(struct usb_dev *d, struct usb_ep *ep, const uint8_t *data, uint32_t len)
{
    struct raw *r = raw_of(d);
    if (!r)
        return;
    if (!r->owner) {
        r->dropped++;
        return;
    }
    if (qcount(r) >= RAW_SLOTS) { /* cannot happen: endpoints are held first */
        r->dropped++;
        ep->hold = true;
        return;
    }
    struct raw_slot *s = &r->q[r->qw % RAW_SLOTS];
    uint32_t n = MIN(len, (uint32_t)RAW_SLOT_DATA);
    s->h.ep = ep->addr;
    s->h.status = 0;
    s->h.len = (uint16_t)n;
    memcpy(s->data, data, n);
    r->qw++;
    r->in_records++;
    r->in_bytes += n;
    /* Two endpoints deliver into the queue; keep room for one more from
     * each, then hold (the device NAKs until the reader catches up). */
    if (RAW_SLOTS - qcount(r) < 2) {
        ep->hold = true;
        r->held++;
    }
    wake(r);
}

static bool claimable(const struct usb_dev *d, const struct usb_desc_iface *ifc)
{
    if (ifc->cls == 0xE0 && ifc->sub == 0x01 && ifc->proto == 0x01)
        return true;
    for (size_t i = 0; i < ARRAY_LEN(known); i++)
        if (d->vendor == known[i].vid && d->product == known[i].pid && ifc->number == 0)
            return true;
    return false;
}

static void setup_ep(struct usb_dev *d, struct usb_ep *ep, const struct usb_desc_ep *de)
{
    memset(ep, 0, sizeof *ep);
    ep->addr = de->addr;
    bool in = de->addr & 0x80;
    int tt = de->attr & 3;
    ep->dci = (ep->addr & 0xF) * 2 + (in ? 1 : 0);
    ep->type = (uint8_t)(tt == 3 ? (in ? 7 : 3) : (in ? 6 : 2));
    ep->mps = de->mps;
    ep->interval = de->interval;
    (void)d;
}

bool usb_raw_probe(struct usb_dev *d, const struct usb_desc_config *c)
{
    const struct usb_desc_iface *ifc = NULL;
    for (int i = 0; i < c->niface && !ifc; i++)
        if (claimable(d, &c->iface[i]))
            ifc = &c->iface[i];
    if (!ifc)
        return false;
    const struct usb_desc_ep *ein = NULL, *bin = NULL, *bout = NULL;
    for (int i = 0; i < ifc->nep; i++) {
        const struct usb_desc_ep *e = &ifc->ep[i];
        int tt = e->attr & 3;
        if (tt == 3 && (e->addr & 0x80) && !ein)
            ein = e;
        else if (tt == 2 && (e->addr & 0x80) && !bin)
            bin = e;
        else if (tt == 2 && !(e->addr & 0x80) && !bout)
            bout = e;
    }
    if (!ein || !bin || !bout || d->neps + 3 > 4) {
        klog("usb-raw: slot %d interface %d: missing HCI endpoints", d->slot, ifc->number);
        return false;
    }
    /* Same adapter again (port reset, replug): its old node; else a free one. */
    struct raw *r = NULL;
    for (int i = 0; i < RAW_NODES && !r; i++)
        if (!raws[i].dev && raws[i].registered && raws[i].vendor == d->vendor && raws[i].product == d->product &&
            raws[i].root_port == d->root_port)
            r = &raws[i];
    for (int i = 0; i < RAW_NODES && !r; i++)
        if (!raws[i].dev)
            r = &raws[i];
    if (!r) {
        klog("usb-raw: slot %d: no free raw node", d->slot);
        return false;
    }
    struct usb_ep *e0 = &d->eps[d->neps], *e1 = &d->eps[d->neps + 1], *e2 = &d->eps[d->neps + 2];
    setup_ep(d, e0, ein);
    setup_ep(d, e1, bin);
    setup_ep(d, e2, bout);
    d->neps += 3;
    if (usb_configure_eps(d)) {
        klog("usb-raw: slot %d: Configure Endpoint failed", d->slot);
        d->neps -= 3;
        return false;
    }
    e2->buf = usb_dma_page(&e2->buf_dma);
    if (!e2->buf) {
        d->neps -= 3;
        return false;
    }
    e2->buf_len = 4096;
    r->dev = d;
    r->ein = e0;
    r->bin = e1;
    r->bout = e2;
    r->iface = ifc->number;
    r->cls = ifc->cls;
    r->sub = ifc->sub;
    r->proto = ifc->proto;
    r->vendor = d->vendor;
    r->product = d->product;
    r->root_port = d->root_port;
    r->gen = next_gen++;
    r->qr = r->qw = 0;
    int idx = (int)(r - raws);
    (void)idx; /* TEST_EVENT only */
    if (usb_irq_start(d, e0, MIN((uint32_t)e0->mps, (uint32_t)RAW_SLOT_DATA), in_cb) ||
        usb_irq_start(d, e1, MIN((uint32_t)e1->mps, (uint32_t)RAW_SLOT_DATA), in_cb))
        klog("usb-raw: slot %d: cannot arm the IN endpoints", d->slot);
    d->driver_name = "raw";
    klog("usb-raw: slot %d (%04x:%04x \"%s\") interface %d class %02x/%02x/%02x -> %s (event ep %02x, ACL in %02x "
         "out %02x, mps %u/%u/%u)",
         d->slot, d->vendor, d->product, d->name, ifc->number, ifc->cls, ifc->sub, ifc->proto, r->path[0] ? r->path : "?",
         ein->addr, bin->addr, bout->addr, ein->mps, bin->mps, bout->mps);
    TEST_EVENT("USBRAW_BIND node=%d vid=%04x pid=%04x iface=%d gen=%u", idx, d->vendor, d->product, ifc->number,
               r->gen);
    wake(r);
    return true;
}

void usb_raw_detach(struct usb_dev *d)
{
    struct raw *r = raw_of(d);
    if (!r)
        return;
    klog("usb-raw: %s: device slot %d gone", r->path, d->slot);
    TEST_EVENT("USBRAW_DETACH node=%d gen=%u", (int)(r - raws), r->gen);
    r->dev = NULL;
    r->ein = r->bin = r->bout = NULL;
    r->qr = r->qw = 0;
    wake(r);
}

/* Merge of 2.1 with 1.4: after S3 the xHCI resume addressed the adapter
 * again; its endpoints are configured and the IN endpoints armed again,
 * and the node gets a new generation, so btd (whose descriptor names the
 * old one) sees the change and re-initialises the controller, as after a
 * hot-plug. */
int usb_raw_resume(struct usb_dev *d)
{
    struct raw *r = raw_of(d);
    if (!r || !r->ein || !r->bin)
        return -1;
    if (usb_configure_eps(d))
        return -1;
    r->qr = r->qw = 0;
    r->gen = next_gen++;
    if (usb_irq_start(d, r->ein, MIN((uint32_t)r->ein->mps, (uint32_t)RAW_SLOT_DATA), in_cb) ||
        usb_irq_start(d, r->bin, MIN((uint32_t)r->bin->mps, (uint32_t)RAW_SLOT_DATA), in_cb))
        klog("usb-raw: slot %d: cannot arm the IN endpoints after resume", d->slot);
    TEST_EVENT("USBRAW_RESUME node=%d gen=%u", (int)(r - raws), r->gen);
    wake(r);
    return 0;
}

/* ---- the device node --------------------------------------------------------------- */

static bool current(struct raw *r, struct file *f) { return r->dev && r->owner == f && f->pos == r->gen; }

static int raw_open(void *ctx, struct file *f)
{
    struct raw *r = ctx;
    if (r->owner)
        return AE_BUSY;
    if (!r->dev)
        return AE_NODEV;
    r->owner = f;
    f->pos = r->gen;
    r->qr = r->qw; /* records from before this opener are stale */
    if (r->ein)
        usb_ep_release(r->dev, r->ein);
    if (r->bin)
        usb_ep_release(r->dev, r->bin);
    return 0;
}

static void raw_close(void *ctx, struct file *f)
{
    struct raw *r = ctx;
    if (r->owner != f)
        return;
    r->owner = NULL;
    r->qr = r->qw;
    if (r->dev) { /* nobody reads: let the endpoints run (and drop) */
        usb_ep_release(r->dev, r->ein);
        usb_ep_release(r->dev, r->bin);
    }
}

static long raw_read(void *ctx, struct file *f, uint64_t pos, void *buf, size_t len)
{
    (void)pos;
    struct raw *r = ctx;
    for (;;) {
        if (!current(r, f))
            return AE_NODEV;
        if (qcount(r))
            break;
        if (file_nonblock(f))
            return AE_AGAIN;
        if (task_interrupted(sched_current()))
            return AE_INTR;
        uint64_t fl = irq_save();
        if (!qcount(r))
            sched_wait_on(&r->wq, 0);
        irq_restore(fl);
    }
    size_t done = 0;
    while (qcount(r)) {
        struct raw_slot *s = &r->q[r->qr % RAW_SLOTS];
        size_t need = sizeof s->h + s->h.len;
        if (done + need > len)
            break;
        memcpy((uint8_t *)buf + done, &s->h, sizeof s->h);
        memcpy((uint8_t *)buf + done + sizeof s->h, s->data, s->h.len);
        done += need;
        r->qr++;
    }
    if (!done)
        return AE_INVAL; /* buffer smaller than one record */
    if (RAW_SLOTS - qcount(r) >= 2) {
        usb_ep_release(r->dev, r->ein);
        usb_ep_release(r->dev, r->bin);
    }
    return (long)done;
}

static long raw_write(void *ctx, struct file *f, uint64_t pos, const void *buf, size_t len)
{
    (void)pos;
    struct raw *r = ctx;
    if (!current(r, f))
        return AE_NODEV;
    struct aurora_usbraw_rec h;
    if (len < sizeof h)
        return AE_INVAL;
    memcpy(&h, buf, sizeof h);
    if (h.len != len - sizeof h || h.len > AURORA_USBRAW_MAX_DATA || h.ep != r->bout->addr)
        return AE_INVAL;
    uint32_t actual = 0;
    int e = usb_bulk(r->dev, r->bout, (uint8_t *)buf + sizeof h, h.len, &actual, 2000);
    if (e) {
        r->errors++;
        return e == -2 ? AE_TIMEDOUT : AE_IO;
    }
    r->out_records++;
    r->out_bytes += actual;
    return (long)len;
}

static long raw_ioctl(void *ctx, struct file *f, struct process *p, uint64_t req, uint64_t arg)
{
    struct raw *r = ctx;
    if (!current(r, f))
        return AE_NODEV;
    switch (req) {
    case AURORA_USBRAW_INFO: {
        struct aurora_usbraw_info in;
        memset(&in, 0, sizeof in);
        in.vendor = r->vendor;
        in.product = r->product;
        in.cls = r->cls;
        in.sub = r->sub;
        in.proto = r->proto;
        in.iface = r->iface;
        in.speed = (uint8_t)r->dev->speed;
        in.ep_intr_in = r->ein->addr;
        in.ep_bulk_in = r->bin->addr;
        in.ep_bulk_out = r->bout->addr;
        in.mps_intr_in = r->ein->mps;
        in.mps_bulk_in = r->bin->mps;
        in.mps_bulk_out = r->bout->mps;
        in.generation = r->gen;
        in.in_records = r->in_records;
        in.in_bytes = r->in_bytes;
        in.out_records = r->out_records;
        in.out_bytes = r->out_bytes;
        in.ctl_requests = r->ctl;
        in.errors = r->errors;
        in.held = r->held;
        in.resets = r->resets;
        str_copy(in.name, r->dev->name, sizeof in.name);
        return copy_to_user(p, arg, &in, sizeof in) ? AE_FAULT : 0;
    }
    case AURORA_USBRAW_CONTROL: {
        struct aurora_usbraw_control c;
        if (copy_from_user(p, &c, arg, sizeof c))
            return AE_FAULT;
        if (c.length > AURORA_USBRAW_MAX_DATA || c.timeout_ms > 10000 || c.reserved || c.reserved0)
            return AE_INVAL;
        /* SET_CONFIGURATION / SET_ADDRESS would break the kernel's view. */
        if ((c.reqtype & 0x60) == 0 && (c.request == 5 || c.request == 9))
            return AE_PERM;
        uint8_t *tmp = NULL;
        if (c.length) {
            tmp = kmalloc(c.length);
            if (!tmp)
                return AE_NOMEM;
            if (!(c.reqtype & 0x80) && copy_from_user(p, tmp, c.data, c.length)) {
                kfree(tmp);
                return AE_FAULT;
            }
        }
        uint16_t got = 0;
        r->ctl++;
        int e = usb_control_ex(r->dev, c.reqtype, c.request, c.value, c.index, tmp, c.length, &got, c.timeout_ms);
        long rv = 0;
        if (e) {
            r->errors++;
            rv = e == -1 ? AE_TIMEDOUT : e == -6 ? AE_PIPE /* stall */ : AE_IO;
        } else {
            c.actual = (c.reqtype & 0x80) ? got : c.length;
            if ((c.reqtype & 0x80) && got && copy_to_user(p, c.data, tmp, got))
                rv = AE_FAULT;
            else if (copy_to_user(p, arg, &c, sizeof c))
                rv = AE_FAULT;
        }
        kfree(tmp);
        return rv;
    }
    case AURORA_USBRAW_RESET: {
        r->resets++;
        struct usb_dev *nd = usb_reset_device(r->dev);
        if (!nd || raw_of(nd) != r)
            return AE_IO;
        r->owner = f;
        f->pos = r->gen;
        return 0;
    }
    default:
        return AE_NOTTY;
    }
}

static int raw_poll(void *ctx, struct file *f, int events)
{
    struct raw *r = ctx;
    if (!current(r, f))
        return AURORA_POLLERR | AURORA_POLLHUP;
    return ((qcount(r) ? AURORA_POLLIN : 0) | AURORA_POLLOUT) & events;
}

static const struct dev8_ops raw_ops = {
    .open = raw_open, .close = raw_close, .read = raw_read, .write = raw_write, .ioctl = raw_ioctl,
    .poll = raw_poll,
};

void usb_raw_init(void)
{
    for (int i = 0; i < RAW_NODES; i++) {
        k_snprintf(raws[i].path, sizeof raws[i].path, "/dev/usbraw%d", i);
        raws[i].registered = dev8_register(raws[i].path, &raw_ops, &raws[i], DEV8_ROOT_ONLY | DEV8_STREAM);
    }
}

size_t usb_raw_info(char *t, size_t cap)
{
    size_t n = 0;
    for (int i = 0; i < RAW_NODES && n + 200 < cap; i++)
        if (raws[i].dev)
            n += (size_t)k_snprintf(t + n, cap - n,
                                    "usb-raw node=%d slot=%d vid=%04x pid=%04x gen=%u open=%d in=%llu out=%llu "
                                    "ctl=%llu errors=%llu held=%llu dropped=%llu resets=%llu\n",
                                    i, raws[i].dev->slot, raws[i].vendor, raws[i].product, raws[i].gen,
                                    raws[i].owner != NULL, (unsigned long long)raws[i].in_records,
                                    (unsigned long long)raws[i].out_records, (unsigned long long)raws[i].ctl,
                                    (unsigned long long)raws[i].errors, (unsigned long long)raws[i].held,
                                    (unsigned long long)raws[i].dropped, (unsigned long long)raws[i].resets);
    return n;
}
