/* 1.8 GDB remote serial protocol stub on COM2 (see core/gdbstub.h).
 *
 * Supported: ?, g/G, p/P, m/M, c, s (with Hc/Hg thread selection), Z0/z0
 * (software breakpoints), qSupported, qXfer:features:read (target.xml),
 * qfThreadInfo/qsThreadInfo, qC, qThreadExtraInfo, T, D, k. Everything
 * else gets the empty reply, which GDB and LLDB treat as "unsupported".
 *
 * Stop protocol: the CPU that traps (the owner) sets stop_all and sends an
 * NMI to the others; each parks in gdbstub_nmi() after publishing its
 * frame, until its release generation changes. `c` releases everyone.
 * `s` on the owner keeps the others parked and returns with TF set; `s`
 * on another CPU releases only that CPU (TF set in its NMI frame) and
 * parks the owner, so the stepping CPU becomes the next owner when its #DB
 * arrives. */
#include "core/gdbstub.h"
#include "core/boot.h"
#include "core/log.h"
#include "arch/cpu.h"
#include "arch/percpu.h"
#include "arch/paging.h"
#include "arch/x86_64/io.h"
#include "drivers/apic.h"
#include "lib.h"

#define COM2 0x2F8
#define RFLAGS_TF (1ull << 8)
#define MAX_BP 32
#define PKT_MAX 4096

static bool active;
static volatile bool stop_all;
static volatile bool session;      /* the other CPUs are parked */
static volatile int stepping = -1; /* CPU whose single step is in progress */
static volatile uint32_t release_gen[MAX_CPUS];
static volatile bool parked[MAX_CPUS];
static struct interrupt_frame *volatile frames[MAX_CPUS];
static volatile uint32_t owner_lock;
static int pushback = -1; /* first byte read by the IRQ handler */
static int g_thread = -1, c_thread = -1; /* Hg / Hc selection (CPU index, -1 = owner) */
static struct { uint64_t addr; uint8_t orig; bool used; } bps[MAX_BP];
static char pkt[PKT_MAX + 1], out[PKT_MAX + 1];
static uint64_t stops, packets; /* statistics (logged when the debugger detaches) */

bool gdbstub_active(void) { return active; }
bool gdbstub_stepping(void) { return stepping >= 0; }

/* ---- safe memory access ------------------------------------------------------- */

static uint64_t *cur_pml4(void) { return (uint64_t *)phys_to_virt(read_cr3() & PTE_ADDR); }

/* Direct-map pointer for va (current address space) or NULL. The direct
 * map's own mapping is checked too: MMIO outside it is refused. */
static uint8_t *alias(uint64_t va)
{
    uint64_t *pml4 = cur_pml4();
    uint64_t pa = paging_translate(pml4, va); /* physical page 0 is never mapped */
    if (!pa)
        return NULL;
    uint64_t hv = (uint64_t)(uintptr_t)phys_to_virt(pa);
    if (paging_translate(pml4, hv) != pa)
        return NULL; /* not in the direct map (MMIO) */
    return (uint8_t *)(uintptr_t)hv;
}

size_t gdb_mem_read(uint64_t va, void *dst, size_t n)
{
    uint8_t *o = dst;
    size_t done = 0;
    while (done < n) {
        uint8_t *p = alias(va + done);
        if (!p)
            break;
        size_t chunk = MIN(n - done, (size_t)(4096 - ((va + done) & 0xFFF)));
        memcpy(o + done, p, chunk);
        done += chunk;
    }
    return done;
}

size_t gdb_mem_write(uint64_t va, const void *src, size_t n)
{
    const uint8_t *in = src;
    size_t done = 0;
    while (done < n) {
        uint8_t *p = alias(va + done);
        if (!p)
            break;
        size_t chunk = MIN(n - done, (size_t)(4096 - ((va + done) & 0xFFF)));
        memcpy(p, in + done, chunk);
        done += chunk;
    }
    return done;
}

/* ---- COM2 ------------------------------------------------------------------- */

static void com2_putc(char c)
{
    for (int i = 0; i < 1000000 && !(inb(COM2 + 5) & 0x20); i++)
        cpu_pause();
    outb(COM2, (uint8_t)c);
}

static int com2_getc(void)
{
    if (pushback >= 0) {
        int c = pushback;
        pushback = -1;
        return c;
    }
    while (!(inb(COM2 + 5) & 1))
        cpu_pause();
    return inb(COM2);
}

static const char hexd[] = "0123456789abcdef";

static int hexval(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

/* Reads one packet into pkt (without $ and checksum); acks it. */
static size_t get_packet(void)
{
    for (;;) {
        int c;
        while ((c = com2_getc()) != '$')
            ;
        size_t n = 0;
        uint8_t sum = 0;
        bool overflow = false;
        while ((c = com2_getc()) != '#') {
            if (n < PKT_MAX)
                pkt[n++] = (char)c;
            else
                overflow = true;
            sum = (uint8_t)(sum + c);
        }
        int h = hexval(com2_getc()), l = hexval(com2_getc());
        if (!overflow && h >= 0 && l >= 0 && (uint8_t)(h << 4 | l) == sum) {
            com2_putc('+');
            pkt[n] = 0;
            packets++;
            return n;
        }
        com2_putc('-');
    }
}

static void put_packet(const char *s, size_t n)
{
    for (int attempt = 0; attempt < 8; attempt++) {
        uint8_t sum = 0;
        com2_putc('$');
        for (size_t i = 0; i < n; i++) {
            com2_putc(s[i]);
            sum = (uint8_t)(sum + (uint8_t)s[i]);
        }
        com2_putc('#');
        com2_putc(hexd[sum >> 4]);
        com2_putc(hexd[sum & 15]);
        int c = com2_getc();
        if (c == '+')
            return;
        if (c == '$') { /* no ack mode on the client's side: keep the byte */
            pushback = c;
            return;
        }
    }
}

static void put_str(const char *s) { put_packet(s, strlen(s)); }

/* ---- registers ---------------------------------------------------------------- */

#define NREGS 40
static int reg_size(int r) { return r < 17 ? 8 : (r >= 24 && r < 32) ? 10 : 4; }

static uint64_t *reg_ptr(struct interrupt_frame *f, int r)
{
    switch (r) {
    case 0: return &f->rax;
    case 1: return &f->rbx;
    case 2: return &f->rcx;
    case 3: return &f->rdx;
    case 4: return &f->rsi;
    case 5: return &f->rdi;
    case 6: return &f->rbp;
    case 7: return &f->rsp;
    case 8: return &f->r8;
    case 9: return &f->r9;
    case 10: return &f->r10;
    case 11: return &f->r11;
    case 12: return &f->r12;
    case 13: return &f->r13;
    case 14: return &f->r14;
    case 15: return &f->r15;
    case 16: return &f->rip;
    case 17: return &f->rflags;
    case 18: return &f->cs;
    case 19: return &f->ss;
    default: return NULL;
    }
}

static size_t put_reg(char *o, struct interrupt_frame *f, int r)
{
    uint8_t b[10];
    memset(b, 0, sizeof b);
    uint64_t *p = reg_ptr(f, r);
    uint64_t v = p ? *p : 0;
    if (r >= 20 && r <= 23)
        v = (f->cs & 3) ? 0x1B : GDT_KERNEL_DATA; /* ds es fs gs as the kernel loads them */
    if (r == 20 || r == 21)
        v = (f->cs & 3) ? USER_SS : GDT_KERNEL_DATA;
    if (r == 22 || r == 23)
        v = 0;
    if (r == 32)
        v = 0x37F; /* fctrl reset value */
    int sz = reg_size(r);
    for (int i = 0; i < sz && i < 8; i++)
        b[i] = (uint8_t)(v >> (8 * i));
    for (int i = 0; i < sz; i++) {
        o[2 * i] = hexd[b[i] >> 4];
        o[2 * i + 1] = hexd[b[i] & 15];
    }
    return (size_t)sz * 2;
}

static uint64_t parse_le(const char *s, int bytes, const char **end)
{
    uint64_t v = 0;
    for (int i = 0; i < bytes; i++) {
        int h = hexval(s[0]), l = hexval(s[1]);
        if (h < 0 || l < 0)
            break;
        if (i < 8)
            v |= (uint64_t)(h << 4 | l) << (8 * i);
        s += 2;
    }
    if (end)
        *end = s;
    return v;
}

static void set_reg(struct interrupt_frame *f, int r, uint64_t v)
{
    uint64_t *p = reg_ptr(f, r);
    if (!p || r == 18 || r == 19)
        return; /* segment registers are not writable here */
    if (r == 17)
        v = (*p & ~0xFFFFFFFFull) | (v & 0xFFFFFFFFull);
    *p = v;
}

static uint64_t parse_hex(const char **s)
{
    uint64_t v = 0;
    int h;
    while ((h = hexval(**s)) >= 0) {
        v = v << 4 | (uint64_t)h;
        (*s)++;
    }
    return v;
}

/* ---- target description ------------------------------------------------------- */

static const char target_xml[] =
    "<?xml version=\"1.0\"?><!DOCTYPE target SYSTEM \"gdb-target.dtd\">"
    "<target version=\"1.0\"><architecture>i386:x86-64</architecture>"
    "<feature name=\"org.gnu.gdb.i386.core\">"
    "<flags id=\"i386_eflags\" size=\"4\"><field name=\"CF\" start=\"0\" end=\"0\"/>"
    "<field name=\"ZF\" start=\"6\" end=\"6\"/><field name=\"SF\" start=\"7\" end=\"7\"/>"
    "<field name=\"TF\" start=\"8\" end=\"8\"/><field name=\"IF\" start=\"9\" end=\"9\"/></flags>"
    "<reg name=\"rax\" bitsize=\"64\" type=\"int64\" regnum=\"0\"/>"
    "<reg name=\"rbx\" bitsize=\"64\" type=\"int64\"/>"
    "<reg name=\"rcx\" bitsize=\"64\" type=\"int64\"/>"
    "<reg name=\"rdx\" bitsize=\"64\" type=\"int64\"/>"
    "<reg name=\"rsi\" bitsize=\"64\" type=\"int64\"/>"
    "<reg name=\"rdi\" bitsize=\"64\" type=\"int64\"/>"
    "<reg name=\"rbp\" bitsize=\"64\" type=\"data_ptr\"/>"
    "<reg name=\"rsp\" bitsize=\"64\" type=\"data_ptr\"/>"
    "<reg name=\"r8\" bitsize=\"64\" type=\"int64\"/><reg name=\"r9\" bitsize=\"64\" type=\"int64\"/>"
    "<reg name=\"r10\" bitsize=\"64\" type=\"int64\"/><reg name=\"r11\" bitsize=\"64\" type=\"int64\"/>"
    "<reg name=\"r12\" bitsize=\"64\" type=\"int64\"/><reg name=\"r13\" bitsize=\"64\" type=\"int64\"/>"
    "<reg name=\"r14\" bitsize=\"64\" type=\"int64\"/><reg name=\"r15\" bitsize=\"64\" type=\"int64\"/>"
    "<reg name=\"rip\" bitsize=\"64\" type=\"code_ptr\"/>"
    "<reg name=\"eflags\" bitsize=\"32\" type=\"i386_eflags\"/>"
    "<reg name=\"cs\" bitsize=\"32\" type=\"int32\"/><reg name=\"ss\" bitsize=\"32\" type=\"int32\"/>"
    "<reg name=\"ds\" bitsize=\"32\" type=\"int32\"/><reg name=\"es\" bitsize=\"32\" type=\"int32\"/>"
    "<reg name=\"fs\" bitsize=\"32\" type=\"int32\"/><reg name=\"gs\" bitsize=\"32\" type=\"int32\"/>"
    "<reg name=\"st0\" bitsize=\"80\" type=\"i387_ext\"/><reg name=\"st1\" bitsize=\"80\" type=\"i387_ext\"/>"
    "<reg name=\"st2\" bitsize=\"80\" type=\"i387_ext\"/><reg name=\"st3\" bitsize=\"80\" type=\"i387_ext\"/>"
    "<reg name=\"st4\" bitsize=\"80\" type=\"i387_ext\"/><reg name=\"st5\" bitsize=\"80\" type=\"i387_ext\"/>"
    "<reg name=\"st6\" bitsize=\"80\" type=\"i387_ext\"/><reg name=\"st7\" bitsize=\"80\" type=\"i387_ext\"/>"
    "<reg name=\"fctrl\" bitsize=\"32\" type=\"int\" group=\"float\"/>"
    "<reg name=\"fstat\" bitsize=\"32\" type=\"int\" group=\"float\"/>"
    "<reg name=\"ftag\" bitsize=\"32\" type=\"int\" group=\"float\"/>"
    "<reg name=\"fiseg\" bitsize=\"32\" type=\"int\" group=\"float\"/>"
    "<reg name=\"fioff\" bitsize=\"32\" type=\"int\" group=\"float\"/>"
    "<reg name=\"foseg\" bitsize=\"32\" type=\"int\" group=\"float\"/>"
    "<reg name=\"fooff\" bitsize=\"32\" type=\"int\" group=\"float\"/>"
    "<reg name=\"fop\" bitsize=\"32\" type=\"int\" group=\"float\"/>"
    "</feature></target>";

/* ---- breakpoints -------------------------------------------------------------- */

static bool bp_insert(uint64_t addr)
{
    int free_i = -1;
    for (int i = 0; i < MAX_BP; i++) {
        if (bps[i].used && bps[i].addr == addr)
            return true;
        if (!bps[i].used && free_i < 0)
            free_i = i;
    }
    uint8_t orig, cc = 0xCC;
    if (free_i < 0 || gdb_mem_read(addr, &orig, 1) != 1 || gdb_mem_write(addr, &cc, 1) != 1)
        return false;
    bps[free_i].addr = addr;
    bps[free_i].orig = orig;
    bps[free_i].used = true;
    return true;
}

static bool bp_remove(uint64_t addr)
{
    for (int i = 0; i < MAX_BP; i++)
        if (bps[i].used && bps[i].addr == addr) {
            gdb_mem_write(addr, &bps[i].orig, 1);
            bps[i].used = false;
            return true;
        }
    return false;
}

static bool bp_at(uint64_t addr)
{
    for (int i = 0; i < MAX_BP; i++)
        if (bps[i].used && bps[i].addr == addr)
            return true;
    return false;
}

/* ---- stop / resume ------------------------------------------------------------ */

static void park(uint32_t me)
{
    uint32_t g = release_gen[me];
    __atomic_store_n(&parked[me], true, __ATOMIC_RELEASE);
    while (__atomic_load_n(&release_gen[me], __ATOMIC_ACQUIRE) == g)
        cpu_pause();
    __atomic_store_n(&parked[me], false, __ATOMIC_RELEASE);
}

bool gdbstub_nmi(struct interrupt_frame *f)
{
    if (!active || !__atomic_load_n(&stop_all, __ATOMIC_ACQUIRE))
        return false;
    uint32_t me = this_cpu()->index;
    frames[me] = f;
    park(me);
    return true;
}

static int cpu_of_thread(int sel, int owner)
{
    if (sel >= 0 && (uint32_t)sel < g_ncpus && g_cpus[sel].online && frames[sel])
        return sel;
    return owner;
}

static void stop_reply(int cpu, int sig, bool swbreak)
{
    k_snprintf(out, sizeof out, "T%02xthread:%x;%s", sig, cpu + 1, swbreak ? "swbreak:;" : "");
    put_str(out);
}

/* The protocol loop. Returns when the machine resumes (this CPU returns
 * from its trap with its frame, possibly modified). */
static void serve(uint32_t me, int sig, bool swbreak, bool announce)
{
    if (announce)
        stop_reply((int)me, sig, swbreak);
    for (;;) {
        size_t n = get_packet();
        char *o = out;
        int gcpu = cpu_of_thread(g_thread, (int)me);
        struct interrupt_frame *gf = frames[gcpu];
        switch (pkt[0]) {
        case '?':
            stop_reply((int)me, sig, swbreak);
            continue;
        case 'g':
            for (int r = 0; r < NREGS; r++)
                o += put_reg(o, gf, r);
            put_packet(out, (size_t)(o - out));
            continue;
        case 'G': {
            const char *s = pkt + 1;
            for (int r = 0; r < NREGS && *s; r++)
                set_reg(gf, r, parse_le(s, reg_size(r), &s));
            put_str("OK");
            continue;
        }
        case 'p': {
            const char *s = pkt + 1;
            int r = (int)parse_hex(&s);
            if (r >= NREGS) {
                put_str("E45");
                continue;
            }
            o += put_reg(o, gf, r);
            put_packet(out, (size_t)(o - out));
            continue;
        }
        case 'P': {
            const char *s = pkt + 1;
            int r = (int)parse_hex(&s);
            if (*s == '=' && r < NREGS) {
                s++;
                set_reg(gf, r, parse_le(s, reg_size(r), NULL));
                put_str("OK");
            } else {
                put_str("E45");
            }
            continue;
        }
        case 'm': {
            const char *s = pkt + 1;
            uint64_t addr = parse_hex(&s);
            uint64_t len = *s == ',' ? (s++, parse_hex(&s)) : 0;
            len = MIN(len, (uint64_t)(PKT_MAX / 2));
            uint8_t buf[PKT_MAX / 2];
            size_t got = gdb_mem_read(addr, buf, (size_t)len);
            if (!got && len) {
                put_str("E14");
                continue;
            }
            for (size_t i = 0; i < got; i++) {
                *o++ = hexd[buf[i] >> 4];
                *o++ = hexd[buf[i] & 15];
            }
            put_packet(out, (size_t)(o - out));
            continue;
        }
        case 'M': {
            const char *s = pkt + 1;
            uint64_t addr = parse_hex(&s);
            uint64_t len = *s == ',' ? (s++, parse_hex(&s)) : 0;
            if (*s != ':' || len > PKT_MAX / 2) {
                put_str("E01");
                continue;
            }
            s++;
            uint8_t buf[PKT_MAX / 2];
            size_t i = 0;
            for (; i < len && hexval(s[0]) >= 0 && hexval(s[1]) >= 0; i++, s += 2)
                buf[i] = (uint8_t)(hexval(s[0]) << 4 | hexval(s[1]));
            put_str(i == len && gdb_mem_write(addr, buf, i) == i ? "OK" : "E14");
            continue;
        }
        case 'Z':
        case 'z': {
            if (pkt[1] != '0') {
                put_str(""); /* only software breakpoints */
                continue;
            }
            const char *s = pkt + 3;
            uint64_t addr = parse_hex(&s);
            bool ok = pkt[0] == 'Z' ? bp_insert(addr) : bp_remove(addr);
            put_str(ok ? "OK" : "E22");
            continue;
        }
        case 'H': {
            const char *s = pkt + 2;
            int t = -1;
            if (*s == '-')
                t = -1;
            else {
                uint64_t v = parse_hex(&s);
                t = v == 0 ? -1 : (int)v - 1;
            }
            if (pkt[1] == 'g')
                g_thread = t;
            else
                c_thread = t;
            put_str("OK");
            continue;
        }
        case 'T': {
            const char *s = pkt + 1;
            uint64_t t = parse_hex(&s);
            bool ok = t >= 1 && t <= g_ncpus && g_cpus[t - 1].online && frames[t - 1];
            put_str(ok ? "OK" : "E10");
            continue;
        }
        case 'q':
            if (!strncmp(pkt, "qSupported", 10)) {
                put_str("PacketSize=1000;qXfer:features:read+;swbreak+");
            } else if (!strncmp(pkt, "qXfer:features:read:target.xml:", 31)) {
                const char *s = pkt + 31;
                uint64_t off = parse_hex(&s);
                uint64_t len = *s == ',' ? (s++, parse_hex(&s)) : 0;
                uint64_t total = sizeof target_xml - 1;
                len = MIN(len, (uint64_t)PKT_MAX - 1);
                if (off >= total) {
                    put_str("l");
                } else {
                    uint64_t k = MIN(len, total - off);
                    out[0] = off + k >= total ? 'l' : 'm';
                    memcpy(out + 1, target_xml + off, k);
                    put_packet(out, k + 1);
                }
            } else if (!strcmp(pkt, "qfThreadInfo")) {
                *o++ = 'm';
                for (uint32_t i = 0; i < g_ncpus; i++)
                    if (g_cpus[i].online && frames[i])
                        o += k_snprintf(o, 16, "%s%x", o == out + 1 ? "" : ",", i + 1);
                put_packet(out, (size_t)(o - out));
            } else if (!strcmp(pkt, "qsThreadInfo")) {
                put_str("l");
            } else if (!strcmp(pkt, "qC")) {
                k_snprintf(out, sizeof out, "QC%x", me + 1);
                put_str(out);
            } else if (!strncmp(pkt, "qThreadExtraInfo,", 17)) {
                const char *s = pkt + 17;
                uint64_t t = parse_hex(&s);
                char info[32];
                k_snprintf(info, sizeof info, "CPU %u%s", (unsigned)(t - 1), t - 1 == me ? " (stopped here)" : "");
                for (size_t i = 0; info[i]; i++) {
                    *o++ = hexd[(uint8_t)info[i] >> 4];
                    *o++ = hexd[info[i] & 15];
                }
                put_packet(out, (size_t)(o - out));
            } else if (!strcmp(pkt, "qAttached")) {
                put_str("1");
            } else if (!strncmp(pkt, "qSymbol", 7)) {
                put_str("OK");
            } else {
                put_str("");
            }
            continue;
        case 'D':
            for (int i = 0; i < MAX_BP; i++)
                if (bps[i].used)
                    bp_remove(bps[i].addr);
            put_str("OK");
            klog("gdb: debugger detached after %llu stops, %llu packets", (unsigned long long)stops,
                 (unsigned long long)packets);
            pkt[0] = 'c';
            break;
        case 'k':
            pkt[0] = 'c';
            break;
        case 'c':
        case 's':
            break;
        default:
            put_str("");
            continue;
        }
        UNUSED(n);
        /* resume */
        if (pkt[0] == 'c' && pkt[1]) {
            const char *s = pkt + 1;
            frames[me]->rip = parse_hex(&s);
        }
        if (pkt[0] == 's') {
            int scpu = cpu_of_thread(c_thread, (int)me);
            frames[scpu]->rflags |= RFLAGS_TF;
            stepping = scpu;
            if ((uint32_t)scpu == me)
                return; /* the others stay parked */
            release_gen[scpu]++;
            park(me); /* the stepping CPU takes over */
            return;
        }
        /* continue: everyone runs */
        stepping = -1;
        __atomic_store_n(&stop_all, false, __ATOMIC_RELEASE);
        session = false;
        for (uint32_t i = 0; i < g_ncpus; i++)
            if (i != me && parked[i])
                release_gen[i]++;
        return;
    }
}

static void enter(struct interrupt_frame *f, int sig, bool swbreak, bool announce)
{
    uint32_t me = this_cpu()->index;
    while (__atomic_exchange_n(&owner_lock, 1, __ATOMIC_ACQUIRE)) {
        /* another CPU owns the stub: it will park us by NMI */
        cpu_pause();
    }
    frames[me] = f;
    stops++;
    if (!session) {
        __atomic_store_n(&stop_all, true, __ATOMIC_RELEASE);
        if (g_ncpus_online > 1)
            lapic_broadcast_nmi();
        for (uint32_t i = 0; i < g_ncpus; i++) {
            if (i == me || !g_cpus[i].online)
                continue;
            for (uint64_t k = 0; k < 200000000ull && !__atomic_load_n(&parked[i], __ATOMIC_ACQUIRE); k++)
                cpu_pause();
        }
        session = true;
    }
    stepping = -1;
    g_thread = c_thread = -1;
    __atomic_store_n(&owner_lock, 0, __ATOMIC_RELEASE);
    serve(me, sig, swbreak, announce);
}

bool gdbstub_trap(struct interrupt_frame *f)
{
    if (!active)
        return false;
    if (f->vector == 1) {
        uint64_t dr6;
        __asm__ volatile("mov %%dr6, %0" : "=r"(dr6));
        __asm__ volatile("mov %0, %%dr6" : : "r"(0xFFFF0FF0ull));
        if (!(dr6 & (1u << 14)) && stepping < 0)
            return false;
        f->rflags &= ~RFLAGS_TF;
        enter(f, 5, false, true);
        return true;
    }
    if (f->vector == 3) {
        bool ours = bp_at(f->rip - 1);
        if (ours)
            f->rip -= 1; /* report the breakpoint address */
        enter(f, 5, ours, true);
        return true;
    }
    return false;
}

void gdbstub_irq(struct interrupt_frame *f)
{
    if (!active)
        return;
    while (inb(COM2 + 5) & 1) {
        int c = inb(COM2);
        if (c == 0x03) {
            enter(f, 2, false, true); /* Ctrl-C: SIGINT stop reply */
            return;
        }
        if (c == '$') {
            pushback = c; /* a packet from a debugger that just connected */
            enter(f, 2, false, false);
            return;
        }
    }
}

uint64_t gdbstub_test_target(uint64_t arg)
{
    volatile uint64_t x = arg;
    x = x * 3 + 1;
    x ^= 0x5A5A;
    return x;
}

void gdbstub_init(void)
{
    const char *v = boot_option("gdb");
    if (!v || strcmp(v, "com2"))
        return;
    outb(COM2 + 1, 0x00);
    outb(COM2 + 3, 0x80);
    outb(COM2 + 0, 0x01); /* 115200 baud */
    outb(COM2 + 1, 0x00);
    outb(COM2 + 3, 0x03);
    outb(COM2 + 2, 0x07); /* FIFO on, cleared, 1-byte trigger */
    outb(COM2 + 4, 0x1E); /* loopback test */
    outb(COM2 + 0, 0xA5);
    if (inb(COM2) != 0xA5) {
        klog("gdb: COM2 not present; stub disabled");
        return;
    }
    outb(COM2 + 4, 0x0B); /* DTR, RTS, OUT2 (IRQ enable) */
    while (inb(COM2 + 5) & 1)
        (void)inb(COM2);
    active = true;
    irq_install_frame(3, gdbstub_irq);
    irq_enable(3);
    outb(COM2 + 1, 0x01); /* interrupt on received data */
    klog("gdb: remote stub on COM2 (IRQ 3), %u CPU thread(s); target gdbstub_test_target=%p",
         g_ncpus, (void *)gdbstub_test_target);
}
