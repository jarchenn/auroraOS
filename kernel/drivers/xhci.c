/* xHCI host controller and USB core (0.8e).
 *
 * Controller: BIOS hand-off, reset, device context base array with
 * scratchpad buffers, a command ring, one event ring (interrupter 0, MSI-X,
 * MSI or INTx), transfer rings of 255 TRBs plus a link TRB per endpoint.
 * Enumeration: root ports (USB2 ports are reset, USB3 ports train by
 * themselves), Enable Slot, Address Device, the device descriptor (8 bytes
 * first for full-speed devices, then Evaluate Context with the real
 * max packet size), the first configuration, Set Configuration, then a
 * class driver: hub, HID or mass storage. Hubs: hub descriptor, port power,
 * port reset, children with route strings (and TT information for
 * low/full-speed devices behind a high-speed hub), up to depth 3.
 *
 * Concurrency: everything runs under the BKL. Synchronous transfers spin
 * on the event ring (xhci_poll) instead of sleeping, because mass storage
 * is called from PFS, which expects the BKL to stay held (D-0.8-4). The
 * "usb" task services interrupt endpoints (HID) and root-port changes
 * (hot-plug) and sleeps until the controller's interrupt or 50 ms. */
#include "drivers/usb.h"
#include "drivers/usb_desc.h"
#include "drivers/pci.h"
#include "drivers/virtio.h"
#include "drivers/hwinfo.h"
#include "core/sched.h"
#include "core/time.h"
#include "core/log.h"
#include "arch/x86_64/io.h"
#include "core/devpm.h"
#include "lib.h"

struct trb {
    uint64_t param;
    uint32_t status;
    uint32_t control;
};

#define TRB_NORMAL 1
#define TRB_SETUP 2
#define TRB_DATA 3
#define TRB_STATUS 4
#define TRB_LINK 6
#define TRB_ENABLE_SLOT 9
#define TRB_DISABLE_SLOT 10
#define TRB_ADDRESS_DEVICE 11
#define TRB_CONFIGURE_EP 12
#define TRB_EVALUATE_CTX 13
#define TRB_RESET_EP 14
#define TRB_SET_TR_DEQ 16
#define TRB_EV_TRANSFER 32
#define TRB_EV_CMD 33
#define TRB_EV_PORT 34

#define CC_SUCCESS 1
#define CC_SHORT 13

#define RING_TRBS 256

/* PORTSC */
#define PS_CCS (1u << 0)
#define PS_PED (1u << 1)
#define PS_PR (1u << 4)
#define PS_PP (1u << 9)
#define PS_CSC (1u << 17)
#define PS_PEC (1u << 18)
#define PS_WRC (1u << 19)
#define PS_OCC (1u << 20)
#define PS_PRC (1u << 21)
#define PS_PLC (1u << 22)
#define PS_CEC (1u << 23)
#define PS_CHANGE (PS_CSC | PS_PEC | PS_WRC | PS_OCC | PS_PRC | PS_PLC | PS_CEC)

static volatile uint8_t *cap, *op, *rt, *db;
static uint32_t max_slots, max_ports, ctx_size;
static uint64_t *dcbaa;
static dma_addr_t dcbaa_dma;
static struct ring cmd_ring;
static struct trb *ev_ring;
static dma_addr_t ev_dma;
static uint32_t ev_deq;
static uint8_t ev_cycle;
static struct pci_irq irq;
static const struct pci_dev *pdev; /* 2.0a: every USB device's DMA is the controller's */
static volatile uint64_t irq_events;
static int usb_wq;

static uint8_t port_is_usb3[256];
static bool port_dirty[256];

static volatile bool cmd_done;
static uint8_t cmd_cc, cmd_slot;
static uint64_t cmd_count, transfer_events, port_events;

static struct usb_dev devs[USB_MAX_DEVICES];
static struct usb_dev *slot_dev[256];

static uint32_t r32(volatile uint8_t *b, unsigned o) { return *(volatile uint32_t *)(b + o); }
static void w32(volatile uint8_t *b, unsigned o, uint32_t v) { *(volatile uint32_t *)(b + o) = v; }
static void w64(volatile uint8_t *b, unsigned o, uint64_t v)
{
    w32(b, o, (uint32_t)v);
    w32(b, o + 4, (uint32_t)(v >> 32));
}

static unsigned portsc_off(int port) { return 0x400 + 0x10 * (unsigned)(port - 1); }
static uint32_t portsc(int port) { return r32(op, portsc_off(port)); }
static void portsc_write(int port, uint32_t set)
{
    uint32_t v = portsc(port) & ~(PS_PED | PS_CHANGE); /* keep RW bits, never clear PED by accident */
    w32(op, portsc_off(port), v | set);
}

void *usb_dma_alloc(size_t pages, dma_addr_t *addr) { return dma_alloc(pdev, pages, addr); }
void *usb_dma_page(dma_addr_t *addr) { return usb_dma_alloc(1, addr); }

/* ---- rings ------------------------------------------------------------------- */

void usb_ring_reset(struct ring *r)
{
    struct trb *t = r->trbs;
    memset(t, 0, RING_TRBS * sizeof *t);
    t[RING_TRBS - 1].param = r->dma;
    t[RING_TRBS - 1].control = (TRB_LINK << 10) | (1u << 1);
    r->enq = 0;
    r->cycle = 1;
}

static bool ring_init(struct ring *r)
{
    r->trbs = dma_alloc(pdev, 1, &r->dma);
    if (!r->trbs)
        return false;
    struct trb *t = r->trbs;
    t[RING_TRBS - 1].param = r->dma;
    t[RING_TRBS - 1].control = (TRB_LINK << 10) | (1u << 1); /* toggle cycle */
    r->enq = 0;
    r->cycle = 1;
    return true;
}

static dma_addr_t ring_push(struct ring *r, uint64_t param, uint32_t status, uint32_t control)
{
    struct trb *t = r->trbs;
    struct trb *e = &t[r->enq];
    e->param = param;
    e->status = status;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    e->control = (control & ~1u) | r->cycle;
    dma_addr_t at = r->dma + (dma_addr_t)r->enq * sizeof(struct trb);
    if (++r->enq == RING_TRBS - 1) {
        struct trb *l = &t[RING_TRBS - 1];
        l->control = (l->control & ~1u) | r->cycle;
        r->enq = 0;
        r->cycle ^= 1;
    }
    return at;
}

/* ---- events ------------------------------------------------------------------- */

static struct usb_ep *find_ep(struct usb_dev *d, int dci)
{
    if (dci == 1)
        return &d->ep0;
    for (int i = 0; i < d->neps; i++)
        if (d->eps[i].dci == dci)
            return &d->eps[i];
    return NULL;
}

static void requeue_irq(struct usb_dev *d, struct usb_ep *ep)
{
    ring_push(&ep->ring, ep->buf_dma, ep->buf_len, (TRB_NORMAL << 10) | (1u << 5) | (1u << 2)); /* IOC, ISP */
    w32(db, 4u * (unsigned)d->slot, (uint32_t)ep->dci);
}

/* Processes every pending event; returns how many. */
static int xhci_poll(void)
{
    int n = 0;
    for (;;) {
        volatile struct trb *e = &ev_ring[ev_deq];
        uint32_t ctl = e->control;
        if ((ctl & 1) != ev_cycle)
            break;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t type = (ctl >> 10) & 0x3F;
        uint8_t cc = (uint8_t)(e->status >> 24);
        if (type == TRB_EV_CMD) {
            cmd_cc = cc;
            cmd_slot = (uint8_t)(ctl >> 24);
            cmd_done = true;
        } else if (type == TRB_EV_TRANSFER) {
            transfer_events++;
            int slot = (int)(ctl >> 24), dci = (int)((ctl >> 16) & 0x1F);
            struct usb_dev *d = slot_dev[slot];
            struct usb_ep *ep = d ? find_ep(d, dci) : NULL;
            if (ep && ep->wait_trb && e->param != ep->wait_trb) {
                /* 2.1a: a short data stage of a control transfer (ISP);
                 * the transfer ends with its status stage. */
                ep->ctl_residual = e->status & 0xFFFFFF;
                if (cc != CC_SUCCESS && cc != CC_SHORT) {
                    ep->cc = cc;
                    ep->done = true;
                }
            } else if (ep) {
                ep->cc = cc;
                ep->residual = e->status & 0xFFFFFF;
                if (ep->cb) {
                    if (cc == CC_SUCCESS || cc == CC_SHORT) {
                        ep->completions++;
                        ep->cb(d, ep, ep->buf, ep->buf_len - ep->residual);
                        /* 2.1a: a raw-interface reader that fell behind
                         * holds the endpoint (the device NAKs) until it
                         * drains its queue (usb_ep_release). */
                        if (!ep->hold)
                            requeue_irq(d, ep);
                    } else {
                        /* Merge 0.8+0.9 (usb-hid-no-ps2 at -smp 4 lost the
                         * keyboard mid-command): an interrupt transfer that
                         * completed with an error was never queued again,
                         * so the device went silent for good. The usb task
                         * now resets the endpoint and re-arms it. */
                        ep->errors++;
                        ep->last_error = cc;
                        ep->needs_recovery = true;
                    }
                } else {
                    ep->done = true;
                }
            }
        } else if (type == TRB_EV_PORT) {
            port_events++;
            int port = (int)(e->param >> 24) & 0xFF;
            if (port >= 1 && port <= (int)max_ports)
                port_dirty[port] = true;
        }
        if (++ev_deq == RING_TRBS) {
            ev_deq = 0;
            ev_cycle ^= 1;
        }
        n++;
    }
    if (n)
        w64(rt, 0x20 + 0x18, (ev_dma + (uint64_t)ev_deq * sizeof(struct trb)) | (1u << 3)); /* ERDP, clear EHB */
    return n;
}

static void on_irq(void *ctx, int index)
{
    UNUSED(ctx);
    UNUSED(index);
    uint32_t sts = r32(op, 0x04);
    if (!(sts & (1u << 3)) && irq.mode == PCI_IRQ_INTX)
        return; /* shared line */
    w32(op, 0x04, 1u << 3);                      /* USBSTS.EINT (W1C) */
    w32(rt, 0x20, r32(rt, 0x20) | 1u);          /* IMAN.IP (W1C), keep IE */
    __atomic_add_fetch(&irq_events, 1, __ATOMIC_RELEASE);
    sched_wake_all(&usb_wq);
}

static int command(uint64_t param, uint32_t status, uint32_t control, uint32_t timeout_ms)
{
    cmd_done = false;
    ring_push(&cmd_ring, param, status, control);
    w32(db, 0, 0);
    cmd_count++;
    uint64_t dl = time_ms() + timeout_ms;
    while (!cmd_done) {
        xhci_poll();
        if (time_ms() > dl) {
            klog("xhci: command %u timed out", (control >> 10) & 0x3F);
            return -1;
        }
        cpu_pause();
    }
    return cmd_cc == CC_SUCCESS ? 0 : -(int)cmd_cc;
}

/* 1.7: a transfer to a device that was unplugged ends at once instead of
 * at its timeout (the usb task, which handles the port change, cannot run
 * while this spins under the BKL). Only root ports are watched. */
static bool dev_present(struct usb_dev *d)
{
    if (!d || d->gone)
        return d == NULL;
    if (!d->hub && d->root_port >= 1 && d->root_port <= (int)max_ports && !(portsc(d->root_port) & PS_CCS)) {
        d->gone = true;
        return false;
    }
    return true;
}

static bool wait_ep(struct usb_dev *d, struct usb_ep *ep, uint32_t timeout_ms)
{
    uint64_t dl = time_ms() + timeout_ms;
    while (!ep->done) {
        xhci_poll();
        if (time_ms() > dl || !dev_present(d))
            return false;
        cpu_pause();
    }
    return true;
}

/* ---- contexts ---------------------------------------------------------------- */

static uint32_t *in_ctrl(struct usb_dev *d) { return (uint32_t *)d->in; }
static uint32_t *in_slot(struct usb_dev *d) { return (uint32_t *)((uint8_t *)d->in + ctx_size); }
static uint32_t *in_ep(struct usb_dev *d, int dci) { return (uint32_t *)((uint8_t *)d->in + ctx_size * (unsigned)(dci + 1)); }
static uint32_t *out_slot(struct usb_dev *d) { return (uint32_t *)d->ctx; }

static void fill_ep_ctx(uint32_t *c, struct usb_ep *ep, int speed)
{
    memset(c, 0, ctx_size);
    uint32_t interval = 0;
    if (ep->type == 3 || ep->type == 7) { /* interrupt */
        if (speed == USB_SPEED_HIGH || speed == USB_SPEED_SUPER) {
            interval = ep->interval ? (uint32_t)ep->interval - 1 : 0;
        } else {
            uint32_t frames = ep->interval ? ep->interval : 1, l = 0;
            while ((1u << (l + 1)) <= frames * 8)
                l++;
            interval = l;
        }
        if (interval < 3 && speed != USB_SPEED_HIGH && speed != USB_SPEED_SUPER)
            interval = 3;
        if (interval > 15)
            interval = 15;
    }
    c[0] = interval << 16;
    c[1] = (3u << 1) | ((uint32_t)ep->type << 3) | ((uint32_t)ep->mps << 16); /* CErr 3 */
    if (ep->type == 4) /* control */
        c[1] = (3u << 1) | (4u << 3) | ((uint32_t)ep->mps << 16);
    c[2] = (uint32_t)ep->ring.dma | 1u; /* DCS */
    c[3] = (uint32_t)(ep->ring.dma >> 32);
    c[4] = (ep->type == 4 ? 8u : (uint32_t)ep->mps) | ((ep->type == 7 || ep->type == 3) ? (uint32_t)ep->mps << 16 : 0);
}

/* ---- transfers ---------------------------------------------------------------- */

static uint8_t *ctl_buf;
static dma_addr_t ctl_dma;
static dma_addr_t erst_dma_saved;
static uint32_t hcc1_saved;
static int xhci_suspend(void);
static int xhci_resume(void);

int usb_control_ex(struct usb_dev *d, uint8_t reqtype, uint8_t req, uint16_t value, uint16_t index, void *data,
                   uint16_t len, uint16_t *actual, uint32_t timeout_ms)
{
    if (len > 4096)
        return -1;
    bool in = reqtype & 0x80;
    if (!in && len)
        memcpy(ctl_buf, data, len);
    struct usb_ep *ep = &d->ep0;
    ep->done = false;
    ep->ctl_residual = 0;
    uint64_t setup = reqtype | (uint64_t)req << 8 | (uint64_t)value << 16 | (uint64_t)index << 32 | (uint64_t)len << 48;
    uint32_t trt = len ? (in ? 3u : 2u) : 0u;
    ring_push(&ep->ring, setup, 8, (TRB_SETUP << 10) | (1u << 6) | (trt << 16));
    /* 2.1a: ISP on an IN data stage reports a short reply (its length is
     * what a raw-interface caller gets back); the transfer is complete
     * only when the status stage's event arrives (wait_trb). */
    if (len)
        ring_push(&ep->ring, ctl_dma, len, (TRB_DATA << 10) | (in ? (1u << 16) | (1u << 2) : 0));
    ep->wait_trb = ring_push(&ep->ring, 0, 0, (TRB_STATUS << 10) | (1u << 5) | ((len && in) ? 0 : 1u << 16));
    w32(db, 4u * (unsigned)d->slot, 1);
    bool ok = wait_ep(d, ep, timeout_ms ? timeout_ms : 2000);
    ep->wait_trb = 0;
    if (!ok) {
        klog("usb: slot %d: control request %x/%x timed out", d->slot, reqtype, req);
        return -1;
    }
    if (ep->cc != CC_SUCCESS && ep->cc != CC_SHORT)
        return -(int)ep->cc;
    uint32_t got = len >= ep->ctl_residual ? len - ep->ctl_residual : 0;
    if (in && got)
        memcpy(data, ctl_buf, got);
    if (actual)
        *actual = (uint16_t)got;
    return 0;
}

int usb_control(struct usb_dev *d, uint8_t reqtype, uint8_t req, uint16_t value, uint16_t index, void *data,
                uint16_t len)
{
    uint16_t got = 0;
    int r = usb_control_ex(d, reqtype, req, value, index, data, len, &got, 2000);
    if (!r && (reqtype & 0x80) && got < len)
        memset((uint8_t *)data + got, 0, (size_t)(len - got)); /* the unread tail reads as zero */
    return r;
}

int usb_bulk(struct usb_dev *d, struct usb_ep *ep, void *data, uint32_t len, uint32_t *actual, uint32_t timeout_ms)
{
    /* `data` must be the endpoint's DMA buffer or the caller's DMA page;
     * class drivers pass a physically contiguous buffer through ep->buf. */
    if (len > ep->buf_len || d->gone)
        return -1;
    bool in = ep->addr & 0x80;
    if (!in && len)
        memcpy(ep->buf, data, len);
    ep->done = false;
    ring_push(&ep->ring, ep->buf_dma, len, (TRB_NORMAL << 10) | (1u << 5) | (1u << 2));
    w32(db, 4u * (unsigned)d->slot, (uint32_t)ep->dci);
    if (!wait_ep(d, ep, timeout_ms))
        return d->gone ? -1 : -2;
    if (ep->cc != CC_SUCCESS && ep->cc != CC_SHORT)
        return -(int)ep->cc;
    uint32_t got = len - ep->residual;
    if (in && got)
        memcpy(data, ep->buf, got);
    if (actual)
        *actual = got;
    return 0;
}

int usb_configure_eps(struct usb_dev *d)
{
    memset(d->in, 0, ctx_size * 33);
    uint32_t add = 1, maxdci = 1;
    for (int i = 0; i < d->neps; i++) {
        struct usb_ep *ep = &d->eps[i];
        if (!ep->ring.trbs && !ring_init(&ep->ring))
            return -1;
        fill_ep_ctx(in_ep(d, ep->dci), ep, d->speed);
        add |= 1u << ep->dci;
        if ((uint32_t)ep->dci > maxdci)
            maxdci = (uint32_t)ep->dci;
    }
    in_ctrl(d)[1] = add;
    memcpy(in_slot(d), out_slot(d), ctx_size);
    uint32_t *s = in_slot(d);
    s[0] = (s[0] & ~(0x1Fu << 27)) | (maxdci << 27);
    if (d->is_hub) {
        s[0] |= 1u << 26;
        s[1] = (s[1] & 0x00FFFFFFu) | ((uint32_t)d->hub_ports << 24);
        if (d->speed == USB_SPEED_HIGH)
            s[2] &= ~(3u << 16); /* TT think time 8 FS bit times */
    }
    return command(d->in_dma, 0, (TRB_CONFIGURE_EP << 10) | ((uint32_t)d->slot << 24), 1000);
}

void usb_ep_release(struct usb_dev *d, struct usb_ep *ep)
{
    if (ep->hold && ep->cb) {
        ep->hold = false;
        requeue_irq(d, ep);
    }
}

int usb_irq_start(struct usb_dev *d, struct usb_ep *ep, uint32_t len, usb_irq_cb cb)
{
    if (!ep->buf)
        ep->buf = dma_alloc(pdev, 1, &ep->buf_dma);
    if (!ep->buf || len > 4096)
        return -1;
    ep->buf_len = len;
    ep->cb = cb;
    requeue_irq(d, ep);
    return 0;
}

int usb_dev_count(void)
{
    int n = 0;
    for (int i = 0; i < USB_MAX_DEVICES; i++)
        n += devs[i].used;
    return n;
}

struct usb_dev *usb_dev_at(int i) { return i >= 0 && i < USB_MAX_DEVICES && devs[i].used ? &devs[i] : NULL; }

/* ---- enumeration --------------------------------------------------------------- */

static const char *speed_name(int s)
{
    return s == USB_SPEED_LOW ? "low" : s == USB_SPEED_FULL ? "full" : s == USB_SPEED_HIGH ? "high" : s == USB_SPEED_SUPER ? "super" : "?";
}

static void probe_hub(struct usb_dev *hub);

static struct usb_dev *enumerate(int root_port, int speed, struct usb_dev *hub, int hub_port, uint32_t route, int depth)
{
    struct usb_dev *d = NULL;
    for (int i = 0; i < USB_MAX_DEVICES && !d; i++)
        if (!devs[i].used)
            d = &devs[i];
    if (!d)
        return NULL;
    memset(d, 0, sizeof *d);
    if (command(0, 0, TRB_ENABLE_SLOT << 10, 1000)) {
        klog("usb: Enable Slot failed");
        return NULL;
    }
    int slot = cmd_slot;
    if (slot < 1 || slot > (int)max_slots)
        return NULL;
    d->used = true;
    d->slot = slot;
    d->speed = speed;
    d->root_port = root_port;
    d->hub = hub;
    d->hub_port = hub_port;
    d->route = route;
    d->depth = depth;
    d->ctx = dma_alloc(pdev, 1, &d->ctx_dma);
    d->in = dma_alloc(pdev, 1, &d->in_dma);
    if (!d->ctx || !d->in || !ring_init(&d->ep0.ring)) {
        d->used = false;
        return NULL;
    }
    dcbaa[slot] = d->ctx_dma;
    slot_dev[slot] = d;
    d->ep0.dci = 1;
    d->ep0.type = 4;
    d->ep0.mps = speed == USB_SPEED_SUPER ? 512 : speed == USB_SPEED_HIGH ? 64 : 8;
    /* Address Device */
    memset(d->in, 0, ctx_size * 33);
    in_ctrl(d)[1] = 3; /* A0 | A1 */
    uint32_t *s = in_slot(d);
    s[0] = (route & 0xFFFFF) | ((uint32_t)speed << 20) | (1u << 27);
    s[1] = (uint32_t)root_port << 16;
    if (hub && hub->speed == USB_SPEED_HIGH && (speed == USB_SPEED_FULL || speed == USB_SPEED_LOW))
        s[2] = (uint32_t)hub->slot | ((uint32_t)hub_port << 8);
    else if (hub && hub->hub && (s[2] = out_slot(hub)[2] & 0xFFFF)) /* inherit the TT */
        ;
    fill_ep_ctx(in_ep(d, 1), &d->ep0, speed);
    int r = command(d->in_dma, 0, (TRB_ADDRESS_DEVICE << 10) | ((uint32_t)slot << 24), 2000);
    if (r) {
        klog("usb: port %d: Address Device failed (%d)", root_port, r);
        goto fail;
    }
    d->addr = (uint8_t)(out_slot(d)[3] & 0xFF);
    uint8_t dd[18];
    if (usb_control(d, 0x80, 6, 0x0100, 0, dd, 8)) {
        klog("usb: slot %d: no device descriptor", slot);
        goto fail;
    }
    if (dd[7] && dd[7] != d->ep0.mps && speed != USB_SPEED_SUPER) {
        d->ep0.mps = dd[7];
        memset(d->in, 0, ctx_size * 33);
        in_ctrl(d)[1] = 2; /* A1 */
        fill_ep_ctx(in_ep(d, 1), &d->ep0, speed);
        /* The ring keeps its position: point the context at the dequeue. */
        uint32_t *c = in_ep(d, 1);
        dma_addr_t deq = d->ep0.ring.dma + (dma_addr_t)d->ep0.ring.enq * sizeof(struct trb);
        c[2] = (uint32_t)deq | d->ep0.ring.cycle;
        c[3] = (uint32_t)(deq >> 32);
        if (command(d->in_dma, 0, (TRB_EVALUATE_CTX << 10) | ((uint32_t)slot << 24), 1000))
            klog("usb: slot %d: Evaluate Context failed", slot);
    }
    if (usb_control(d, 0x80, 6, 0x0100, 0, dd, 18))
        goto fail;
    d->vendor = (uint16_t)(dd[8] | dd[9] << 8);
    d->product = (uint16_t)(dd[10] | dd[11] << 8);
    d->dclass = dd[4];
    d->dsub = dd[5];
    d->dproto = dd[6];
    /* Product string (language 0x0409), best effort. */
    uint8_t sd[64];
    memset(sd, 0, sizeof sd);
    if (dd[15] && !usb_control(d, 0x80, 6, (uint16_t)(0x0300 | dd[15]), 0x0409, sd, sizeof sd))
        usb_desc_string(sd, sizeof sd, d->name, sizeof d->name);
    /* Configuration 0 */
    uint8_t ch[9];
    if (usb_control(d, 0x80, 6, 0x0200, 0, ch, 9))
        goto fail;
    uint16_t total = (uint16_t)(ch[2] | ch[3] << 8);
    if (total > 1024)
        total = 1024;
    static uint8_t cfg[1024];
    static struct usb_desc_config cd;
    memset(cfg, 0, sizeof cfg); /* a short reply must not leave the previous device's bytes */
    if (total < 9 || usb_control(d, 0x80, 6, 0x0200, 0, cfg, total) || usb_desc_parse_config(cfg, total, &cd))
        goto fail;
    if (usb_control(d, 0x00, 9, cd.value, 0, NULL, 0)) /* SET_CONFIGURATION */
        goto fail;
    d->config = cfg[5];
    char where[24];
    if (hub)
        k_snprintf(where, sizeof where, "%d hub port %d", root_port, hub_port);
    else
        k_snprintf(where, sizeof where, "%d", root_port);
    klog("usb: port %s: %04x:%04x \"%s\" %s speed, class %02x, slot %d, address %u", where, d->vendor, d->product, d->name, speed_name(speed), d->dclass,
         slot, d->addr);
    TEST_EVENT("USB_DEV slot=%d port=%d hubport=%d depth=%d vid=%04x pid=%04x speed=%s class=%02x", slot, root_port,
               hub_port, depth, d->vendor, d->product, speed_name(speed), d->dclass);
    /* Class drivers: the interface class decides (device class 0). */
    bool bound = false;
    uint8_t iclass = cd.niface ? cd.iface[0].cls : 0;
    if (d->dclass == 9 || iclass == 9) {
        d->is_hub = true;
        d->driver_name = "hub";
        bound = true;
        if (depth < 3)
            probe_hub(d);
    } else if (iclass == 3) {
        bound = usb_hid_probe(d, &cd);
    } else if (iclass == 8) {
        bound = usb_msc_probe(d, &cd);
    } else {
        bound = usb_raw_probe(d, &cd); /* 2.1a: Bluetooth HCI interfaces */
    }
    if (!bound)
        klog("usb: slot %d: no driver for class %02x/%02x", slot, d->dclass, iclass);
    return d;
fail:
    command(0, 0, (TRB_DISABLE_SLOT << 10) | ((uint32_t)slot << 24), 1000);
    dcbaa[slot] = 0;
    slot_dev[slot] = NULL;
    d->used = false;
    return NULL;
}

/* ---- hubs ------------------------------------------------------------------------- */

/* Resets one hub port; returns the speed of the device on it, or 0. */
static int hub_port_reset(struct usb_dev *hub, int p)
{
    bool ss = hub->speed == USB_SPEED_SUPER;
    uint8_t st[4];
    usb_control(hub, 0x23, 1, 16, (uint16_t)p, NULL, 0); /* CLEAR C_PORT_CONNECTION */
    usb_control(hub, 0x23, 3, 4, (uint16_t)p, NULL, 0);  /* SET_FEATURE PORT_RESET */
    uint64_t dl = time_ms() + 500;
    do {
        time_sleep_ms(10);
        if (usb_control(hub, 0xA3, 0, 0, (uint16_t)p, st, 4))
            return 0;
    } while (!(st[2] & 0x10) && time_ms() < dl); /* C_PORT_RESET */
    usb_control(hub, 0x23, 1, 20, (uint16_t)p, NULL, 0); /* CLEAR C_PORT_RESET */
    uint16_t status = (uint16_t)(st[0] | st[1] << 8);
    if (!(status & 2))
        return 0;
    time_sleep_ms(10);
    return ss ? USB_SPEED_SUPER : (status & 0x200) ? USB_SPEED_LOW : (status & 0x400) ? USB_SPEED_HIGH : USB_SPEED_FULL;
}

static void probe_hub(struct usb_dev *hub)
{
    uint8_t hd[16];
    memset(hd, 0, sizeof hd);
    bool ss = hub->speed == USB_SPEED_SUPER;
    uint32_t power_ms = 0;
    if (usb_control(hub, 0xA0, 6, ss ? 0x2A00 : 0x2900, 0, hd, sizeof hd) ||
        usb_desc_hub(hd, sizeof hd, &hub->hub_ports, &power_ms)) {
        klog("usb: hub slot %d: no hub descriptor", hub->slot);
        return;
    }
    if (usb_configure_eps(hub))
        klog("usb: hub slot %d: Configure Endpoint (hub) failed", hub->slot);
    klog("usb: hub slot %d: %d ports", hub->slot, hub->hub_ports);
    for (int p = 1; p <= hub->hub_ports; p++)
        usb_control(hub, 0x23, 3, 8, (uint16_t)p, NULL, 0); /* SET_FEATURE PORT_POWER */
    time_sleep_ms(power_ms + 20);
    for (int p = 1; p <= hub->hub_ports; p++) {
        uint8_t st[4];
        if (usb_control(hub, 0xA3, 0, 0, (uint16_t)p, st, 4))
            continue;
        uint16_t status = (uint16_t)(st[0] | st[1] << 8);
        if (!(status & 1)) /* no connection */
            continue;
        usb_control(hub, 0x23, 1, 16, (uint16_t)p, NULL, 0); /* CLEAR C_PORT_CONNECTION */
        usb_control(hub, 0x23, 3, 4, (uint16_t)p, NULL, 0);  /* SET_FEATURE PORT_RESET */
        uint64_t dl = time_ms() + 500;
        do {
            time_sleep_ms(10);
            if (usb_control(hub, 0xA3, 0, 0, (uint16_t)p, st, 4))
                break;
        } while (!(st[2] & 0x10) && time_ms() < dl); /* C_PORT_RESET */
        usb_control(hub, 0x23, 1, 20, (uint16_t)p, NULL, 0); /* CLEAR C_PORT_RESET */
        status = (uint16_t)(st[0] | st[1] << 8);
        if (!(status & 2)) {
            klog("usb: hub slot %d port %d: not enabled after reset", hub->slot, p);
            continue;
        }
        time_sleep_ms(10);
        int speed = ss ? USB_SPEED_SUPER : (status & 0x200) ? USB_SPEED_LOW : (status & 0x400) ? USB_SPEED_HIGH : USB_SPEED_FULL;
        uint32_t route = hub->route | ((uint32_t)(p > 15 ? 15 : p) << (4 * hub->depth));
        enumerate(hub->root_port, speed, hub, p, route, hub->depth + 1);
    }
}

/* Disables a device's slot and forgets it (unplug, reset). */
static void forget(struct usb_dev *d)
{
    usb_raw_detach(d);
    command(0, 0, (TRB_DISABLE_SLOT << 10) | ((uint32_t)d->slot << 24), 1000);
    dcbaa[d->slot] = 0;
    slot_dev[d->slot] = NULL;
    d->used = false;
}

/* ---- root ports --------------------------------------------------------------- */

static int port_speed(uint32_t ps) { return (int)((ps >> 10) & 0xF); }

static bool port_has_dev(int port)
{
    for (int i = 0; i < USB_MAX_DEVICES; i++)
        if (devs[i].used && devs[i].root_port == port)
            return true;
    return false;
}

static void root_port(int port)
{
    uint32_t ps = portsc(port);
    portsc_write(port, ps & PS_CHANGE); /* acknowledge changes */
    if (!(ps & PS_CCS) || port_has_dev(port))
        return;
    if (!port_is_usb3[port]) {
        portsc_write(port, PS_PR);
        uint64_t dl = time_ms() + 500;
        while (!(portsc(port) & PS_PRC) && time_ms() < dl)
            cpu_pause();
        portsc_write(port, PS_PRC);
        time_sleep_ms(10);
    }
    ps = portsc(port);
    if (!(ps & PS_PED)) {
        klog("usb: port %d: not enabled (PORTSC %x)", port, ps);
        return;
    }
    enumerate(port, port_speed(ps), NULL, 0, 0, 0);
}

static void scan_protocols(uint32_t hcc1)
{
    uint32_t off = (hcc1 >> 16) * 4;
    for (int guard = 0; off && guard < 32; guard++) {
        uint32_t v = r32(cap, off);
        uint8_t id = (uint8_t)v;
        if (id == 1) { /* legacy support: take ownership from the BIOS */
            w32(cap, off, v | (1u << 24));
            uint64_t dl = time_ms() + 1000;
            while ((r32(cap, off) & (1u << 16)) && time_ms() < dl)
                cpu_pause();
            if (r32(cap, off) & (1u << 16))
                klog("xhci: BIOS did not release the controller; continuing");
            w32(cap, off + 4, r32(cap, off + 4) & ~0xE01Fu); /* SMIs off */
        } else if (id == 2) { /* supported protocol */
            uint8_t major = (uint8_t)(v >> 24);
            uint32_t ports = r32(cap, off + 8);
            uint32_t first = ports & 0xFF, count = (ports >> 8) & 0xFF;
            for (uint32_t p = first; p < first + count && p < 256; p++)
                port_is_usb3[p] = major >= 3;
        }
        uint32_t next = (v >> 8) & 0xFF;
        off = next ? off + next * 4 : 0;
    }
}

static uint32_t resumes, reenumerated, lost;

static size_t info(char *t, size_t cap_)
{
    size_t n = (size_t)k_snprintf(t, cap_, "xhci irq=%s irqs=%llu commands=%llu transfer_events=%llu port_events=%llu devices=%d "
                                  "resumes=%u reenumerated=%u lost=%u\n",
                                  pci_irq_mode_name(irq.mode), (unsigned long long)irq_events,
                                  (unsigned long long)cmd_count, (unsigned long long)transfer_events,
                                  (unsigned long long)port_events, usb_dev_count(), resumes, reenumerated, lost);
    for (int i = 0; i < USB_MAX_DEVICES && n < cap_ - 160; i++)
        if (devs[i].used)
            n += (size_t)k_snprintf(t + n, cap_ - n, "usb slot=%d port=%d hubport=%d vid=%04x pid=%04x speed=%s driver=%s\n",
                                    devs[i].slot, devs[i].root_port, devs[i].hub_port, devs[i].vendor, devs[i].product,
                                    speed_name(devs[i].speed), devs[i].driver_name ? devs[i].driver_name : "-");
    n += usb_hid_info(t + n, cap_ - n);
    n += usb_msc_info(t + n, cap_ - n);
    n += usb_raw_info(t + n, cap_ - n);
    return n;
}

/* An interrupt IN transfer failed: the endpoint may be Halted (stall,
 * babble, transaction error). Reset Endpoint moves a halted endpoint to
 * Stopped; Set TR Dequeue then points it at the ring's enqueue position
 * (dropping whatever the failed TRB left behind), and the transfer is queued
 * again. If the endpoint was not halted, Reset fails with a context-state
 * error and the transfer is simply queued again. */
static void recover_irq_eps(void)
{
    for (int i = 0; i < USB_MAX_DEVICES; i++) {
        struct usb_dev *d = &devs[i];
        if (!d->used)
            continue;
        for (int k = 0; k < d->neps; k++) {
            struct usb_ep *ep = &d->eps[k];
            if (!ep->needs_recovery || !ep->cb)
                continue;
            ep->needs_recovery = false;
            ep->recoveries++;
            if (ep->recoveries <= 8)
                klog("usb: slot %d endpoint %d: transfer error (completion code %u), re-arming", d->slot, ep->dci,
                     ep->last_error);
            uint32_t sel = ((uint32_t)ep->dci << 16) | ((uint32_t)d->slot << 24);
            if (command(0, 0, (TRB_RESET_EP << 10) | sel, 1000) == 0) {
                dma_addr_t deq = ep->ring.dma + (dma_addr_t)ep->ring.enq * sizeof(struct trb);
                command(deq | ep->ring.cycle, 0, (TRB_SET_TR_DEQ << 10) | sel, 1000);
            }
            requeue_irq(d, ep);
        }
    }
}

/* 2.1a: resets a device's root port and enumerates it again (recovery
 * from a hung adapter, AURORA_USBRAW_RESET). Devices behind hubs are not
 * supported. Returns the new device or NULL. */
struct usb_dev *usb_reset_device(struct usb_dev *d)
{
    if (!d || !d->used || d->hub || d->is_hub)
        return NULL;
    int port = d->root_port;
    klog("usb: port %d: resetting slot %d (%04x:%04x)", port, d->slot, d->vendor, d->product);
    forget(d);
    uint32_t ps = portsc(port);
    if (!(ps & PS_CCS))
        return NULL;
    portsc_write(port, port_is_usb3[port] ? (1u << 31) : PS_PR); /* warm reset on USB3 ports */
    uint64_t dl = time_ms() + 500;
    while (!(portsc(port) & (PS_PRC | PS_WRC)) && time_ms() < dl)
        cpu_pause();
    portsc_write(port, PS_PRC | PS_WRC);
    time_sleep_ms(10);
    ps = portsc(port);
    if (!(ps & PS_PED)) {
        klog("usb: port %d: not enabled after reset (PORTSC %x)", port, ps);
        return NULL;
    }
    port_dirty[port] = false;
    return enumerate(port, port_speed(ps), NULL, 0, 0, 0);
}

static void usb_task(void *arg)
{
    UNUSED(arg);
    for (;;) {
        xhci_poll();
        recover_irq_eps();
        for (uint32_t p = 1; p <= max_ports; p++)
            if (port_dirty[p]) {
                port_dirty[p] = false;
                uint32_t ps = portsc(p);
                if (!(ps & PS_CCS)) {
                    /* Unplugged: forget the devices on that port. */
                    for (int i = 0; i < USB_MAX_DEVICES; i++)
                        if (devs[i].used && devs[i].root_port == (int)p) {
                            klog("usb: port %u: device slot %d disconnected", p, devs[i].slot);
                            devs[i].gone = true;
                            if (devs[i].disconnect) /* 1.7: the class driver lets go first */
                                devs[i].disconnect(&devs[i]);
                            forget(&devs[i]); /* 2.1: also detaches /dev/usbraw */
                        }
                    portsc_write((int)p, ps & PS_CHANGE);
                } else {
                    root_port((int)p);
                }
            }
        uint64_t f = irq_save();
        if ((ev_ring[ev_deq].control & 1) != ev_cycle)
            sched_wait_on(&usb_wq, 50);
        irq_restore(f);
    }
}

bool xhci_init(void)
{
    const struct pci_dev *p = pci_find_class(0x0C, 0x03, 0x30, 0);
    pdev = p;
    if (!p)
        return false;
    pci_enable_mmio(p);
    uint64_t size;
    cap = pci_map_bar(p, 0, &size);
    if (!cap || size < 0x1000)
        return false;
    uint8_t caplen = cap[0];
    uint16_t version = (uint16_t)(r32(cap, 0) >> 16); /* 32-bit access: some models do not decode 16-bit reads */
    uint32_t hcs1 = r32(cap, 0x04), hcs2 = r32(cap, 0x08), hcc1 = r32(cap, 0x10);
    op = cap + caplen;
    rt = cap + (r32(cap, 0x18) & ~0x1Fu);
    db = cap + (r32(cap, 0x14) & ~0x3u);
    max_slots = hcs1 & 0xFF;
    max_ports = (hcs1 >> 24) & 0xFF;
    ctx_size = (hcc1 & (1u << 2)) ? 64 : 32;
    if (!(hcc1 & 1))
        klog("xhci: note: controller is not 64-bit capable");
    scan_protocols(hcc1);
    /* Stop, reset. */
    w32(op, 0x00, r32(op, 0x00) & ~1u);
    uint64_t dl = time_ms() + 100;
    while (!(r32(op, 0x04) & 1) && time_ms() < dl)
        cpu_pause();
    w32(op, 0x00, 2); /* HCRST */
    dl = time_ms() + 1000;
    while ((r32(op, 0x00) & 2) && time_ms() < dl)
        cpu_pause();
    while ((r32(op, 0x04) & (1u << 11)) && time_ms() < dl) /* CNR */
        cpu_pause();
    if (r32(op, 0x00) & 2) {
        klog("xhci: reset did not complete");
        return false;
    }
    if (max_slots > 64)
        max_slots = 64;
    w32(op, 0x38, max_slots);
    dcbaa = dma_alloc(pdev, 1, &dcbaa_dma);
    if (!dcbaa)
        return false;
    uint32_t nscratch = ((hcs2 >> 27) & 0x1F) | (((hcs2 >> 21) & 0x1F) << 5);
    if (nscratch) {
        dma_addr_t arr_dma;
        uint64_t *arr = dma_alloc(pdev, 1, &arr_dma);
        if (!arr || nscratch > 512)
            return false;
        for (uint32_t i = 0; i < nscratch; i++) {
            dma_addr_t pg;
            if (!dma_alloc(pdev, 1, &pg))
                return false;
            arr[i] = pg;
        }
        dcbaa[0] = arr_dma;
    }
    w64(op, 0x30, dcbaa_dma);
    if (!ring_init(&cmd_ring))
        return false;
    w64(op, 0x18, cmd_ring.dma | 1); /* RCS */
    /* Event ring + segment table */
    ev_ring = dma_alloc(pdev, 1, &ev_dma);
    dma_addr_t erst_dma;
    uint64_t *erst = dma_alloc(pdev, 1, &erst_dma);
    erst_dma_saved = erst_dma;
    hcc1_saved = hcc1;
    ctl_buf = dma_alloc(pdev, 1, &ctl_dma);
    if (!ev_ring || !erst || !ctl_buf)
        return false;
    erst[0] = ev_dma;
    erst[1] = RING_TRBS;
    ev_deq = 0;
    ev_cycle = 1;
    w32(rt, 0x20 + 0x08, 1);         /* ERSTSZ */
    w64(rt, 0x20 + 0x18, ev_dma);   /* ERDP */
    w64(rt, 0x20 + 0x10, erst_dma); /* ERSTBA */
    w32(rt, 0x20 + 0x04, 4000);      /* IMOD: 1 ms */
    pci_irq_setup(p, 1, on_irq, NULL, &irq);
    w32(rt, 0x20, 2 | 1);            /* IMAN: IE, clear IP */
    w32(op, 0x00, (1u << 2) | 1u);   /* INTE, RS */
    dl = time_ms() + 100;
    while ((r32(op, 0x04) & 1) && time_ms() < dl)
        cpu_pause();

    klog("xhci: %04x:%04x version %x.%02x, %u slots, %u ports, %u-byte contexts, %u scratchpad pages, irq %s",
         p->vendor, p->device, version >> 8, version & 0xFF, max_slots, max_ports, ctx_size, nscratch,
         pci_irq_mode_name(irq.mode));
    /* Power the ports (when the controller lets software do it), then
     * give devices time to connect. */
    if (hcc1 & (1u << 3))
        for (uint32_t i = 1; i <= max_ports; i++)
            portsc_write((int)i, PS_PP);
    time_sleep_ms(50);
    for (uint32_t i = 1; i <= max_ports; i++)
        root_port((int)i);
    for (uint32_t i = 1; i <= max_ports; i++)
        port_dirty[i] = false;
    hwinfo_register(info);
    static const struct devpm_ops pm = { "xhci", 30, xhci_suspend, xhci_resume };
    devpm_register(&pm);
    if (!task_create("usb", usb_task, NULL, NULL))
        klog("xhci: cannot start the usb task");
    return true;
}

/* ---- 1.4: S3 ------------------------------------------------------------------ */
/* The controller is reset by S3 and the devices behind it lose their
 * addresses and configuration. Resume programs the controller again with
 * the memory allocated at boot, then enumerates every known device again
 * on the same port (root ports first, then hub ports by depth) keeping its
 * struct usb_dev: a device that answers with the same vendor/product gets
 * its class driver's resume hook (HID: protocol, idle, interrupt transfers;
 * mass storage: endpoints, TEST UNIT READY), so /dev/input and /dev/disk
 * names stay. A device that is gone (or replaced) is dropped. */
static bool controller_start(void)
{
    w32(op, 0x00, r32(op, 0x00) & ~1u);
    uint64_t dl = time_ms() + 100;
    while (!(r32(op, 0x04) & 1) && time_ms() < dl)
        cpu_pause();
    w32(op, 0x00, 2); /* HCRST */
    dl = time_ms() + 1000;
    while ((r32(op, 0x00) & 2) && time_ms() < dl)
        cpu_pause();
    while ((r32(op, 0x04) & (1u << 11)) && time_ms() < dl) /* CNR */
        cpu_pause();
    if (r32(op, 0x00) & 2)
        return false;
    w32(op, 0x38, max_slots);
    for (uint32_t i = 1; i < 256 && i <= max_slots; i++)
        dcbaa[i] = 0;
    w64(op, 0x30, dcbaa_dma);
    usb_ring_reset(&cmd_ring);
    w64(op, 0x18, cmd_ring.dma | 1);
    memset(ev_ring, 0, RING_TRBS * sizeof(struct trb));
    ev_deq = 0;
    ev_cycle = 1;
    w32(rt, 0x20 + 0x08, 1);
    w64(rt, 0x20 + 0x18, ev_dma);
    w64(rt, 0x20 + 0x10, erst_dma_saved);
    w32(rt, 0x20 + 0x04, 4000);
    w32(rt, 0x20, 2 | 1);
    w32(op, 0x00, (1u << 2) | 1u);
    dl = time_ms() + 100;
    while ((r32(op, 0x04) & 1) && time_ms() < dl)
        cpu_pause();
    if (hcc1_saved & (1u << 3))
        for (uint32_t i = 1; i <= max_ports; i++)
            portsc_write((int)i, PS_PP);
    return true;
}

/* Enable Slot, Address Device, descriptors, SET_CONFIGURATION for a
 * device we knew before the suspend. */
static int readdress(struct usb_dev *d)
{
    if (command(0, 0, TRB_ENABLE_SLOT << 10, 1000))
        return -1;
    int slot = cmd_slot;
    if (slot < 1 || slot > (int)max_slots)
        return -1;
    d->slot = slot;
    dcbaa[slot] = d->ctx_dma;
    slot_dev[slot] = d;
    memset(d->ctx, 0, 4096);
    usb_ring_reset(&d->ep0.ring);
    d->ep0.mps = d->speed == USB_SPEED_SUPER ? 512 : d->speed == USB_SPEED_HIGH ? 64 : 8;
    memset(d->in, 0, ctx_size * 33);
    in_ctrl(d)[1] = 3;
    uint32_t *s = in_slot(d);
    struct usb_dev *hub = d->hub;
    s[0] = (d->route & 0xFFFFF) | ((uint32_t)d->speed << 20) | (1u << 27);
    s[1] = (uint32_t)d->root_port << 16;
    if (hub && hub->speed == USB_SPEED_HIGH && (d->speed == USB_SPEED_FULL || d->speed == USB_SPEED_LOW))
        s[2] = (uint32_t)hub->slot | ((uint32_t)d->hub_port << 8);
    else if (hub && hub->hub)
        s[2] = out_slot(hub)[2] & 0xFFFF;
    fill_ep_ctx(in_ep(d, 1), &d->ep0, d->speed);
    if (command(d->in_dma, 0, (TRB_ADDRESS_DEVICE << 10) | ((uint32_t)slot << 24), 2000))
        return -2;
    d->addr = (uint8_t)(out_slot(d)[3] & 0xFF);
    uint8_t dd[18];
    if (usb_control(d, 0x80, 6, 0x0100, 0, dd, 8))
        return -3;
    if (dd[7] && dd[7] != d->ep0.mps && d->speed != USB_SPEED_SUPER) {
        d->ep0.mps = dd[7];
        memset(d->in, 0, ctx_size * 33);
        in_ctrl(d)[1] = 2;
        fill_ep_ctx(in_ep(d, 1), &d->ep0, d->speed);
        uint32_t *c = in_ep(d, 1);
        dma_addr_t deq = d->ep0.ring.dma + (dma_addr_t)d->ep0.ring.enq * sizeof(struct trb);
        c[2] = (uint32_t)deq | d->ep0.ring.cycle;
        c[3] = (uint32_t)(deq >> 32);
        command(d->in_dma, 0, (TRB_EVALUATE_CTX << 10) | ((uint32_t)slot << 24), 1000);
    }
    if (usb_control(d, 0x80, 6, 0x0100, 0, dd, 18))
        return -3;
    uint16_t vid = (uint16_t)(dd[8] | dd[9] << 8), pid = (uint16_t)(dd[10] | dd[11] << 8);
    if (vid != d->vendor || pid != d->product) {
        klog("usb: slot %d: %04x:%04x answered where %04x:%04x was before the suspend", slot, vid, pid, d->vendor,
             d->product);
        return -4;
    }
    if (usb_control(d, 0x00, 9, d->config, 0, NULL, 0))
        return -5;
    for (int i = 0; i < d->neps; i++)
        if (d->eps[i].ring.trbs)
            usb_ring_reset(&d->eps[i].ring);
    return 0;
}

static void drop_device(struct usb_dev *d)
{
    usb_raw_detach(d); /* 2.1: a dropped adapter's node goes away (no-op otherwise) */
    if (d->slot > 0 && slot_dev[d->slot] == d) {
        slot_dev[d->slot] = NULL;
        dcbaa[d->slot] = 0;
    }
    d->used = false;
}

static int hub_resume(struct usb_dev *hub)
{
    if (usb_configure_eps(hub))
        return -1;
    for (int p = 1; p <= hub->hub_ports; p++)
        usb_control(hub, 0x23, 3, 8, (uint16_t)p, NULL, 0); /* PORT_POWER */
    time_sleep_ms(120);
    return 0;
}

static int xhci_suspend(void)
{
    for (int i = 0; i < USB_MAX_DEVICES; i++)
        for (int k = 0; k < devs[i].neps; k++)
            devs[i].eps[k].done = true; /* no synchronous waiter survives */
    w32(op, 0x00, r32(op, 0x00) & ~1u); /* R/S = 0 */
    uint64_t dl = time_ms() + 100;
    while (!(r32(op, 0x04) & 1) && time_ms() < dl) /* HCHalted */
        cpu_pause();
    return 0;
}

static int xhci_resume(void)
{
    if (!controller_start()) {
        klog("xhci: controller did not restart after resume");
        return AE_IO;
    }
    for (int i = 0; i < 256; i++)
        slot_dev[i] = NULL;
    time_sleep_ms(50); /* devices connect, as at boot */
    int ok = 0, bad = 0;
    for (int depth = 0; depth <= 3; depth++)
        for (int i = 0; i < USB_MAX_DEVICES; i++) {
            struct usb_dev *d = &devs[i];
            if (!d->used || d->depth != depth)
                continue;
            if (d->hub && !d->hub->used) {
                drop_device(d);
                bad++;
                continue;
            }
            int speed = d->speed;
            if (!d->hub) {
                uint32_t ps = portsc(d->root_port);
                if (!(ps & PS_CCS)) {
                    klog("usb: port %d: device gone after resume", d->root_port);
                    drop_device(d);
                    bad++;
                    continue;
                }
                if (!port_is_usb3[d->root_port]) {
                    portsc_write(d->root_port, PS_PR);
                    uint64_t dl = time_ms() + 500;
                    while (!(portsc(d->root_port) & PS_PRC) && time_ms() < dl)
                        cpu_pause();
                    portsc_write(d->root_port, PS_PRC);
                    time_sleep_ms(10);
                } else {
                    uint64_t dl = time_ms() + 500; /* USB 3 ports train by themselves */
                    while (!(portsc(d->root_port) & PS_PED) && time_ms() < dl)
                        cpu_pause();
                }
                portsc_write(d->root_port, portsc(d->root_port) & PS_CHANGE);
                speed = port_speed(portsc(d->root_port));
            } else {
                speed = hub_port_reset(d->hub, d->hub_port);
            }
            if (speed != d->speed) {
                klog("usb: slot %d: speed %d after resume (was %d); dropped", d->slot, speed, d->speed);
                drop_device(d);
                bad++;
                continue;
            }
            int r = readdress(d);
            if (!r) {
                if (d->is_hub)
                    r = hub_resume(d);
                else if (d->driver_name && !strcmp(d->driver_name, "hid"))
                    r = usb_hid_resume(d);
                else if (d->driver_name && !strcmp(d->driver_name, "msc"))
                    r = usb_msc_resume(d);
                else if (d->driver_name && !strcmp(d->driver_name, "raw"))
                    r = usb_raw_resume(d); /* 2.1: Bluetooth adapters */
            }
            if (r) {
                klog("usb: %04x:%04x (port %d hub port %d) not restored after resume (%d)", d->vendor, d->product,
                     d->root_port, d->hub_port, r);
                drop_device(d);
                bad++;
                continue;
            }
            ok++;
            TEST_EVENT("USB_REENUM slot=%d port=%d hubport=%d vid=%04x pid=%04x driver=%s", d->slot, d->root_port,
                       d->hub_port, d->vendor, d->product, d->driver_name ? d->driver_name : "-");
        }
    for (uint32_t i = 1; i <= max_ports; i++)
        port_dirty[i] = false;
    resumes++;
    reenumerated += (uint32_t)ok;
    lost += (uint32_t)bad;
    klog("xhci: resumed; %d device(s) enumerated again, %d lost", ok, bad);
    return 0;
}

uint32_t xhci_resume_stats(uint32_t *re, uint32_t *gone)
{
    *re = reenumerated;
    *gone = lost;
    return resumes;
}
