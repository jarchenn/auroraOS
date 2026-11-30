/* Intel High Definition Audio, 0.8h.
 *
 * Controller: reset, CORB/RIRB command rings, one output stream with an
 * 8-entry buffer descriptor list over a 64 KiB ring (8 KiB segments, an
 * interrupt at the end of each). Codec: the first codec that answers;
 * its audio function group's widgets are walked (pins, mixers, selectors,
 * converters, connection lists) and a path from an output pin (line out,
 * then speaker, then headphone) back to a DAC is found by depth-first
 * search; every widget on it is powered, unmuted at 0 dB and connected.
 * Output is fixed at 48 kHz, 16-bit, stereo (D-0.8-7).
 *
 * /dev/audio (root only, one opener: the mixer service) takes PCM writes
 * into the ring ahead of the hardware position and blocks while the ring
 * is full. The interrupt handler tracks the position and zeroes segments
 * that have played, so an underrun plays silence, not stale audio.
 *
 * 1.6: capture. A path from an ADC back to an input pin (line in, then
 * microphone, then any input-capable pin) is set up like the output path;
 * the first input stream descriptor runs into its own 64 KiB ring.
 * /dev/audioin (root only, one opener) starts the stream on open and
 * returns captured PCM (48 kHz, 16-bit, stereo) from read; if the reader
 * falls more than a ring behind, the oldest data is dropped and counted
 * as an overrun (D-1.6-7). */
#include "drivers/hda.h"
#include "drivers/pci.h"
#include "drivers/virtio.h"
#include "drivers/hwinfo.h"
#include "drivers/hpet.h"
#include "core/devnode.h"
#include "core/file.h"
#include "core/process.h"
#include "core/sched.h"
#include "core/spinlock.h"
#include "core/time.h"
#include "core/log.h"
#include "abi/aurora_abi.h"
#include "arch/x86_64/io.h"
#include "core/devpm.h"
#include "lib.h"

#define GCAP 0x00
#define GCTL 0x08
#define STATESTS 0x0E
#define INTCTL 0x20
#define INTSTS 0x24
#define CORBLBASE 0x40
#define CORBUBASE 0x44
#define CORBWP 0x48
#define CORBRP 0x4A
#define CORBCTL 0x4C
#define CORBSIZE 0x4E
#define RIRBLBASE 0x50
#define RIRBUBASE 0x54
#define RIRBWP 0x58
#define RINTCNT 0x5A
#define RIRBCTL 0x5C
#define RIRBSTS 0x5D
#define RIRBSIZE 0x5E

#define SD_CTL 0x00
#define SD_STS 0x03
#define SD_LPIB 0x04
#define SD_CBL 0x08
#define SD_LVI 0x0C
#define SD_FMT 0x12
#define SD_BDPL 0x18
#define SD_BDPU 0x1C

#define RING (64 * 1024)
#define NSEG 8
#define SEG (RING / NSEG)
#define FMT_48K_16_2 0x0011
#define STREAM_TAG 1
#define IN_STREAM_TAG 2

static volatile uint8_t *regs;
static struct pci_irq irq;
static uint32_t *corb;
static volatile uint32_t *rirb;
static dma_addr_t corb_dma, rirb_dma;
static uint16_t corb_wp, rirb_rp;
static unsigned corb_entries = 256, rirb_entries = 256;
static int cad = -1;
static unsigned sd_off; /* first output stream descriptor */
static unsigned sd_index;
static uint8_t *ring;
static dma_addr_t ring_dma;
static uint64_t *bdl;
static dma_addr_t bdl_dma;
static bool running;
static char codec_name[48];
static uint8_t path[8];
static int path_len;

/* 1.6: capture */
static bool have_in;
static int in_adc = -1, in_pin = -1;
static unsigned in_sd_off;
static uint8_t *in_ring;
static dma_addr_t in_ring_dma;
static uint64_t *in_bdl;
static dma_addr_t in_bdl_dma;
static bool in_running;
static uint64_t in_abs, in_rpos, in_overruns, in_irqs;
static uint32_t in_last_lpib;
static struct file *in_owner;
static uint8_t in_path[8];
static int in_path_len;

static DEFINE_SPINLOCK(alock, "hda");
static uint64_t hw_abs, zero_upto, wpos;
static uint32_t last_lpib;
static uint64_t underruns, irq_count;
static int wq;
static struct file *owner;

static uint8_t r8(unsigned o) { return regs[o]; }
static uint16_t r16(unsigned o) { return *(volatile uint16_t *)(regs + o); }
static uint32_t r32(unsigned o) { return *(volatile uint32_t *)(regs + o); }
static void w8(unsigned o, uint8_t v) { regs[o] = v; }
static void w16(unsigned o, uint16_t v) { *(volatile uint16_t *)(regs + o) = v; }
static void w32(unsigned o, uint32_t v) { *(volatile uint32_t *)(regs + o) = v; }

static bool wait_bits(unsigned off, uint32_t mask, uint32_t want, unsigned width, uint32_t ms)
{
    uint64_t dl = time_ms() + ms;
    for (;;) {
        uint32_t v = width == 1 ? r8(off) : width == 2 ? r16(off) : r32(off);
        if ((v & mask) == want)
            return true;
        if (time_ms() > dl)
            return false;
        cpu_pause();
    }
}

/* ---- codec commands ----------------------------------------------------------- */

static bool cmd(uint32_t verb, uint32_t *resp)
{
    corb_wp = (uint16_t)((corb_wp + 1) % corb_entries);
    corb[corb_wp] = verb;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    w16(CORBWP, corb_wp);
    uint64_t dl = time_ms() + 200;
    while ((r16(RIRBWP) & 0xFF) == rirb_rp) {
        if (time_ms() > dl)
            return false;
        cpu_pause();
    }
    rirb_rp = (uint16_t)((rirb_rp + 1) % rirb_entries);
    uint32_t r = rirb[rirb_rp * 2];
    w8(RIRBSTS, 5);
    if (resp)
        *resp = r;
    return true;
}

static uint32_t verb12(int nid, uint32_t v, uint32_t payload)
{
    return (uint32_t)cad << 28 | (uint32_t)nid << 20 | v << 8 | (payload & 0xFF);
}
static uint32_t verb4(int nid, uint32_t v, uint32_t payload)
{
    return (uint32_t)cad << 28 | (uint32_t)nid << 20 | v << 16 | (payload & 0xFFFF);
}

static uint32_t param(int nid, uint32_t p)
{
    uint32_t r = 0;
    cmd(verb12(nid, 0xF00, p), &r);
    return r;
}

/* ---- widget graph ------------------------------------------------------------- */

#define MAX_NODES 64
static struct hda_widget { /* named: see D-1.1-12 */
    uint32_t caps, pincaps, config;
    uint8_t type;
    int nconn;
    uint8_t conn[16];
} w[MAX_NODES];
static int wfirst, wcount;

static void read_conns(int nid)
{
    uint32_t len = param(nid, 0x0E);
    bool lng = len & 0x80;
    int n = (int)(len & 0x7F);
    w[nid].nconn = 0;
    for (int i = 0; i < n && w[nid].nconn < 16; i += lng ? 2 : 4) {
        uint32_t r = 0;
        cmd(verb12(nid, 0xF02, (uint32_t)i), &r);
        for (int k = 0; k < (lng ? 2 : 4) && i + k < n && w[nid].nconn < 16; k++) {
            uint32_t e = lng ? (r >> (16 * k)) & 0xFFFF : (r >> (8 * k)) & 0xFF;
            w[nid].conn[w[nid].nconn++] = (uint8_t)(e & (lng ? 0x7FFF : 0x7F));
        }
    }
}

static bool dfs(int nid, int depth)
{
    if (nid < wfirst || nid >= wfirst + wcount || depth >= 8)
        return false;
    path[depth] = (uint8_t)nid;
    if (w[nid].type == 0) { /* audio output (DAC) */
        path_len = depth + 1;
        return true;
    }
    for (int i = 0; i < w[nid].nconn; i++)
        if (dfs(w[nid].conn[i], depth + 1))
            return true;
    return false;
}

/* 1.6: from an ADC back to an input-capable pin (pin capability bit 5). */
static bool dfs_in(int nid, int depth, int want_dev)
{
    if (nid < wfirst || nid >= wfirst + wcount || depth >= 8)
        return false;
    in_path[depth] = (uint8_t)nid;
    if (w[nid].type == 4) {
        uint32_t dev = (w[nid].config >> 20) & 0xF;
        if ((w[nid].pincaps & (1u << 5)) && (want_dev < 0 || (int)dev == want_dev)) {
            in_path_len = depth + 1;
            return true;
        }
        return false;
    }
    for (int i = 0; i < w[nid].nconn; i++)
        if (dfs_in(w[nid].conn[i], depth + 1, want_dev))
            return true;
    return false;
}

static void amp_unmute(int nid, bool out, int index)
{
    uint32_t caps = param(nid, out ? 0x12 : 0x0D);
    uint32_t gain = caps & 0x7F; /* the 0 dB step */
    uint32_t pl = (out ? 0x8000u : 0x4000u) | 0x3000u | ((uint32_t)index << 8) | gain;
    cmd(verb4(nid, 0x3, pl), NULL);
}

static bool setup_codec(void)
{
    uint32_t vendor = param(0, 0x00);
    uint32_t sub = param(0, 0x04);
    int fg = -1;
    for (int n = (int)((sub >> 16) & 0xFF), i = 0; i < (int)(sub & 0xFF); i++)
        if ((param(n + i, 0x05) & 0xFF) == 1)
            fg = n + i;
    if (fg < 0) {
        klog("hda: codec %d has no audio function group (vendor %x, nodes %x, rirbwp %x corbrp %x)", cad, vendor, sub, r16(RIRBWP), r16(CORBRP));
        return false;
    }
    cmd(verb12(fg, 0x705, 0), NULL); /* D0 */
    uint32_t ws = param(fg, 0x04);
    wfirst = (int)((ws >> 16) & 0xFF);
    wcount = (int)(ws & 0xFF);
    if (wfirst + wcount > MAX_NODES)
        wcount = MAX_NODES - wfirst;
    int npins = 0, ndacs = 0;
    for (int n = wfirst; n < wfirst + wcount; n++) {
        w[n].caps = param(n, 0x09);
        w[n].type = (uint8_t)((w[n].caps >> 20) & 0xF);
        if (w[n].caps & (1u << 8))
            read_conns(n);
        if (w[n].type == 4) {
            w[n].pincaps = param(n, 0x0C);
            cmd(verb12(n, 0xF1C, 0), &w[n].config);
            npins++;
        }
        if (w[n].type == 0)
            ndacs++;
    }
    /* Output pin: line out, speaker, headphone (in that order). */
    int pin = -1;
    static const int prefs[] = { 0, 1, 2 };
    for (size_t pi = 0; pi < ARRAY_LEN(prefs) && pin < 0; pi++)
        for (int n = wfirst; n < wfirst + wcount && pin < 0; n++) {
            if (w[n].type != 4 || !(w[n].pincaps & (1u << 4)))
                continue;
            uint32_t conn = w[n].config >> 30, dev = (w[n].config >> 20) & 0xF;
            if (conn == 1 || (int)dev != prefs[pi])
                continue;
            if (dfs(n, 0))
                pin = n;
        }
    if (pin < 0) {
        klog("hda: no output pin with a path to a DAC (%d pins, %d DACs)", npins, ndacs);
        return false;
    }
    int dac = path[path_len - 1];
    uint32_t pcm = param(dac, 0x0A);
    if (!(pcm & (1u << 6)) || !(pcm & (1u << 17))) /* 48 kHz, 16-bit */
        klog("hda: note: DAC %d does not list 48 kHz/16-bit (PCM caps %x); trying anyway", dac, pcm);
    for (int i = 0; i < path_len; i++) {
        int n = path[i];
        cmd(verb12(n, 0x705, 0), NULL);
        if (i + 1 < path_len) {
            int next = path[i + 1], idx = 0;
            for (int k = 0; k < w[n].nconn; k++)
                if (w[n].conn[k] == next)
                    idx = k;
            if (w[n].type == 3 || (w[n].type == 4 && w[n].nconn > 1))
                cmd(verb12(n, 0x701, (uint32_t)idx), NULL); /* selector / pin connection select */
            if (w[n].caps & (1u << 1))                   /* input amp */
                amp_unmute(n, false, idx);
        }
        if (w[n].caps & (1u << 2)) /* output amp */
            amp_unmute(n, true, 0);
    }
    uint32_t pinctl = 0x40 | (((w[pin].config >> 20) & 0xF) == 2 ? 0x80 : 0);
    cmd(verb12(pin, 0x707, pinctl), NULL);
    if (w[pin].pincaps & (1u << 16))
        cmd(verb12(pin, 0x70C, 2), NULL); /* EAPD */
    cmd(verb4(dac, 0x2, FMT_48K_16_2), NULL);
    cmd(verb12(dac, 0x706, STREAM_TAG << 4), NULL);
    k_snprintf(codec_name, sizeof codec_name, "%04x:%04x", vendor >> 16, vendor & 0xFFFF);
    char ps[40];
    int o = 0;
    for (int i = 0; i < path_len; i++)
        o += k_snprintf(ps + o, sizeof ps - (size_t)o, i ? "->%d" : "%d", path[i]);
    klog("hda: codec %d (%s): %d widgets, %d pins, %d DACs; output path pin %s (type %s)", cad, codec_name, wcount,
         npins, ndacs, ps, (const char *[]){ "line out", "speaker", "headphone" }[((w[pin].config >> 20) & 0xF) % 3]);
    TEST_EVENT("HDA codec=%s widgets=%d pins=%d dacs=%d path=%s", codec_name, wcount, npins, ndacs, ps);
    /* 1.6: input path: line in (device 8), microphone (10), any input pin. */
    static const int in_prefs[] = { 8, 10, -1 };
    for (size_t pi = 0; pi < ARRAY_LEN(in_prefs) && in_adc < 0; pi++)
        for (int n = wfirst; n < wfirst + wcount && in_adc < 0; n++)
            if (w[n].type == 1 && dfs_in(n, 0, in_prefs[pi])) {
                in_adc = n;
                in_pin = in_path[in_path_len - 1];
            }
    if (in_adc >= 0) {
        for (int i = 0; i < in_path_len; i++) {
            int n = in_path[i];
            cmd(verb12(n, 0x705, 0), NULL);
            if (i + 1 < in_path_len) {
                int next = in_path[i + 1], idx = 0;
                for (int k = 0; k < w[n].nconn; k++)
                    if (w[n].conn[k] == next)
                        idx = k;
                if (w[n].type == 3 || (w[n].type == 1 && w[n].nconn > 1))
                    cmd(verb12(n, 0x701, (uint32_t)idx), NULL);
                if (w[n].caps & (1u << 1))
                    amp_unmute(n, false, idx);
            }
            if ((w[n].caps & (1u << 2)) && w[n].type != 1)
                amp_unmute(n, true, 0);
        }
        cmd(verb12(in_pin, 0x707, 0x20), NULL); /* input enable */
        cmd(verb4(in_adc, 0x2, FMT_48K_16_2), NULL);
        cmd(verb12(in_adc, 0x706, IN_STREAM_TAG << 4), NULL);
        int ip = 0;
        char ips[40];
        for (int i = 0; i < in_path_len; i++)
            ip += k_snprintf(ips + ip, sizeof ips - (size_t)ip, i ? "->%d" : "%d", in_path[i]);
        klog("hda: input path adc %s (pin %d)", ips, in_pin);
        TEST_EVENT("HDA_IN path=%s pin=%d", ips, in_pin);
    } else {
        klog("hda: no input path (capture unavailable)");
    }
    return true;
}

/* ---- stream --------------------------------------------------------------------- */

/* Bytes per second of the one stream format (48 kHz, 16-bit, stereo). */
#define BYTES_PER_S 192000ull

static uint64_t last_pos_ns;

static void update_position(void) /* alock held */
{
    if (!running)
        return;
    uint32_t lpib = r32(sd_off + SD_LPIB) % RING;
    uint64_t adv = (lpib + RING - last_lpib) % RING;
    /* LPIB only says where the DMA engine is inside the ring. If this CPU
     * did not look for longer than one lap (341 ms; seen when the VM was
     * starved by a loaded host), whole laps vanished from hw_abs: the
     * driver then believed it still had lead, wrote behind the DMA engine
     * and lost data without counting an underrun (hardware suite,
     * merge 0.8+0.9). The elapsed time says how many laps were missed. */
    uint64_t now = time_ns_fine();
    if (last_pos_ns && now > last_pos_ns) {
        uint64_t expect = (now - last_pos_ns) / 1000ull * BYTES_PER_S / 1000000ull;
        if (expect > adv + RING / 2)
            adv += (expect - adv + RING / 2) / RING * RING;
    }
    last_pos_ns = now;
    hw_abs += adv;
    last_lpib = lpib;
    uint64_t played_seg = hw_abs / SEG * SEG;
    /* Silence segments that have played (never more than a ring). */
    if (played_seg > zero_upto + RING)
        zero_upto = played_seg - RING;
    while (zero_upto + SEG <= played_seg) {
        memset(ring + zero_upto % RING, 0, SEG);
        zero_upto += SEG;
    }
}

/* 1.6: capture position (alock held). */
static void update_in_position(void)
{
    if (!in_running)
        return;
    uint32_t lpib = r32(in_sd_off + SD_LPIB) % RING;
    in_abs += (lpib + RING - in_last_lpib) % RING;
    in_last_lpib = lpib;
    if (in_abs - in_rpos > RING - SEG) { /* the reader fell a ring behind */
        in_overruns++;
        in_rpos = in_abs - (RING - SEG);
    }
}

static void on_irq(void *ctx, int index)
{
    UNUSED(ctx);
    UNUSED(index);
    uint32_t is = r32(INTSTS);
    if (!is)
        return;
    if (have_in) {
        uint8_t ist = r8(in_sd_off + SD_STS);
        if (ist & 0x1C) {
            w8(in_sd_off + SD_STS, ist & 0x1C);
            in_irqs++;
        }
    }
    uint8_t st = r8(sd_off + SD_STS);
    w8(sd_off + SD_STS, st & 0x1C); /* W1C */
    if (r8(RIRBSTS) & 5)
        w8(RIRBSTS, 5);
    irq_count++;
    uint64_t f = spin_lock_irqsave(&alock);
    update_position();
    update_in_position();
    spin_unlock_irqrestore(&alock, f);
    sched_wake_all(&wq);
}

static void stream_start(void)
{
    memset(ring, 0, RING);
    w8(sd_off + SD_CTL, 0);
    wait_bits(sd_off + SD_CTL, 2, 0, 1, 100);
    w8(sd_off + SD_CTL, 1); /* SRST */
    wait_bits(sd_off + SD_CTL, 1, 1, 1, 100);
    w8(sd_off + SD_CTL, 0);
    wait_bits(sd_off + SD_CTL, 1, 0, 1, 100);
    for (int i = 0; i < NSEG; i++) {
        bdl[i * 2] = ring_dma + (uint64_t)i * SEG;
        bdl[i * 2 + 1] = (uint64_t)SEG | (1ull << 32); /* length, IOC */
    }
    w32(sd_off + SD_CBL, RING);
    w16(sd_off + SD_LVI, NSEG - 1);
    w16(sd_off + SD_FMT, FMT_48K_16_2);
    w32(sd_off + SD_BDPL, (uint32_t)bdl_dma);
    w32(sd_off + SD_BDPU, (uint32_t)(bdl_dma >> 32));
    w8(sd_off + SD_CTL + 2, STREAM_TAG << 4);
    w8(sd_off + SD_STS, 0x1C);
    w32(INTCTL, r32(INTCTL) | (1u << 31) | (1u << sd_index));
    hw_abs = 0;
    zero_upto = 0;
    last_lpib = 0;
    last_pos_ns = time_ns_fine(); /* the DMA engine starts below */
    wpos = SEG; /* one segment of lead over the DMA engine */
    running = true;
    w8(sd_off + SD_CTL, 0x04 | 0x02); /* IOCE, RUN */
}

static void stream_stop(void)
{
    w8(sd_off + SD_CTL, 0);
    running = false;
}

/* ---- /dev/audio ----------------------------------------------------------------- */

static int a_open(void *ctx, struct file *f)
{
    UNUSED(ctx);
    if (owner)
        return AE_BUSY;
    owner = f;
    return 0;
}

static void drain(uint64_t timeout_ms)
{
    uint64_t dl = time_ms() + timeout_ms;
    for (;;) {
        uint64_t fl = spin_lock_irqsave(&alock);
        update_position();
        bool done = !running || hw_abs >= wpos;
        spin_unlock_irqrestore(&alock, fl);
        if (done || time_ms() > dl)
            return;
        uint64_t f = irq_save();
        sched_wait_on(&wq, 20);
        irq_restore(f);
    }
}

static void a_close(void *ctx, struct file *f)
{
    UNUSED(ctx);
    if (owner != f)
        return;
    drain(2000);
    stream_stop();
    owner = NULL;
}

static long a_write(void *ctx, struct file *f, uint64_t pos, const void *buf, size_t len)
{
    UNUSED(ctx);
    UNUSED(pos);
    len &= ~(size_t)3; /* whole frames */
    if (!len)
        return 0;
    const uint8_t *src = buf;
    size_t done = 0;
    while (done < len) {
        if (!running)
            stream_start(); /* first write, or the first one after a resume */
        uint64_t fl = spin_lock_irqsave(&alock);
        update_position();
        if (wpos < hw_abs + 256) { /* fell behind the hardware: underrun */
            underruns++;
            wpos = (hw_abs / SEG + 1) * SEG;
        }
        uint64_t queued = wpos - hw_abs;
        uint64_t space = queued + SEG < RING ? RING - SEG - queued : 0;
        size_t n = (size_t)MIN((uint64_t)(len - done), space);
        if (n) {
            size_t at = (size_t)(wpos % RING);
            size_t first = MIN(n, (size_t)RING - at);
            memcpy(ring + at, src + done, first);
            memcpy(ring, src + done + first, n - first);
            wpos += n;
            done += n;
        }
        spin_unlock_irqrestore(&alock, fl);
        if (n)
            continue;
        if (file_nonblock(f))
            break;
        if (task_interrupted(sched_current()))
            return done ? (long)done : AE_INTR;
        uint64_t s = irq_save();
        sched_wait_on(&wq, 20);
        irq_restore(s);
    }
    return done ? (long)done : AE_AGAIN;
}

static long a_ioctl(void *ctx, struct file *f, struct process *p, uint64_t req, uint64_t arg)
{
    UNUSED(ctx);
    UNUSED(f);
    if (req == AURORA_AUDIO_DRAIN) {
        drain(10000);
        return 0;
    }
    if (req != AURORA_AUDIO_GETINFO)
        return AE_NOTTY;
    struct aurora_audioinfo ai;
    memset(&ai, 0, sizeof ai);
    ai.rate = 48000;
    ai.channels = 2;
    ai.bits = 16;
    ai.buffer_bytes = RING;
    uint64_t fl = spin_lock_irqsave(&alock);
    update_position();
    ai.written = running && wpos > SEG ? wpos - SEG : 0;
    ai.played = running && hw_abs > SEG ? MIN(hw_abs - SEG, ai.written) : 0;
    spin_unlock_irqrestore(&alock, fl);
    ai.underruns = underruns;
    ai.interrupts = irq_count;
    str_copy(ai.codec, codec_name, sizeof ai.codec);
    return copy_to_user(p, arg, &ai, sizeof ai);
}

static int a_poll(void *ctx, struct file *f, int events)
{
    UNUSED(ctx);
    UNUSED(f);
    uint64_t fl = spin_lock_irqsave(&alock);
    update_position();
    bool room = !running || wpos - hw_abs + SEG + 4096 < RING;
    spin_unlock_irqrestore(&alock, fl);
    return (room ? AURORA_POLLOUT : 0) & events;
}

static const struct dev8_ops audio_ops = { .open = a_open, .close = a_close, .write = a_write, .ioctl = a_ioctl,
                                           .poll = a_poll };

/* ---- 1.6: /dev/audioin ------------------------------------------------------------- */

static void in_start(void)
{
    w8(in_sd_off + SD_CTL, 0);
    wait_bits(in_sd_off + SD_CTL, 2, 0, 1, 100);
    w8(in_sd_off + SD_CTL, 1);
    wait_bits(in_sd_off + SD_CTL, 1, 1, 1, 100);
    w8(in_sd_off + SD_CTL, 0);
    wait_bits(in_sd_off + SD_CTL, 1, 0, 1, 100);
    memset(in_ring, 0, RING);
    for (int i = 0; i < NSEG; i++) {
        in_bdl[i * 2] = in_ring_dma + (uint64_t)i * SEG;
        in_bdl[i * 2 + 1] = (uint64_t)SEG | (1ull << 32);
    }
    w32(in_sd_off + SD_CBL, RING);
    w16(in_sd_off + SD_LVI, NSEG - 1);
    w16(in_sd_off + SD_FMT, FMT_48K_16_2);
    w32(in_sd_off + SD_BDPL, (uint32_t)in_bdl_dma);
    w32(in_sd_off + SD_BDPU, (uint32_t)(in_bdl_dma >> 32));
    w8(in_sd_off + SD_CTL + 2, IN_STREAM_TAG << 4);
    w8(in_sd_off + SD_STS, 0x1C);
    w32(INTCTL, r32(INTCTL) | (1u << 31) | 1u); /* input stream descriptor 0 */
    uint64_t f = spin_lock_irqsave(&alock);
    in_abs = in_rpos = 0;
    in_last_lpib = 0;
    in_running = true;
    spin_unlock_irqrestore(&alock, f);
    w8(in_sd_off + SD_CTL, 0x04 | 0x02);
}

static int ai_open(void *ctx, struct file *f)
{
    UNUSED(ctx);
    if (in_owner)
        return AE_BUSY;
    in_owner = f;
    in_overruns = 0;
    in_start();
    return 0;
}

static void ai_close(void *ctx, struct file *f)
{
    UNUSED(ctx);
    if (in_owner != f)
        return;
    w8(in_sd_off + SD_CTL, 0);
    in_running = false;
    in_owner = NULL;
}

static long ai_read(void *ctx, struct file *f, uint64_t pos, void *buf, size_t len)
{
    UNUSED(ctx);
    UNUSED(pos);
    len &= ~(size_t)3;
    if (!len)
        return 0;
    for (;;) {
        uint64_t fl = spin_lock_irqsave(&alock);
        update_in_position();
        size_t n = (size_t)MIN((uint64_t)len, in_abs - in_rpos);
        if (n) {
            size_t at = (size_t)(in_rpos % RING);
            size_t first = MIN(n, (size_t)RING - at);
            memcpy(buf, in_ring + at, first);
            memcpy((uint8_t *)buf + first, in_ring, n - first);
            in_rpos += n;
        }
        spin_unlock_irqrestore(&alock, fl);
        if (n)
            return (long)n;
        if (f->flags & AURORA_O_NONBLOCK)
            return AE_AGAIN;
        if (task_interrupted(sched_current()))
            return AE_INTR;
        uint64_t s = irq_save();
        sched_wait_on(&wq, 20);
        irq_restore(s);
    }
}

static long ai_ioctl(void *ctx, struct file *f, struct process *p, uint64_t req, uint64_t arg)
{
    UNUSED(ctx);
    UNUSED(f);
    if (req != AURORA_AUDIO_GETINFO)
        return AE_NOTTY;
    struct aurora_audioinfo ai;
    memset(&ai, 0, sizeof ai);
    ai.rate = 48000;
    ai.channels = 2;
    ai.bits = 16;
    ai.buffer_bytes = RING;
    uint64_t fl = spin_lock_irqsave(&alock);
    update_in_position();
    ai.written = in_abs;   /* captured by the hardware */
    ai.played = in_rpos;   /* read by the owner */
    spin_unlock_irqrestore(&alock, fl);
    ai.underruns = in_overruns;
    ai.interrupts = in_irqs;
    str_copy(ai.codec, codec_name, sizeof ai.codec);
    return copy_to_user(p, arg, &ai, sizeof ai);
}

static int ai_poll(void *ctx, struct file *f, int events)
{
    UNUSED(ctx);
    UNUSED(f);
    uint64_t fl = spin_lock_irqsave(&alock);
    update_in_position();
    bool data = in_abs > in_rpos;
    spin_unlock_irqrestore(&alock, fl);
    return (data ? AURORA_POLLIN : 0) & events;
}

static const struct dev8_ops audioin_ops = { .open = ai_open, .close = ai_close, .read = ai_read,
                                             .ioctl = ai_ioctl, .poll = ai_poll };

static size_t info(char *t, size_t cap)
{
    return (size_t)k_snprintf(t, cap, "hda codec=%s irq=%s irqs=%llu running=%d written=%llu played=%llu underruns=%llu "
                              "capture=%d captured=%llu read=%llu overruns=%llu\n",
                              codec_name, pci_irq_mode_name(irq.mode), (unsigned long long)irq_count, running ? 1 : 0,
                              (unsigned long long)wpos, (unsigned long long)hw_abs, (unsigned long long)underruns,
                              have_in ? 1 : 0, (unsigned long long)in_abs, (unsigned long long)in_rpos,
                              (unsigned long long)in_overruns);
}

/* Controller reset and CORB/RIRB with the memory allocated at boot. */
static bool controller_up(void)
{
    w32(GCTL, r32(GCTL) & ~1u);
    if (!wait_bits(GCTL, 1, 0, 4, 100))
        klog("hda: reset did not assert");
    time_sleep_ms(1);
    w32(GCTL, r32(GCTL) | 1u);
    if (!wait_bits(GCTL, 1, 1, 4, 100)) {
        klog("hda: controller did not leave reset");
        return false;
    }
    time_sleep_ms(2); /* codecs need 521 us to request a state change */
    return true;
}

static void corb_rirb_up(void)
{
    w8(CORBCTL, 0);
    w8(RIRBCTL, 0);
    wait_bits(CORBCTL, 2, 0, 1, 50);
    wait_bits(RIRBCTL, 2, 0, 1, 50);
    uint8_t cs = r8(CORBSIZE), rs = r8(RIRBSIZE);
    corb_entries = (cs & 0x40) ? 256 : (cs & 0x20) ? 16 : 2;
    rirb_entries = (rs & 0x40) ? 256 : (rs & 0x20) ? 16 : 2;
    w8(CORBSIZE, (uint8_t)((cs & ~3u) | (corb_entries == 256 ? 2 : corb_entries == 16 ? 1 : 0)));
    w8(RIRBSIZE, (uint8_t)((rs & ~3u) | (rirb_entries == 256 ? 2 : rirb_entries == 16 ? 1 : 0)));
    w32(CORBLBASE, (uint32_t)corb_dma);
    w32(CORBUBASE, (uint32_t)(corb_dma >> 32));
    w32(RIRBLBASE, (uint32_t)rirb_dma);
    w32(RIRBUBASE, (uint32_t)(rirb_dma >> 32));
    w16(CORBRP, 0x8000);
    wait_bits(CORBRP, 0x8000, 0x8000, 2, 20);
    w16(CORBRP, 0);
    wait_bits(CORBRP, 0x8000, 0, 2, 20);
    w16(CORBWP, 0);
    w16(RIRBWP, 0x8000);
    w16(RINTCNT, 1);
    corb_wp = 0;
    rirb_rp = 0;
    w8(CORBCTL, 2);
    w8(RIRBCTL, 3); /* DMA on; "interrupt" on so the response count resets (RIRBSTS) */
}

/* 1.4 S3: the stream stops (what was buffered and not yet played, up to
 * the 64 KiB ring, is dropped); on resume the controller, the codec path
 * and the interrupt are set up again, and the next write restarts the
 * stream. */
static bool suspended_stream;

static int hda_suspend(void)
{
    uint64_t f = spin_lock_irqsave(&alock);
    suspended_stream = running;
    if (running)
        stream_stop();
    spin_unlock_irqrestore(&alock, f);
    w32(INTCTL, 0);
    w8(CORBCTL, 0);
    w8(RIRBCTL, 0);
    return 0;
}

static int hda_resume(void)
{
    if (!controller_up())
        return AE_IO;
    corb_rirb_up();
    if (!setup_codec())
        return AE_IO;
    if (suspended_stream)
        klog("hda: playback was running at suspend; it restarts with the next write");
    return 0;
}

bool hda_init(void)
{
    const struct pci_dev *d = pci_find_class(0x04, 0x03, 0xFF, 0);
    if (!d)
        return false;
    pci_enable_mmio(d);
    uint64_t size;
    regs = pci_map_bar(d, 0, &size);
    if (!regs || size < 0x100)
        return false;
    /* Controller reset. */
    if (!controller_up())
        return false;
    uint16_t gcap = r16(GCAP);
    unsigned iss = (gcap >> 8) & 0xF, oss = (gcap >> 12) & 0xF;
    if (!oss) {
        klog("hda: no output streams");
        return false;
    }
    sd_index = iss;
    sd_off = 0x80 + 0x20 * iss;
    uint16_t codecs = r16(STATESTS);
    for (int i = 0; i < 15 && cad < 0; i++)
        if (codecs & (1u << i))
            cad = i;
    if (cad < 0) {
        klog("hda: no codec answered");
        return false;
    }
    /* CORB/RIRB */
    corb = dma_alloc(d, 1, &corb_dma);
    rirb = dma_alloc(d, 1, &rirb_dma);
    ring = dma_alloc(d, RING / 4096, &ring_dma);
    bdl = dma_alloc(d, 1, &bdl_dma);
    if (!corb || !rirb || !ring || !bdl)
        return false;
    corb_rirb_up();
    if (!setup_codec())
        return false;
    pci_irq_setup(d, 1, on_irq, NULL, &irq);

    dev8_register("/dev/audio", &audio_ops, NULL, DEV8_ROOT_ONLY | DEV8_STREAM);
    if (in_adc >= 0 && iss > 0) { /* 1.6 */
        in_sd_off = 0x80; /* input stream descriptor 0 */
        in_ring = dma_alloc(d, RING / 4096, &in_ring_dma);
        in_bdl = dma_alloc(d, 1, &in_bdl_dma);
        if (in_ring && in_bdl) {
            have_in = true;
            dev8_register("/dev/audioin", &audioin_ops, NULL, DEV8_ROOT_ONLY | DEV8_STREAM);
        }
    }
    static const struct devpm_ops pm = { "hda", 50, hda_suspend, hda_resume };
    devpm_register(&pm);
    hwinfo_register(info);
    klog("hda: %04x:%04x, %u output stream(s), stream descriptor %u, irq %s; /dev/audio is 48 kHz 16-bit stereo",
         d->vendor, d->device, oss, sd_index, pci_irq_mode_name(irq.mode));
    return true;
}
