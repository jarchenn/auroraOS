/* 1.7: encrypted /home at boot (fs/crypt.h, D-1.7-6/7).
 *
 * The data device of /home (the virtio data disk, or the Aurora GPT
 * partition) is looked at before PFS. When it carries an AURCRYPT header,
 * attaching /home is deferred until USB is up (USB keyboards work), then
 * the kernel asks for the passphrase on the screen and the serial line:
 * three attempts, then /home stays in RAM and the disk is not touched.
 * With `crypt=new` on the kernel command line a blank device (no PFS and
 * no AURCRYPT header in its first two blocks) is set up as a new
 * encrypted volume: the passphrase is asked twice, a random salt and
 * master key are written, and PFS formats itself inside. */
#include "fs/crypt.h"
#include "core/random.h"
#include "fs/vfs.h"
#include "core/boot.h"
#include "core/log.h"
#include "core/time.h"
#include "drivers/input.h"
#include "drivers/input_dev.h"
#include "drivers/serial.h"
#include "drivers/hpet.h"
#include "drivers/bootpad.h"
#include "core/sched.h"
#include "graphics/console.h"
#include "memory/physical.h"
#include "abi/aurora_abi.h"
#include "kalloc.h"
#include "lib.h"

#define DEFAULT_T 3
#define DEFAULT_M_KIB (32u * 1024u)
#define DEFAULT_LANES 1
#define ATTEMPTS 3

static struct pfs_blockdev *pending_raw;
static char pending_name[16];
static bool pending_new;
static struct crypt_volume vol; /* lives for the whole boot */

/* ---- Argon2 memory: whole pages ---------------------------------------------------- */

struct pagemem {
    phys_addr_t *pages;
    uint32_t npages;
};

static uint64_t *page_block(void *ctx, uint32_t i)
{
    struct pagemem *m = ctx;
    return (uint64_t *)((uint8_t *)phys_to_virt(m->pages[i / 4]) + (i % 4) * 1024);
}

static bool mem_get(struct pagemem *m, uint32_t m_kib)
{
    m->npages = (m_kib + 3) / 4;
    m->pages = kcalloc(m->npages, sizeof *m->pages);
    if (!m->pages)
        return false;
    for (uint32_t i = 0; i < m->npages; i++) {
        m->pages[i] = pmm_alloc_page();
        if (!m->pages[i]) {
            for (uint32_t k = 0; k < i; k++)
                pmm_free_page(m->pages[k]);
            kfree(m->pages);
            m->pages = NULL;
            return false;
        }
    }
    return true;
}

static void mem_put(struct pagemem *m)
{
    if (!m->pages)
        return;
    for (uint32_t i = 0; i < m->npages; i++) {
        secure_zero(phys_to_virt(m->pages[i]), 4096);
        pmm_free_page(m->pages[i]);
    }
    kfree(m->pages);
    m->pages = NULL;
}

void *crypt_kdf_mem_alloc(uint32_t m_kib, struct argon2_mem *am)
{
    struct pagemem *m = kzalloc(sizeof *m);
    if (!m || !mem_get(m, m_kib)) {
        kfree(m);
        return NULL;
    }
    am->ctx = m;
    am->block = page_block;
    return m;
}

void crypt_kdf_mem_free(void *handle)
{
    if (!handle)
        return;
    mem_put(handle);
    kfree(handle);
}

/* ---- key material ------------------------------------------------------------------ */

static uint64_t rdtsc_(void)
{
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}

/* Random bytes for a new volume's salt and master key, and (crypt_random)
 * for 1.3's password salts: the 0.9 kernel CSPRNG (core/random.c), waiting
 * until it is seeded (D-1.7-6, done in the merge with 0.9). */
static void key_material(uint8_t *out, size_t n)
{
    random_wait_seeded(false);
    random_bytes(out, n);
    TEST_EVENT("CRYPT_ENTROPY csprng=1");
}

void crypt_random(uint8_t *out, size_t n) { key_material(out, n); }

/* ---- the prompt -------------------------------------------------------------------- */

static void say(const char *s)
{
    console_write(s);
    serial_write(s, strlen(s));
}

/* Test builds: one @@KEY event per key press, as the display server logs
 * them, so the harness's typing flow control (0.9) also works at this
 * prompt. Which key it was is not logged: this is a passphrase. */
static void key_pressed(void)
{
    TEST_EVENT("KEY key=* src=crypt-prompt");
    input_note_key(); /* OSK: a physical keyboard exists */
}

/* D-OSK-6: PS/2 mouse packets for the keypad (decoded here: the display
 * server, which owns them later, does not run yet). */
static struct mouse_decoder pad_mouse;

/* Next character from the PS/2 or a USB keyboard: printable ASCII, '\n'
 * (Enter), '\b' (Backspace); 0 while none. */
static char next_char(struct kbd_decoder *kd)
{
    uint8_t b;
    struct key_event ev;
    while (byte_ring_pop(ps2_kbd_ring(), &b))
        if (kbd_decode(kd, b, &ev) && ev.pressed) {
            key_pressed();
            if (ev.key == KEY_ENTER)
                return '\n';
            if (ev.key == KEY_BACKSPACE)
                return '\b';
            if (ev.key == KEY_CHAR && ev.ascii >= 0x20 && ev.ascii < 0x7F)
                return (char)ev.ascii;
        }
    struct mouse_event me;
    while (byte_ring_pop(ps2_mouse_ring(), &b))
        if (mouse_decode(&pad_mouse, b, time_ms(), &me)) {
            char c = bootpad_pointer(me.dx, me.dy, me.buttons);
            if (c)
                return c;
        }
    struct aurora_input_event ue;
    while (input_usb_take(&ue)) {
        if (ue.type == AURORA_INPUT_MOUSE) {
            char c = bootpad_pointer(ue.dx, ue.dy, ue.buttons);
            if (c)
                return c;
            continue;
        }
        if (ue.type != AURORA_INPUT_KEY)
            continue;
        /* the record carries the set-1 code (0x100 | code for E0 keys) */
        uint8_t code = (uint8_t)(ue.code & 0x7F);
        if (ue.code & 0x100)
            kbd_decode(kd, 0xE0, &ev);
        if (kbd_decode(kd, (uint8_t)(code | ((ue.flags & AURORA_INPUT_PRESSED) ? 0 : 0x80)), &ev) && ev.pressed) {
            key_pressed();
            if (ev.key == KEY_ENTER)
                return '\n';
            if (ev.key == KEY_BACKSPACE)
                return '\b';
            if (ev.key == KEY_CHAR && ev.ascii >= 0x20 && ev.ascii < 0x7F)
                return (char)ev.ascii;
        }
    }
    return 0;
}

static size_t read_pass(const char *prompt, char *buf, size_t cap)
{
    mouse_decoder_init(&pad_mouse);
    if (ps2_mouse_has_wheel())
        pad_mouse.size = 4;
    bootpad_open(); /* D-OSK-6: no keyboard needed (first: the console moves above it) */
    say(prompt);
    TEST_EVENT("CRYPT_PROMPT");
    struct kbd_decoder kd;
    kbd_decoder_init(&kd);
    size_t n = 0;
    for (;;) {
        char c = next_char(&kd);
        if (!c) {
            sched_sleep_ms(10); /* lets the usb task run (time_sleep_ms only halted: no USB input arrived) */
            continue;
        }
        random_add_interrupt((uint64_t)(unsigned char)c ^ rdtsc_()); /* keystroke timing, uncredited */
        if (c == '\n')
            break;
        if (c == '\b') {
            if (n) {
                n--;
                say("\b \b");
            }
            continue;
        }
        if (n + 1 < cap) {
            buf[n++] = c;
            say("*");
        }
    }
    buf[n] = 0;
    say("\n");
    bootpad_close();
    return n;
}

/* ---- attach ------------------------------------------------------------------------ */

static bool blank_device(struct pfs_blockdev *raw)
{
    uint8_t *b = kmalloc(PFS_BLOCK);
    if (!b)
        return false;
    bool blank = true;
    for (uint64_t i = 0; i < 2 && blank; i++) {
        if (raw->read(raw->ctx, i, b))
            blank = false;
        else if (!memcmp(b, "AURPFS01", 8) || !memcmp(b, CRYPT_MAGIC, 8))
            blank = false;
    }
    kfree(b);
    return blank;
}

bool crypt_boot_pending(struct pfs_blockdev *raw, const char *name)
{
    if (!raw)
        return false;
    int p = crypt_probe(raw);
    const char *opt = boot_option("crypt");
    bool want_new = opt && !strcmp(opt, "new");
    if (p == CRYPT_PRESENT || (want_new && p == CRYPT_NONE && blank_device(raw))) {
        pending_raw = raw;
        pending_new = p != CRYPT_PRESENT;
        str_copy(pending_name, name, sizeof pending_name);
        klog("crypt: %s %s; /home is attached after the passphrase", name,
             pending_new ? "will become an encrypted volume (crypt=new)" : "is encrypted");
        return true;
    }
    if (want_new && p != CRYPT_PRESENT)
        klog("crypt: crypt=new ignored: %s is not blank (existing data is never overwritten)", name);
    return false;
}

static void attach(struct pfs_blockdev *dev)
{
    bool formatted = false;
    int r = vfs_attach_persistent(dev, &formatted);
    if (r == VFS_OK) {
        klog("vfs: /home is on the encrypted volume %s (%s)", pending_name,
             formatted ? "blank volume formatted" : "existing files loaded");
        TEST_EVENT("HOME dev=%s formatted=%d crypt=1", pending_name, formatted ? 1 : 0);
        TEST_EVENT("PFS dev=%s version=%u migrated_from=%u", pending_name, vfs_home_disk_version(),
                   vfs_home_migrated_from());
    } else {
        klog("vfs: warning: encrypted volume %s not used (%s); /home stays in RAM", pending_name, vfs_strerror(r));
    }
}

void crypt_boot_unlock(void)
{
    if (!pending_raw)
        return;
    struct crypt_params cp = { DEFAULT_T, DEFAULT_M_KIB, DEFAULT_LANES };
    if (!pending_new && crypt_header_params(pending_raw, &cp) != CRYPT_OK) {
        klog("crypt: %s: the encryption header is damaged; /home stays in RAM, the disk is not touched", pending_name);
        TEST_EVENT("CRYPT_UNLOCK ok=0 reason=header");
        return;
    }
    struct pagemem pm = { 0 };
    if (!mem_get(&pm, cp.m_kib)) {
        klog("crypt: not enough memory for the key derivation (%u KiB); /home stays in RAM", cp.m_kib);
        TEST_EVENT("CRYPT_UNLOCK ok=0 reason=nomem");
        return;
    }
    struct argon2_mem am = { &pm, page_block };
    char pass[CRYPT_PASS_MAX + 1], again[CRYPT_PASS_MAX + 1];
    char prompt[96];
    if (pending_new) {
        for (int attempt = 1; attempt <= ATTEMPTS; attempt++) {
            k_snprintf(prompt, sizeof prompt, "\nNew passphrase for the encrypted /home (%s): ", pending_name);
            size_t n = read_pass(prompt, pass, sizeof pass);
            read_pass("Repeat the passphrase: ", again, sizeof again);
            if (n == 0 || strcmp(pass, again)) {
                say(n == 0 ? "An empty passphrase is not allowed.\n" : "The passphrases differ.\n");
                continue;
            }
            uint8_t salt[CRYPT_SALT], mk[CRYPT_MK];
            key_material(salt, sizeof salt);
            key_material(mk, sizeof mk);
            uint64_t t0 = time_ms();
            int r = crypt_format(pending_raw, pass, n, &cp, salt, mk, &am);
            secure_zero(mk, sizeof mk);
            if (r == CRYPT_OK)
                r = crypt_open(&vol, pending_raw, pass, n, &am);
            klog("crypt: new volume on %s: %s (Argon2id t=%u m=%u KiB, %llu ms)", pending_name, crypt_strerror(r),
                 cp.t_cost, cp.m_kib, (unsigned long long)(time_ms() - t0));
            TEST_EVENT("CRYPT_FORMAT ok=%d", r == CRYPT_OK ? 1 : 0);
            if (r == CRYPT_OK) {
                secure_zero(pass, sizeof pass);
                secure_zero(again, sizeof again);
                mem_put(&pm);
                attach(&vol.dev);
                return;
            }
            break;
        }
    } else {
        for (int attempt = 1; attempt <= ATTEMPTS; attempt++) {
            k_snprintf(prompt, sizeof prompt, "\nPassphrase for the encrypted /home (%s): ", pending_name);
            size_t n = read_pass(prompt, pass, sizeof pass);
            uint64_t t0 = time_ms();
            int r = crypt_open(&vol, pending_raw, pass, n, &am);
            secure_zero(pass, sizeof pass);
            klog("crypt: unlock %s: %s (%llu ms)", pending_name, crypt_strerror(r), (unsigned long long)(time_ms() - t0));
            TEST_EVENT("CRYPT_UNLOCK ok=%d attempt=%d reason=%s", r == CRYPT_OK ? 1 : 0, attempt,
                       r == CRYPT_OK ? "-" : r == CRYPT_E_PASS ? "pass" : "error");
            if (r == CRYPT_OK) {
                mem_put(&pm);
                attach(&vol.dev);
                return;
            }
            if (r != CRYPT_E_PASS)
                break;
            say("Wrong passphrase.\n");
        }
    }
    secure_zero(pass, sizeof pass);
    secure_zero(again, sizeof again);
    mem_put(&pm);
    say("The encrypted /home was not opened; files are kept in memory until restart.\n");
    klog("crypt: %s stays locked; /home is RAM-backed, the disk was not written", pending_name);
    TEST_EVENT("CRYPT_LOCKED dev=%s", pending_name);
}
