/* Installed-system boot partition: menu, generations, install and upgrade
 * (see fs/espboot.h for the layout and the order of writes). Portable. */
#include "fs/espboot.h"
#include "lib.h"

/* ---- limine.conf --------------------------------------------------------------- */

static const char *skip_sp(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\t'))
        p++;
    return p;
}

/* Copies the value of `key=` from an aurora-entry line into out. */
static bool kv(const char *line, const char *end, const char *key, char *out, size_t cap)
{
    size_t kl = strlen(key);
    for (const char *p = line; p + kl < end; p++) {
        if ((p == line || p[-1] == ' ') && !strncmp(p, key, kl) && p[kl] == '=') {
            const char *v = p + kl + 1;
            size_t n = 0;
            while (v + n < end && v[n] != ' ' && v[n] != '\t' && v[n] != '\r')
                n++;
            if (n == 0 || n >= cap)
                return false;
            memcpy(out, v, n);
            out[n] = 0;
            return true;
        }
    }
    return false;
}

static bool valid_path(const char *p)
{
    if (p[0] != '/')
        return false;
    for (; *p; p++)
        if (*p <= ' ' || *p == ':' || *p == '\\')
            return false;
    return true;
}

static bool parse_u32(const char *s, uint32_t *out)
{
    uint64_t v = 0;
    if (!*s)
        return false;
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            return false;
        v = v * 10 + (uint64_t)(*s - '0');
        if (v > 0xFFFFFFFFull)
            return false;
    }
    *out = (uint32_t)v;
    return true;
}

/* The value after "key:" on a menu line, without "boot():". */
static bool menu_value(const char *line, const char *end, const char *key, char *out, size_t cap)
{
    const char *p = skip_sp(line, end);
    size_t kl = strlen(key);
    if ((size_t)(end - p) <= kl || strncmp(p, key, kl) || p[kl] != ':')
        return false;
    p = skip_sp(p + kl + 1, end);
    if ((size_t)(end - p) >= 7 && !strncmp(p, "boot():", 7))
        p += 7;
    size_t n = 0;
    while (p + n < end && p[n] != '\r' && p[n] != ' ')
        n++;
    if (!n || n >= cap)
        return false;
    memcpy(out, p, n);
    out[n] = 0;
    return true;
}

int espb_parse(const char *text, uint32_t len, struct espb_conf *out)
{
    memset(out, 0, sizeof *out);
    const char *end = text + len;
    bool aurora = false;
    char lpath[64] = "", lmod[64] = "";
    for (const char *line = text; line < end;) {
        const char *nl = line;
        while (nl < end && *nl != '\n')
            nl++;
        const char *p = skip_sp(line, nl);
        if ((size_t)(nl - p) >= 15 && !strncmp(p, "# aurora-entry:", 15)) {
            if (out->n < ESPB_MAX_ENTRIES) {
                struct espb_entry *e = &out->e[out->n];
                char gen[16];
                if (!kv(p, nl, "gen", gen, sizeof gen) || !parse_u32(gen, &e->gen) ||
                    !kv(p, nl, "version", e->version, sizeof e->version) ||
                    !kv(p, nl, "kernel", e->kernel, sizeof e->kernel) ||
                    !kv(p, nl, "initramfs", e->initrd, sizeof e->initrd) || !valid_path(e->kernel) ||
                    !valid_path(e->initrd))
                    return ESPB_E_NOCONF; /* a damaged Aurora line: do not guess */
                out->n++;
            }
        }
        for (const char *q = line; q + 6 <= nl; q++)
            if (!strncmp(q, "Aurora", 6))
                aurora = true;
        if (!lpath[0])
            menu_value(line, nl, "path", lpath, sizeof lpath);
        if (!lmod[0])
            menu_value(line, nl, "module_path", lmod, sizeof lmod);
        char dv[8];
        uint32_t d;
        if (menu_value(line, nl, "default_entry", dv, sizeof dv) && parse_u32(dv, &d) && d >= 1)
            out->def = (int)d - 1;
        line = nl < end ? nl + 1 : nl;
    }
    if (out->n) {
        if (out->def >= out->n)
            out->def = 0; /* Limine boots entry 1 then too */
        return ESPB_OK;
    }
    out->def = 0;
    /* The 0.8 installer's menu: one entry, fixed file names. */
    if (!aurora || !lpath[0] || !lmod[0] || !valid_path(lpath) || !valid_path(lmod))
        return ESPB_E_NOCONF;
    out->legacy = true;
    out->n = 1;
    out->e[0].gen = 0;
    str_copy(out->e[0].version, "0.8", sizeof out->e[0].version);
    str_copy(out->e[0].kernel, lpath, sizeof out->e[0].kernel);
    str_copy(out->e[0].initrd, lmod, sizeof out->e[0].initrd);
    return ESPB_OK;
}

uint32_t espb_render(const struct espb_conf *c, char *out, uint32_t cap)
{
    size_t at = 0;
#define EMIT(...)                                                              \
    do {                                                                       \
        int n_ = k_snprintf(out + at, cap - at, __VA_ARGS__);                 \
        if (n_ < 0 || (size_t)n_ >= cap - at)                                  \
            return 0;                                                          \
        at += (size_t)n_;                                                      \
    } while (0)
    EMIT("# Aurora OS boot menu, written by the installer.\n"
         "# Entry 1 boots the current system, entry 2 the previous one (fallback).\n"
         "# The aurora-entry lines tell the next upgrade what each entry boots.\n");
    for (int i = 0; i < c->n; i++)
        EMIT("# aurora-entry: gen=%u version=%s kernel=%s initramfs=%s\n", c->e[i].gen, c->e[i].version,
             c->e[i].kernel, c->e[i].initrd);
    EMIT("timeout: 3\ndefault_entry: 1\ninterface_branding: Aurora OS\n");
    for (int i = 0; i < c->n; i++) {
        EMIT("\n/Aurora OS %s%s\n", c->e[i].version, i ? " (previous)" : "");
        EMIT("    comment: generation %u (%s)\n", c->e[i].gen, i ? "fallback" : "current system");
        EMIT("    protocol: limine\n    path: boot():%s\n    cmdline: aurora.gen=%u\n    module_path: boot():%s\n"
             "    module_string: initramfs\n    resolution: 1024x768x32\n",
             c->e[i].kernel, c->e[i].gen, c->e[i].initrd);
    }
#undef EMIT
    return (uint32_t)at;
}

uint32_t espb_next_gen(const struct espb_conf *c)
{
    uint32_t gen = 0;
    for (int i = 0; i < c->n; i++)
        if (c->e[i].gen > gen)
            gen = c->e[i].gen;
    return gen + 1;
}

int espb_read_conf(struct fat32 *fs, struct espb_conf *out)
{
    static char text[ESPB_CONF_MAX];
    uint32_t len = 0;
    int r = fat32_read_file(fs, ESPB_CONF_PATH, text, sizeof text, &len);
    if (r)
        return ESPB_E_NOCONF;
    return espb_parse(text, len, out);
}

/* 2.3: makes entry `entry` (1-based, one digit) the default by rewriting
 * the digit of "default_entry: N" in place: one sector write, no FAT or
 * directory change, so a power cut leaves either menu (both boot). */
int espb_set_default(struct fat32 *fs, int entry)
{
    static char text[ESPB_CONF_MAX];
    uint32_t len = 0;
    struct espb_conf c;
    if (entry < 1 || entry > 9 || fat32_read_file(fs, ESPB_CONF_PATH, text, sizeof text, &len) ||
        espb_parse(text, len, &c) || entry > c.n)
        return ESPB_E_NOCONF;
    static const char key[] = "\ndefault_entry: ";
    uint32_t kl = sizeof key - 1, pos = 0;
    for (uint32_t i = 0; i + kl + 1 < len; i++)
        if (!memcmp(text + i, key, kl)) {
            pos = i + kl;
            break;
        }
    if (!pos || text[pos] < '1' || text[pos] > '9' || (pos + 1 < len && text[pos + 1] != '\n'))
        return ESPB_E_NOCONF;
    if (text[pos] == '0' + entry)
        return ESPB_OK;
    uint64_t lba;
    uint8_t sec[512];
    if (fat32_file_sector(fs, ESPB_CONF_PATH, pos, &lba) || fs->dev.read(fs->dev.ctx, lba, 1, sec))
        return ESPB_E_IO;
    uint32_t off = pos % 512; /* clusters are whole sectors */
    if (sec[off] != (uint8_t)text[pos])
        return ESPB_E_VERIFY;
    sec[off] = (uint8_t)('0' + entry);
    if (fs->dev.write(fs->dev.ctx, lba, 1, sec) || (fs->dev.flush && fs->dev.flush(fs->dev.ctx)))
        return ESPB_E_IO;
    return ESPB_OK;
}

/* ---- helpers ------------------------------------------------------------------ */

static int fat(struct espb_report *rep, int r)
{
    if (r && rep)
        rep->fat_err = r;
    return r ? ESPB_E_IO : ESPB_OK;
}

static int read_back(struct fat32 *fs, const char *path, const uint8_t *want, uint32_t len, uint8_t *scratch,
                     uint32_t cap, struct espb_report *rep)
{
    uint32_t got = 0;
    int r = fat32_read_file(fs, path, scratch, cap, &got);
    if (r)
        return fat(rep, r);
    return got == len && !memcmp(scratch, want, len) ? ESPB_OK : ESPB_E_VERIFY;
}

static void sanitize(char *dst, const char *src, size_t cap)
{
    size_t i = 0;
    for (; src && src[i] && i + 1 < cap; i++)
        dst[i] = (src[i] > ' ' && src[i] < 127 && src[i] != '=') ? src[i] : '_';
    dst[i] = 0;
    if (!i)
        str_copy(dst, "unknown", cap);
}

static void gen_paths(struct espb_entry *e, uint32_t gen, const char *version)
{
    e->gen = gen;
    sanitize(e->version, version, sizeof e->version);
    k_snprintf(e->kernel, sizeof e->kernel, ESPB_SYS_DIR "/kernel-%u.elf", gen);
    k_snprintf(e->initrd, sizeof e->initrd, ESPB_SYS_DIR "/initramfs-%u.img", gen);
}

static bool referenced(const struct espb_conf *c, const char *path)
{
    for (int i = 0; i < c->n; i++)
        if (!strcmp(c->e[i].kernel, path) || !strcmp(c->e[i].initrd, path))
            return true;
    return false;
}

#define MAX_NAMES 32
struct names {
    int n;
    char name[MAX_NAMES][64];
};

static int collect(void *arg, const char *name, bool is_dir, uint32_t size)
{
    (void)size;
    struct names *ns = arg;
    if (is_dir || ns->n >= MAX_NAMES || strlen(name) >= sizeof ns->name[0])
        return 0;
    str_copy(ns->name[ns->n++], name, sizeof ns->name[0]);
    return 0;
}

/* Deletes system files in /boot/aurora that no entry of c names: the
 * generations a menu dropped and the leftovers of interrupted writes. Other
 * files (not kernel* / initramfs*) are left alone. */
static int prune(struct fat32 *fs, const struct espb_conf *c, int *removed, struct espb_report *rep)
{
    static struct names ns;
    memset(&ns, 0, sizeof ns);
    int r = fat32_list(fs, ESPB_SYS_DIR, collect, &ns);
    if (r)
        return fat(rep, r);
    for (int i = 0; i < ns.n; i++) {
        const char *nm = ns.name[i];
        if (strncmp(nm, "kernel", 6) && strncmp(nm, "initramfs", 9))
            continue;
        char path[96];
        k_snprintf(path, sizeof path, ESPB_SYS_DIR "/%s", nm);
        if (referenced(c, path))
            continue;
        if ((r = fat32_remove(fs, path, true)))
            return fat(rep, r);
        (*removed)++;
    }
    return fat(rep, fat32_barrier(fs));
}

static void step_cb(espb_step_fn step, void *arg, int s)
{
    if (step)
        step(arg, s);
}

/* ---- install -------------------------------------------------------------------- */

int espb_install(struct fat32 *fs, const struct espb_image *img, uint8_t *scratch, uint32_t scratch_len,
                 struct espb_report *rep)
{
    if (rep)
        memset(rep, 0, sizeof *rep);
    struct espb_conf c;
    memset(&c, 0, sizeof c);
    c.n = 1;
    gen_paths(&c.e[0], 1, img->version);
    static char text[ESPB_CONF_MAX];
    uint32_t tlen = espb_render(&c, text, sizeof text);
    if (!tlen)
        return ESPB_E_ARGS;
    int r;
    if ((r = fat32_mkdir_p(fs, "/EFI/BOOT")) || (r = fat32_mkdir_p(fs, "/boot/limine")) ||
        (r = fat32_mkdir_p(fs, ESPB_SYS_DIR)))
        return fat(rep, r);
    if ((r = fat32_write_file(fs, ESPB_EFI_PATH, img->efi, img->elen)) ||
        (r = fat32_write_file(fs, c.e[0].kernel, img->kernel, img->klen)) ||
        (r = fat32_write_file(fs, c.e[0].initrd, img->initrd, img->ilen)) || (r = fat32_barrier(fs)) ||
        (r = fat32_write_file(fs, ESPB_CONF_PATH, text, tlen)) || (r = fat32_barrier(fs)))
        return fat(rep, r);
    struct fat32 v;
    if ((r = fat32_mount(&v, &fs->dev)))
        return fat(rep, r);
    if ((r = read_back(&v, ESPB_EFI_PATH, img->efi, img->elen, scratch, scratch_len, rep)) ||
        (r = read_back(&v, c.e[0].kernel, img->kernel, img->klen, scratch, scratch_len, rep)) ||
        (r = read_back(&v, c.e[0].initrd, img->initrd, img->ilen, scratch, scratch_len, rep)) ||
        (r = read_back(&v, ESPB_CONF_PATH, (const uint8_t *)text, tlen, scratch, scratch_len, rep)))
        return r;
    if (rep)
        rep->new_gen = 1;
    return ESPB_OK;
}

/* ---- upgrade -------------------------------------------------------------------- */

int espb_upgrade(struct fat32 *fs, const struct espb_image *img, uint8_t *scratch, uint32_t scratch_len,
                 espb_step_fn step, void *arg, struct espb_report *rep)
{
    struct espb_report dummy;
    if (!rep)
        rep = &dummy;
    memset(rep, 0, sizeof *rep);
    if (scratch_len < fat32_map_bytes(fs))
        return ESPB_E_ARGS;
    struct espb_conf cur;
    int r = espb_read_conf(fs, &cur);
    if (r)
        return r;
    /* The current (default) entry must really be there: it becomes the
     * fallback. After a 2.3 rollback that is entry 2, not entry 1. */
    const struct espb_entry *now = &cur.e[cur.def];
    uint32_t sz;
    if (fat32_stat(fs, now->kernel, &sz, NULL, NULL) || !sz || fat32_stat(fs, now->initrd, &sz, NULL, NULL) || !sz)
        return ESPB_E_MISSING;
    rep->prev_gen = now->gen;
    str_copy(rep->prev_version, now->version, sizeof rep->prev_version);

    /* 1. Leftovers of an interrupted upgrade: unreferenced system files
     * (prune against the menu on disk), then clusters nothing references. */
    if ((r = fat32_mkdir_p(fs, ESPB_SYS_DIR)))
        return fat(rep, r);
    if ((r = prune(fs, &cur, &rep->removed_stale, rep)))
        return r;
    if ((r = fat32_reclaim(fs, scratch, scratch_len, &rep->reclaimed)))
        return fat(rep, r);
    step_cb(step, arg, ESPB_STEP_CLEAN);

    /* 2. The new generation, under names the menu does not use. */
    uint32_t gen = espb_next_gen(&cur);
    struct espb_conf next;
    memset(&next, 0, sizeof next);
    next.n = 2;
    gen_paths(&next.e[0], gen, img->version);
    next.e[1] = *now;
    rep->new_gen = gen;
    if ((r = fat32_write_file(fs, next.e[0].kernel, img->kernel, img->klen)) || (r = fat32_barrier(fs)))
        return fat(rep, r);
    if ((r = read_back(fs, next.e[0].kernel, img->kernel, img->klen, scratch, scratch_len, rep)))
        return r;
    step_cb(step, arg, ESPB_STEP_KERNEL);
    if ((r = fat32_write_file(fs, next.e[0].initrd, img->initrd, img->ilen)) || (r = fat32_barrier(fs)))
        return fat(rep, r);
    if ((r = read_back(fs, next.e[0].initrd, img->initrd, img->ilen, scratch, scratch_len, rep)))
        return r;
    step_cb(step, arg, ESPB_STEP_INITRD);

    /* 3. Commit: the menu switches in one directory-sector write. */
    static char text[ESPB_CONF_MAX];
    uint32_t tlen = espb_render(&next, text, sizeof text);
    if (!tlen)
        return ESPB_E_ARGS;
    if ((r = fat32_replace_file(fs, ESPB_CONF_PATH, text, tlen)))
        return fat(rep, r);
    step_cb(step, arg, ESPB_STEP_COMMIT);

    /* 4. The loader (either the old or the new one boots both entries). */
    if ((r = fat32_mkdir_p(fs, "/EFI/BOOT")) || (r = fat32_replace_file(fs, ESPB_EFI_PATH, img->efi, img->elen)))
        return fat(rep, r);
    step_cb(step, arg, ESPB_STEP_LOADER);

    /* 5. Generations the new menu no longer names. */
    if ((r = prune(fs, &next, &rep->removed_old, rep)))
        return r;
    step_cb(step, arg, ESPB_STEP_PRUNE);

    /* 6. Verify through a fresh mount. */
    struct fat32 v;
    struct espb_conf back;
    if ((r = fat32_mount(&v, &fs->dev)))
        return fat(rep, r);
    if ((r = espb_read_conf(&v, &back)))
        return r;
    if (back.n != 2 || back.def != 0 || back.e[0].gen != gen || strcmp(back.e[0].kernel, next.e[0].kernel) ||
        strcmp(back.e[1].kernel, now->kernel) || strcmp(back.e[1].initrd, now->initrd))
        return ESPB_E_VERIFY;
    if ((r = read_back(&v, next.e[0].kernel, img->kernel, img->klen, scratch, scratch_len, rep)) ||
        (r = read_back(&v, next.e[0].initrd, img->initrd, img->ilen, scratch, scratch_len, rep)) ||
        (r = read_back(&v, ESPB_EFI_PATH, img->efi, img->elen, scratch, scratch_len, rep)))
        return r;
    if (fat32_stat(&v, now->kernel, &sz, NULL, NULL) || !sz || fat32_stat(&v, now->initrd, &sz, NULL, NULL) || !sz)
        return ESPB_E_MISSING;
    step_cb(step, arg, ESPB_STEP_VERIFY);
    return ESPB_OK;
}
