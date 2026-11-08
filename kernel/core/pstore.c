/* Persistent log in reserved RAM (0.8b, D-0.8-2).
 *
 * 64 KiB at a fixed physical address keep the kernel log of the current
 * boot (a 32 KiB ring) and, after a panic, the panic report. RAM keeps its
 * contents across a warm reset (QEMU `system_reset`, a reset button, the
 * 8042 reboot), so the next boot finds the record, logs it and offers it
 * as /dev/pstore. The header is checked by magic and CRC; the panic text
 * by its own CRC, so a cold boot (random RAM) is never mistaken for a
 * record.
 *
 * The same ring also feeds UDP log streaming (net/netlog.c). Without a
 * usable region the ring lives in .bss and nothing survives a reboot. */
#include "core/pstore.h"
#include "core/boot.h"
#include "core/log.h"
#include "core/panic.h"
#include "memory/physical.h"
#include "memory/heap.h"
#include "arch/x86_64/io.h"
#include "lib.h"

#define PSTORE_MAGIC 0x5453505255524F41ull /* "AORURPST" */
#define PSTORE_BYTES (64 * 1024)
#define RING_OFF 4096
#define RING_BYTES (32 * 1024)
#define PANIC_OFF (RING_OFF + RING_BYTES)
#define PANIC_BYTES (PSTORE_BYTES - PANIC_OFF)

struct pstore_hdr {
    uint64_t magic;
    uint32_t version;
    uint32_t hdr_crc;     /* over the fields below */
    uint64_t boot_seq;
    uint32_t panic_len;   /* 0 = this boot has not panicked */
    uint32_t panic_crc;
    uint64_t panic_ms;
};

/* Candidates (physical): the first that lies in usable RAM is used. The
 * same address is chosen on every boot of the same machine. */
static const phys_addr_t candidates[] = { 0x3000000, 0x2800000, 0x5000000 };

static uint8_t bss_ring[RING_BYTES];
static uint8_t *ring = bss_ring;
static volatile uint64_t ring_head; /* free-running byte count */
static struct pstore_hdr *hdr;      /* NULL without a reserved region */
static uint8_t *panic_area;
static phys_addr_t region;

/* Previous boot, copied to the heap. */
static char *prev_text;
static size_t prev_len;
static uint64_t prev_seq;
static bool prev_panicked;

static const char *strstr_k(const char *h, const char *n)
{
    size_t nl = strlen(n);
    for (; *h; h++)
        if (!strncmp(h, n, nl))
            return h;
    return NULL;
}

static uint32_t hdr_crc(const struct pstore_hdr *h)
{
    return crc32(&h->boot_seq, sizeof *h - __builtin_offsetof(struct pstore_hdr, boot_seq));
}

static bool usable(phys_addr_t pa, size_t bytes)
{
    for (size_t i = 0; i < g_boot.memmap_count; i++) {
        const struct boot_mem_region *r = &g_boot.memmap[i];
        if (r->type == BOOT_MEM_USABLE && pa >= r->base && pa + bytes <= r->base + r->length)
            return true;
    }
    return false;
}

void pstore_log(const char *s, size_t n)
{
    /* Called with the log lock held. */
    uint64_t h = ring_head;
    for (size_t i = 0; i < n; i++)
        ring[(h + i) % RING_BYTES] = (uint8_t)s[i];
    __atomic_store_n(&ring_head, h + n, __ATOMIC_RELEASE);
    if (hdr)
        memcpy((uint8_t *)hdr + 64, (const void *)&ring_head, 8);
}

uint64_t pstore_ring_head(void) { return __atomic_load_n(&ring_head, __ATOMIC_ACQUIRE); }

size_t pstore_ring_read(uint64_t from, char *buf, size_t cap, uint64_t *dropped)
{
    uint64_t h = pstore_ring_head();
    *dropped = 0;
    if (h - from > RING_BYTES) {
        *dropped = h - from - RING_BYTES;
        from = h - RING_BYTES;
    }
    size_t n = (size_t)MIN((uint64_t)cap, h - from);
    for (size_t i = 0; i < n; i++)
        buf[i] = (char)ring[(from + i) % RING_BYTES];
    return n;
}

static void append(char **buf, size_t *len, size_t *cap, const void *src, size_t n)
{
    if (*len + n + 1 > *cap)
        return;
    memcpy(*buf + *len, src, n);
    *len += n;
    (*buf)[*len] = 0;
}

void pstore_init(void)
{
    for (size_t c = 0; c < ARRAY_LEN(candidates) && !hdr; c++) {
        phys_addr_t pa = candidates[c];
        if (!usable(pa, PSTORE_BYTES) || !pmm_claim_range(pa, PSTORE_BYTES / PAGE_SIZE))
            continue;
        region = pa;
        hdr = phys_to_virt(pa);
    }
    if (!hdr) {
        klog("pstore: no reserved region available; the log will not survive a reboot");
        return;
    }
    uint8_t *base = (uint8_t *)hdr;
    panic_area = base + PANIC_OFF;
    bool valid = hdr->magic == PSTORE_MAGIC && hdr->version == 1 && hdr->hdr_crc == hdr_crc(hdr);
    if (valid) {
        prev_seq = hdr->boot_seq;
        size_t cap = RING_BYTES + PANIC_BYTES + 256, len = 0;
        char *t = kmalloc(cap);
        if (t) {
            t[0] = 0;
            char line[96];
            uint32_t pl = hdr->panic_len;
            prev_panicked = pl && pl <= PANIC_BYTES && crc32(panic_area, pl) == hdr->panic_crc;
            int n = k_snprintf(line, sizeof line, "previous boot #%llu: %s\n", (unsigned long long)prev_seq,
                               prev_panicked ? "ended in a panic" : "no panic recorded");
            append(&t, &len, &cap, line, (size_t)n);
            if (prev_panicked) {
                append(&t, &len, &cap, "--- panic report ---\n", 21);
                append(&t, &len, &cap, panic_area, pl);
            }
            /* The ring of the previous boot: oldest byte first. */
            append(&t, &len, &cap, "--- last kernel log ---\n", 24);
            uint64_t rh;
            memcpy(&rh, base + 64, 8); /* ring head mirror */
            uint64_t from = rh > RING_BYTES ? rh - RING_BYTES : 0;
            for (uint64_t i = from; i < rh && len + 2 < cap; i++) {
                char ch = (char)base[RING_OFF + i % RING_BYTES];
                t[len++] = ch;
            }
            t[len] = 0;
            prev_text = t;
            prev_len = len;
        }
    }
    /* Start this boot's record. Lines logged so far (in the .bss ring) are
     * carried over. */
    uint64_t f = irq_save();
    uint64_t h = ring_head;
    uint8_t *newring = base + RING_OFF;
    for (uint64_t i = (h > RING_BYTES ? h - RING_BYTES : 0); i < h; i++)
        newring[i % RING_BYTES] = bss_ring[i % RING_BYTES];
    ring = newring;
    memcpy(base + 64, &h, 8);
    hdr->magic = PSTORE_MAGIC;
    hdr->version = 1;
    hdr->boot_seq = valid ? prev_seq + 1 : 1;
    hdr->panic_len = 0;
    hdr->panic_crc = 0;
    hdr->panic_ms = 0;
    hdr->hdr_crc = hdr_crc(hdr);
    irq_restore(f);
    /* 0.9a: addresses go to the serial port only, never to the console,
     * the pstore ring or the UDP log. */
    klog_serial("pstore: 64 KiB at phys %llx, boot #%llu%s", (unsigned long long)region,
         (unsigned long long)hdr->boot_seq, valid ? "" : " (no earlier record)");
    if (prev_text && prev_panicked) {
        klog("pstore: previous boot #%llu ended in a panic; report follows (also in /dev/pstore)",
             (unsigned long long)prev_seq);
        /* Echo the panic report line by line, to the serial port only: it
         * holds kernel addresses (RIP, registers, CR3, backtrace), and klog
         * would put them on the console, into this boot's pstore ring and
         * out over netlog. The full report stays readable as root through
         * /dev/pstore (root-only node). */
        const char *p = strstr_k(prev_text, "--- panic report ---\n");
        const char *end = strstr_k(prev_text, "--- last kernel log ---\n");
        if (p && end) {
            p += 21;
            char line[200];
            while (p < end) {
                size_t n = 0;
                while (p + n < end && p[n] != '\n' && n < sizeof line - 1)
                    n++;
                memcpy(line, p, n);
                line[n] = 0;
                if (n)
                    klog_serial("pstore| %s", line);
                p += n + (p + n < end && p[n] == '\n');
            }
        }
        TEST_EVENT("PSTORE prev_seq=%llu panic=1", (unsigned long long)prev_seq);
    } else if (valid) {
        TEST_EVENT("PSTORE prev_seq=%llu panic=0", (unsigned long long)prev_seq);
    }
}


/* ---- panic path: no locks, no heap ---------------------------------------- */

static uint32_t panic_used;

void pstore_panic_begin(void)
{
    panic_used = 0;
}

void pstore_panic_append(const char *s)
{
    if (!panic_area)
        return;
    for (; *s && panic_used < PANIC_BYTES; s++)
        panic_area[panic_used++] = (uint8_t)*s;
    hdr->panic_len = panic_used;
    hdr->panic_crc = crc32(panic_area, panic_used);
    hdr->hdr_crc = hdr_crc(hdr);
}

/* ---- /dev/pstore ------------------------------------------------------------ */

size_t pstore_prev_read(uint64_t off, void *buf, size_t len)
{
    if (!prev_text) {
        static const char none[] = "no record from a previous boot\n";
        if (off >= sizeof none - 1)
            return 0;
        size_t n = MIN(len, sizeof none - 1 - (size_t)off);
        memcpy(buf, none + off, n);
        return n;
    }
    if (off >= prev_len)
        return 0;
    size_t n = MIN(len, prev_len - (size_t)off);
    memcpy(buf, prev_text + off, n);
    return n;
}

bool pstore_present(void) { return hdr != NULL; }
uint64_t pstore_boot_seq(void) { return hdr ? hdr->boot_seq : 0; }
