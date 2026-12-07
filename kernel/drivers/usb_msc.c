/* USB mass storage, bulk-only transport with SCSI commands (0.8e):
 * INQUIRY, TEST UNIT READY, READ CAPACITY(10), READ(10), WRITE(10),
 * SYNCHRONIZE CACHE(10), REQUEST SENSE. Each stick becomes a blkdev
 * ("usb0", ...) with its GPT partitions. 512-byte logical blocks only;
 * LUN 0 only. */
#include "drivers/usb.h"
#include "drivers/usb_desc.h"
#include "drivers/blkdev.h"
#include "drivers/virtio.h"
#include "core/log.h"
#include "core/time.h"
#include "lib.h"

#define MAX_MSC 2
#define XFER_SECTORS 32 /* 16 KiB per command: one TRB, never across 64 KiB */

struct msc {
    struct blkdev bd;
    bool registered; /* 1.7: bd is in the block registry (kept across replugs) */
    struct usb_dev *dev; /* NULL: the slot is free */
    struct usb_ep *in, *out;
    uint32_t tag;
    uint64_t cmds, errors, resets;
};

static struct msc mscs[MAX_MSC];
static int nmsc;

/* A 16 KiB buffer aligned to 16 KiB (so it never crosses a 64 KiB line). */
static uint8_t *dma16k(dma_addr_t *addr)
{
    dma_addr_t p;
    uint8_t *v = usb_dma_alloc(8, &p); /* aligned in device address space, which is what the TRB rule is about */
    if (!v)
        return NULL;
    uint64_t skip = (16384 - (p & 16383)) & 16383;
    *addr = p + skip;
    return v + skip;
}

static int bot(struct msc *m, const uint8_t *cb, uint8_t cblen, void *data, uint32_t len, bool in)
{
    uint8_t cbw[31];
    memset(cbw, 0, sizeof cbw);
    uint32_t tag = ++m->tag;
    cbw[0] = 'U'; cbw[1] = 'S'; cbw[2] = 'B'; cbw[3] = 'C';
    memcpy(cbw + 4, &tag, 4);
    memcpy(cbw + 8, &len, 4);
    cbw[12] = in ? 0x80 : 0;
    cbw[13] = 0;
    cbw[14] = cblen;
    memcpy(cbw + 15, cb, cblen);
    m->cmds++;
    uint32_t got = 0;
    if (usb_bulk(m->dev, m->out, cbw, 31, &got, 2000)) {
        m->errors++;
        return -1;
    }
    if (len) {
        int r = usb_bulk(m->dev, in ? m->in : m->out, data, len, &got, 5000);
        if (r && r != -6) { /* -6: stall, the CSW still follows */
            m->errors++;
            return -1;
        }
    }
    uint8_t csw[13];
    if (usb_bulk(m->dev, m->in, csw, 13, &got, 2000) || got != 13 || memcmp(csw, "USBS", 4)) {
        m->errors++;
        return -1;
    }
    uint32_t t;
    memcpy(&t, csw + 4, 4);
    if (t != tag) {
        m->errors++;
        return -1;
    }
    return csw[12]; /* 0 passed, 1 failed, 2 phase error */
}

static int scsi_rw(struct msc *m, bool write, uint64_t lba, uint32_t count, void *buf)
{
    if (lba > 0xFFFFFFFFull || count > XFER_SECTORS)
        return -1;
    uint8_t cb[10] = { write ? 0x2A : 0x28, 0, (uint8_t)(lba >> 24), (uint8_t)(lba >> 16), (uint8_t)(lba >> 8),
                       (uint8_t)lba, 0, (uint8_t)(count >> 8), (uint8_t)count, 0 };
    for (int attempt = 0; attempt < 2; attempt++) {
        int r = bot(m, cb, 10, buf, count * 512, !write);
        if (r == 0)
            return 0;
        if (r < 0)
            return -1;
        uint8_t sense[18], rs[6] = { 0x03, 0, 0, 0, 18, 0 };
        bot(m, rs, 6, sense, 18, true); /* clears the condition */
    }
    return -1;
}

static int msc_read(struct blkdev *d, uint64_t lba, uint32_t count, void *buf) { return scsi_rw(d->priv, false, lba, count, buf); }
static int msc_write(struct blkdev *d, uint64_t lba, uint32_t count, const void *buf)
{
    return scsi_rw(d->priv, true, lba, count, (void *)buf);
}
static int msc_flush(struct blkdev *d)
{
    uint8_t cb[10] = { 0x35 };
    return bot(d->priv, cb, 10, NULL, 0, false) == 0 ? 0 : -1;
}

/* 1.7: safe eject: SYNCHRONIZE CACHE, then START STOP UNIT (LoEj). */
static int msc_eject(struct blkdev *d)
{
    struct msc *m = d->priv;
    if (!m->dev)
        return -1;
    msc_flush(d);
    uint8_t cb[6] = { 0x1B, 0, 0, 0, 0x02, 0 };
    return bot(m, cb, 6, NULL, 0, false) == 0 ? 0 : -1;
}

static const struct blk_ops ops = { msc_read, msc_write, msc_flush, NULL, msc_eject };

/* 1.7: unplugged (usb task): the block device and its mounts go. */
static void msc_disconnect(struct usb_dev *d)
{
    for (int i = 0; i < MAX_MSC; i++)
        if (mscs[i].dev == d) {
            klog("usb-msc: %s: device removed", mscs[i].bd.name);
            blkdev_gone(&mscs[i].bd);
            mscs[i].dev = NULL;
        }
}

bool usb_msc_probe(struct usb_dev *d, const struct usb_desc_config *c)
{
    /* 1.7: a free slot (a removed stick's slot is reused, with its name) */
    int slot = -1;
    for (int i = 0; i < MAX_MSC && slot < 0; i++)
        if (!mscs[i].dev && (i < nmsc || i == nmsc))
            slot = i;
    if (slot < 0)
        return false;
    struct msc *m = &mscs[slot];
    bool registered = m->registered;
    struct blkdev keep = m->bd;
    memset(m, 0, sizeof *m);
    if (registered) {
        m->bd = keep;
        m->registered = true;
    }
    m->dev = d;
    for (int ii = 0; ii < c->niface && (!m->in || !m->out); ii++) {
        const struct usb_desc_iface *ifc = &c->iface[ii];
        if (ifc->cls != 8 || ifc->sub != 6 || ifc->proto != 0x50)
            continue; /* SCSI transparent, bulk-only transport */
        for (int ei = 0; ei < ifc->nep && d->neps < 4; ei++) {
            const struct usb_desc_ep *de = &ifc->ep[ei];
            if ((de->attr & 3) != 2 || ((de->addr & 0x80) ? m->in : m->out))
                continue; /* bulk; one endpoint per direction */
            struct usb_ep *ep = &d->eps[d->neps++];
            memset(ep, 0, sizeof *ep);
            ep->addr = de->addr;
            ep->dci = (ep->addr & 0xF) * 2 + ((ep->addr & 0x80) ? 1 : 0);
            ep->type = (ep->addr & 0x80) ? 6 : 2;
            ep->mps = de->mps;
            ep->buf = dma16k(&ep->buf_dma);
            ep->buf_len = XFER_SECTORS * 512;
            if (!ep->buf)
                return false;
            if (ep->addr & 0x80)
                m->in = ep;
            else
                m->out = ep;
        }
    }
    if (!m->in || !m->out) {
        klog("usb-msc: slot %d: not a SCSI bulk-only device", d->slot);
        return false;
    }
    if (usb_configure_eps(d)) {
        klog("usb-msc: slot %d: Configure Endpoint failed", d->slot);
        return false;
    }
    uint8_t inq[36], cb6[6] = { 0x12, 0, 0, 0, 36, 0 };
    if (bot(m, cb6, 6, inq, 36, true) != 0) {
        klog("usb-msc: slot %d: INQUIRY failed", d->slot);
        return false;
    }
    uint8_t tur[6] = { 0 };
    for (int i = 0; i < 20 && bot(m, tur, 6, NULL, 0, false) != 0; i++) {
        uint8_t sense[18], rs[6] = { 0x03, 0, 0, 0, 18, 0 };
        bot(m, rs, 6, sense, 18, true);
        time_sleep_ms(50);
    }
    uint8_t cap[8], rc[10] = { 0x25 };
    if (bot(m, rc, 10, cap, 8, true) != 0) {
        klog("usb-msc: slot %d: READ CAPACITY failed", d->slot);
        return false;
    }
    uint32_t last = (uint32_t)cap[0] << 24 | cap[1] << 16 | cap[2] << 8 | cap[3];
    uint32_t bs = (uint32_t)cap[4] << 24 | cap[5] << 16 | cap[6] << 8 | cap[7];
    if (bs != 512) {
        klog("usb-msc: slot %d: %u-byte blocks are not supported", d->slot, bs);
        return false;
    }
    char vendor[9], product[17];
    memcpy(vendor, inq + 8, 8);
    vendor[8] = 0;
    memcpy(product, inq + 16, 16);
    product[16] = 0;
    for (int i = 15; i >= 0 && product[i] == ' '; i--)
        product[i] = 0;
    for (int i = 7; i >= 0 && vendor[i] == ' '; i--)
        vendor[i] = 0;
    k_snprintf(m->bd.name, sizeof m->bd.name, "usb%d", slot);
    k_snprintf(m->bd.model, sizeof m->bd.model, "%s %s", vendor, product);
    m->bd.sectors = (uint64_t)last + 1;
    m->bd.max_sectors = XFER_SECTORS;
    m->bd.flags = BLK_REMOVABLE;
    m->bd.ops = &ops;
    m->bd.priv = m;
    if (slot == nmsc)
        nmsc++;
    d->driver_name = "msc";
    d->disconnect = msc_disconnect;
    klog("usb-msc: slot %d: \"%s\", %llu MiB, bulk-only transport", d->slot, m->bd.model,
         (unsigned long long)(m->bd.sectors / 2048));
    m->registered = blkdev_register(&m->bd) || m->registered;
    return true;
}

size_t usb_msc_info(char *t, size_t cap)
{
    size_t n = 0;
    for (int i = 0; i < nmsc && n + 100 < cap; i++)
        if (mscs[i].dev)
        n += (size_t)k_snprintf(t + n, cap - n, "usb-msc name=%s cmds=%llu errors=%llu\n", mscs[i].bd.name,
                                (unsigned long long)mscs[i].cmds, (unsigned long long)mscs[i].errors);
    return n;
}

/* 1.4 S3: the stick was addressed and configured again (drivers/xhci.c);
 * the bulk endpoints are added back and the unit is waited for, so the
 * block device (same name) works again. */
int usb_msc_resume(struct usb_dev *d)
{
    for (int i = 0; i < nmsc; i++) {
        struct msc *m = &mscs[i];
        if (m->dev != d)
            continue;
        if (usb_configure_eps(d))
            return -1;
        uint8_t tur[6] = { 0 };
        int r = -1;
        for (int k = 0; k < 20 && (r = bot(m, tur, 6, NULL, 0, false)) != 0; k++) {
            uint8_t sense[18], rs[6] = { 0x03, 0, 0, 0, 18, 0 };
            bot(m, rs, 6, sense, 18, true); /* the reset is reported as a unit attention */
            time_sleep_ms(20);
        }
        return r ? -2 : 0;
    }
    return 0;
}
