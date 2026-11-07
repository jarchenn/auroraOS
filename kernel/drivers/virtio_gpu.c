/* virtio-gpu, 2D only (drivers/virtio_gpu.h). Modern virtio-pci
 * transport: the common, notify and device configuration structures are
 * found through the vendor-specific PCI capabilities (virtio 1.x, 4.1.4).
 * Runs under the BKL; commands are polled (no interrupt is needed for a
 * synchronous control queue). */
#include "drivers/virtio_gpu.h"
#include "drivers/virtio.h"
#include "drivers/pci.h"
#include "drivers/hwinfo.h"
#include "memory/uvm.h"
#include "core/time.h"
#include "core/log.h"
#include "arch/x86_64/io.h"
#include "lib.h"

#define mb() __atomic_thread_fence(__ATOMIC_SEQ_CST)

/* virtio_pci_cap cfg_type */
#define CAP_COMMON 1
#define CAP_NOTIFY 2
#define CAP_DEVICE 4

/* common configuration offsets */
#define C_DFSELECT 0
#define C_DF 4
#define C_GFSELECT 8
#define C_GF 12
#define C_NUMQ 18
#define C_STATUS 20
#define C_QSELECT 22
#define C_QSIZE 24
#define C_QENABLE 28
#define C_QNOTIFYOFF 30
#define C_QDESC 32
#define C_QDRIVER 40
#define C_QDEVICE 48

#define ST_ACK 1
#define ST_DRIVER 2
#define ST_DRIVER_OK 4
#define ST_FEATURES_OK 8
#define ST_FAILED 128

/* virtio-gpu commands and responses */
#define CMD_GET_DISPLAY_INFO 0x0100
#define CMD_RESOURCE_CREATE_2D 0x0101
#define CMD_SET_SCANOUT 0x0103
#define CMD_RESOURCE_FLUSH 0x0104
#define CMD_TRANSFER_TO_HOST_2D 0x0105
#define CMD_RESOURCE_ATTACH_BACKING 0x0106
#define RESP_OK_NODATA 0x1100
#define RESP_OK_DISPLAY_INFO 0x1101
#define FORMAT_B8G8R8X8 2 /* XRGB8888 in little-endian memory */

struct ctrl_hdr {
    uint32_t type, flags;
    uint64_t fence_id;
    uint32_t ctx_id, padding;
};
struct vrect {
    uint32_t x, y, width, height;
};
struct display_info {
    struct ctrl_hdr hdr;
    struct {
        struct vrect r;
        uint32_t enabled, flags;
    } pmodes[16];
};
struct create_2d {
    struct ctrl_hdr hdr;
    uint32_t resource_id, format, width, height;
};
struct set_scanout {
    struct ctrl_hdr hdr;
    struct vrect r;
    uint32_t scanout_id, resource_id;
};
struct flush {
    struct ctrl_hdr hdr;
    struct vrect r;
    uint32_t resource_id, padding;
};
struct transfer {
    struct ctrl_hdr hdr;
    struct vrect r;
    uint64_t offset;
    uint32_t resource_id, padding;
};
struct attach_backing {
    struct ctrl_hdr hdr;
    uint32_t resource_id, nr_entries;
    struct {
        uint64_t addr;
        uint32_t length, padding;
    } e[1]; /* nr_entries follow */
};

#define BACKING_CHUNK_PAGES 64
#define MAX_BACKING_ENTRIES 240

static struct {
    bool ok, failed;
    volatile uint8_t *common, *notify, *devcfg;
    uint32_t notify_mult;
    uint16_t notify_off;
    struct virtq q;
    uint8_t *cmd, *resp;   /* one page each */
    phys_addr_t cmd_phys, resp_phys;
    int nout;
    struct vgpu_output out[VGPU_MAX_OUTPUTS];
    struct {
        uint8_t *chunk[MAX_BACKING_ENTRIES]; /* kernel pointers of the backing chunks */
        int nchunks;
        uint32_t res;
    } back[VGPU_MAX_OUTPUTS];
    uint32_t bw, bh;
    uint64_t commands, timeouts, errors;
} G;

static uint8_t c8(unsigned o) { return G.common[o]; }
static uint16_t c16(unsigned o) { return *(volatile uint16_t *)(G.common + o); }
static uint32_t c32(unsigned o) { return *(volatile uint32_t *)(G.common + o); }
static void w8(unsigned o, uint8_t v) { G.common[o] = v; }
static void w16(unsigned o, uint16_t v) { *(volatile uint16_t *)(G.common + o) = v; }
static void w32(unsigned o, uint32_t v) { *(volatile uint32_t *)(G.common + o) = v; }
static void w64(unsigned o, uint64_t v)
{
    w32(o, (uint32_t)v);
    w32(o + 4, (uint32_t)(v >> 32));
}

/* Sends cmd[0..clen) and waits for resp[0..rlen). */
static bool submit(size_t clen, size_t rlen, uint32_t want)
{
    if (G.failed)
        return false;
    struct virtio_buf b[2] = { { G.cmd_phys, (uint32_t)clen, false }, { G.resp_phys, (uint32_t)rlen, true } };
    memset(G.resp, 0, rlen);
    if (virtq_submit(&G.q, b, 2) < 0) {
        G.errors++;
        return false;
    }
    mb();
    *(volatile uint16_t *)(G.notify + (uint32_t)G.notify_off * G.notify_mult) = 0;
    G.commands++;
    uint64_t dl = time_ms() + 1000;
    for (;;) {
        uint32_t len;
        if (virtq_reap(&G.q, &len) >= 0)
            break;
        if (time_ms() > dl) {
            G.timeouts++;
            G.failed = true;
            klog("virtio-gpu: command %x timed out; device offline", ((struct ctrl_hdr *)G.cmd)->type);
            return false;
        }
        cpu_pause();
    }
    uint32_t type = ((struct ctrl_hdr *)G.resp)->type;
    if (type != want) {
        G.errors++;
        klog("virtio-gpu: command %x answered %x", ((struct ctrl_hdr *)G.cmd)->type, type);
        return false;
    }
    return true;
}

static void hdr(uint32_t type)
{
    memset(G.cmd, 0, 4096);
    ((struct ctrl_hdr *)G.cmd)->type = type;
}

static bool find_caps(const struct pci_dev *d)
{
    volatile uint8_t *bars[6] = { 0 };
    uint64_t sizes[6] = { 0 };
    uint8_t p = pci_read8(d, 0x34) & 0xFC;
    for (int guard = 0; p && guard < 48; guard++) {
        uint8_t id = pci_read8(d, p);
        if (id == 0x09) {
            uint8_t type = pci_read8(d, (uint8_t)(p + 3)), bar = pci_read8(d, (uint8_t)(p + 4));
            uint32_t off = pci_read32(d, (uint8_t)(p + 8)), len = pci_read32(d, (uint8_t)(p + 12));
            if (bar < 6 && !bars[bar])
                bars[bar] = pci_map_bar(d, bar, &sizes[bar]); /* one mapping per BAR */
            uint64_t size = bar < 6 ? sizes[bar] : 0;
            volatile uint8_t *base = bar < 6 ? bars[bar] : NULL;
            if (base && (uint64_t)off + len <= size) {
                if (type == CAP_COMMON && !G.common)
                    G.common = base + off;
                else if (type == CAP_NOTIFY && !G.notify) {
                    G.notify = base + off;
                    G.notify_mult = pci_read32(d, (uint8_t)(p + 16));
                } else if (type == CAP_DEVICE && !G.devcfg)
                    G.devcfg = base + off;
            }
        }
        p = pci_read8(d, (uint8_t)(p + 1)) & 0xFC;
    }
    return G.common && G.notify && G.devcfg;
}

static bool setup_queue(void)
{
    w16(C_QSELECT, 0);
    uint16_t num = c16(C_QSIZE);
    if (num == 0)
        return false;
    if (num > 64)
        num = 64;
    w16(C_QSIZE, num);
    size_t desc = 16u * num, avail = 6u + 2u * num, used = 6u + 8u * num;
    size_t bytes = ((desc + avail + 4095) & ~(size_t)4095) + ((used + 4095) & ~(size_t)4095);
    G.q.pages = bytes / 4096;
    uint8_t *mem = dma_alloc(G.q.pages, &G.q.phys);
    if (!mem)
        return false;
    G.q.num = num;
    G.q.index = 0;
    G.q.desc = (struct vring_desc *)mem;
    G.q.avail = (volatile uint16_t *)(mem + desc);
    size_t used_off = (desc + avail + 4095) & ~(size_t)4095;
    G.q.used = (volatile uint16_t *)(mem + used_off);
    for (uint16_t i = 0; i < num; i++)
        G.q.desc[i].next = (uint16_t)(i + 1);
    G.q.free_head = 0;
    G.q.num_free = num;
    G.q.last_used = 0;
    w64(C_QDESC, G.q.phys);
    w64(C_QDRIVER, G.q.phys + desc);
    w64(C_QDEVICE, G.q.phys + used_off);
    G.notify_off = c16(C_QNOTIFYOFF);
    w16(C_QENABLE, 1);
    return true;
}

/* A resource for output i, backed by guest memory in chunks. */
static bool setup_output(int i)
{
    struct vgpu_output *o = &G.out[i];
    uint32_t res = (uint32_t)i + 1;
    hdr(CMD_RESOURCE_CREATE_2D);
    struct create_2d *c = (struct create_2d *)G.cmd;
    c->resource_id = res;
    c->format = FORMAT_B8G8R8X8;
    c->width = (uint32_t)o->w;
    c->height = (uint32_t)o->h;
    if (!submit(sizeof *c, sizeof(struct ctrl_hdr), RESP_OK_NODATA))
        return false;
    size_t bytes = (size_t)o->w * (size_t)o->h * 4;
    size_t pages = (bytes + 4095) / 4096;
    int n = (int)((pages + BACKING_CHUNK_PAGES - 1) / BACKING_CHUNK_PAGES);
    if (n > MAX_BACKING_ENTRIES)
        return false;
    hdr(CMD_RESOURCE_ATTACH_BACKING);
    struct attach_backing *a = (struct attach_backing *)G.cmd;
    a->resource_id = res;
    a->nr_entries = (uint32_t)n;
    for (int k = 0; k < n; k++) {
        size_t cp = MIN((size_t)BACKING_CHUNK_PAGES, pages - (size_t)k * BACKING_CHUNK_PAGES);
        phys_addr_t ph;
        uint8_t *mem = dma_alloc(cp, &ph);
        if (!mem)
            return false;
        G.back[i].chunk[k] = mem;
        a->e[k].addr = ph;
        a->e[k].length = (uint32_t)(k == n - 1 ? bytes - (size_t)k * BACKING_CHUNK_PAGES * 4096 : cp * 4096);
    }
    G.back[i].nchunks = n;
    G.back[i].res = res;
    if (!submit(sizeof *a - sizeof a->e + (size_t)n * sizeof a->e[0], sizeof(struct ctrl_hdr), RESP_OK_NODATA))
        return false;
    hdr(CMD_SET_SCANOUT);
    struct set_scanout *s = (struct set_scanout *)G.cmd;
    s->r = (struct vrect){ 0, 0, (uint32_t)o->w, (uint32_t)o->h };
    s->scanout_id = (uint32_t)i;
    s->resource_id = res;
    return submit(sizeof *s, sizeof(struct ctrl_hdr), RESP_OK_NODATA);
}

static size_t info(char *t, size_t cap)
{
    size_t n = (size_t)k_snprintf(t, cap, "virtio-gpu ok=%d outputs=%d commands=%llu timeouts=%llu errors=%llu",
                                  G.ok && !G.failed ? 1 : 0, G.nout, (unsigned long long)G.commands,
                                  (unsigned long long)G.timeouts, (unsigned long long)G.errors);
    for (int i = 0; i < G.nout && n < cap; i++)
        n += (size_t)k_snprintf(t + n, cap - n, " out%d=%dx%d+%d+%d%s", i, G.out[i].w, G.out[i].h, G.out[i].x,
                                G.out[i].y, G.out[i].enabled ? "" : "(disabled)");
    if (n < cap)
        n += (size_t)k_snprintf(t + n, cap - n, "\n");
    return n;
}

bool virtio_gpu_init(void)
{
    const struct pci_dev *d = pci_find(0x1AF4, 0x1050);
    if (!d)
        return false;
    pci_enable_mmio(d);
    if (!find_caps(d)) {
        klog("virtio-gpu: modern capabilities missing (legacy-only device?)");
        return false;
    }
    w8(C_STATUS, 0);
    uint64_t dl = time_ms() + 100;
    while (c8(C_STATUS) != 0 && time_ms() < dl)
        cpu_pause();
    w8(C_STATUS, ST_ACK);
    w8(C_STATUS, ST_ACK | ST_DRIVER);
    w32(C_DFSELECT, 1);
    uint32_t hi = c32(C_DF);
    if (!(hi & 1)) { /* VIRTIO_F_VERSION_1 */
        w8(C_STATUS, ST_FAILED);
        klog("virtio-gpu: device does not offer VERSION_1");
        return false;
    }
    w32(C_GFSELECT, 0);
    w32(C_GF, 0); /* no VIRGL, no EDID */
    w32(C_GFSELECT, 1);
    w32(C_GF, 1);
    w8(C_STATUS, ST_ACK | ST_DRIVER | ST_FEATURES_OK);
    if (!(c8(C_STATUS) & ST_FEATURES_OK)) {
        klog("virtio-gpu: features refused");
        return false;
    }
    G.cmd = dma_alloc(1, &G.cmd_phys);
    G.resp = dma_alloc(1, &G.resp_phys);
    if (!G.cmd || !G.resp || !setup_queue()) {
        w8(C_STATUS, ST_FAILED);
        return false;
    }
    w8(C_STATUS, ST_ACK | ST_DRIVER | ST_FEATURES_OK | ST_DRIVER_OK);
    uint32_t nscan = *(volatile uint32_t *)(G.devcfg + 8);
    hdr(CMD_GET_DISPLAY_INFO);
    if (!submit(sizeof(struct ctrl_hdr), sizeof(struct display_info), RESP_OK_DISPLAY_INFO))
        return false;
    struct display_info *di = (struct display_info *)G.resp;
    int32_t x = 0;
    for (uint32_t i = 0; i < nscan && i < VGPU_MAX_OUTPUTS; i++) {
        struct vgpu_output *o = &G.out[G.nout];
        o->enabled = di->pmodes[i].enabled != 0;
        o->w = (int32_t)di->pmodes[i].r.width;
        o->h = (int32_t)di->pmodes[i].r.height;
        /* A head the host has not connected keeps the default size. */
        if (o->w < 640 || o->h < 480 || o->w > 4096 || o->h > 4096) {
            o->w = 1024;
            o->h = 768;
        }
        o->w &= ~7;
        o->x = x;
        o->y = 0;
        x += o->w;
        G.nout++;
    }
    G.bw = (uint32_t)x;
    G.bh = 0;
    for (int i = 0; i < G.nout; i++)
        G.bh = MAX(G.bh, (uint32_t)G.out[i].h);
    for (int i = 0; i < G.nout; i++)
        if (!setup_output(i)) {
            klog("virtio-gpu: output %d setup failed", i);
            G.nout = i;
            break;
        }
    if (!G.nout)
        return false;
    G.bw = (uint32_t)(G.out[G.nout - 1].x + G.out[G.nout - 1].w);
    G.ok = true;
    hwinfo_register(info);
    for (int i = 0; i < G.nout; i++) {
        klog("virtio-gpu: output %d %dx%d at %d,%d%s", i, G.out[i].w, G.out[i].h, G.out[i].x, G.out[i].y,
             G.out[i].enabled ? "" : " (host reports it disconnected)");
        TEST_EVENT("VGPU_OUTPUT index=%d w=%d h=%d x=%d y=%d enabled=%d", i, G.out[i].w, G.out[i].h, G.out[i].x,
                   G.out[i].y, G.out[i].enabled ? 1 : 0);
    }
    return true;
}

bool virtio_gpu_present_ok(void) { return G.ok && !G.failed; }
uint64_t virtio_gpu_commands(void) { return G.commands; }

int virtio_gpu_outputs(struct vgpu_output *out, int max)
{
    int n = MIN(max, G.nout);
    for (int i = 0; i < n; i++)
        out[i] = G.out[i];
    return n;
}

void virtio_gpu_bounds(uint32_t *w, uint32_t *h)
{
    *w = G.bw;
    *h = G.bh;
}

/* Pointer to pixel (x, y) of output i's backing. */
static uint32_t *back_px(int i, int32_t x, int32_t y)
{
    size_t off = ((size_t)y * (size_t)G.out[i].w + (size_t)x) * 4;
    size_t chunk = off / (BACKING_CHUNK_PAGES * 4096u);
    if ((int)chunk >= G.back[i].nchunks)
        return NULL;
    return (uint32_t *)(G.back[i].chunk[chunk] + off % (BACKING_CHUNK_PAGES * 4096u));
}

void virtio_gpu_present(struct shm_obj *buf, uint32_t stride, uint32_t bw, uint32_t bh, int32_t rx, int32_t ry,
                        int32_t rw, int32_t rh)
{
    if (!G.ok || G.failed || !buf)
        return;
    for (int i = 0; i < G.nout; i++) {
        struct vgpu_output *o = &G.out[i];
        int64_t x0 = MAX((int64_t)rx, (int64_t)o->x), y0 = MAX((int64_t)ry, (int64_t)o->y);
        int64_t x1 = MIN((int64_t)rx + rw, (int64_t)o->x + o->w), y1 = MIN((int64_t)ry + rh, (int64_t)o->y + o->h);
        x1 = MIN(x1, (int64_t)bw);
        y1 = MIN(y1, (int64_t)bh);
        if (x0 >= x1 || y0 >= y1)
            continue;
        for (int64_t y = y0; y < y1; y++) {
            /* Copy one row, page by page from the shared object and
             * chunk by chunk into the backing. */
            for (int64_t x = x0; x < x1;) {
                uint64_t soff = ((uint64_t)y * stride + (uint64_t)x) * 4;
                const uint32_t *src = shm_kptr(buf, soff);
                uint32_t *dst = back_px(i, (int32_t)(x - o->x), (int32_t)(y - o->y));
                if (!src || !dst)
                    break;
                uint64_t n = MIN((uint64_t)(x1 - x), (PAGE_SIZE - (soff & (PAGE_SIZE - 1))) / 4);
                size_t doff = ((size_t)(y - o->y) * (size_t)o->w + (size_t)(x - o->x)) * 4;
                n = MIN(n, (BACKING_CHUNK_PAGES * 4096u - doff % (BACKING_CHUNK_PAGES * 4096u)) / 4);
                memcpy(dst, src, (size_t)n * 4);
                x += (int64_t)n;
            }
        }
        struct vrect r = { (uint32_t)(x0 - o->x), (uint32_t)(y0 - o->y), (uint32_t)(x1 - x0), (uint32_t)(y1 - y0) };
        hdr(CMD_TRANSFER_TO_HOST_2D);
        struct transfer *t = (struct transfer *)G.cmd;
        t->r = r;
        t->offset = ((uint64_t)r.y * (uint64_t)o->w + r.x) * 4;
        t->resource_id = G.back[i].res;
        if (!submit(sizeof *t, sizeof(struct ctrl_hdr), RESP_OK_NODATA))
            return;
        hdr(CMD_RESOURCE_FLUSH);
        struct flush *f = (struct flush *)G.cmd;
        f->r = r;
        f->resource_id = G.back[i].res;
        if (!submit(sizeof *f, sizeof(struct ctrl_hdr), RESP_OK_NODATA))
            return;
    }
}
