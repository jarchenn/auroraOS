/* Boot-state record: encoding, boot counting, commands (fs/bootstate.h).
 * Portable. */
#include "fs/bootstate.h"
#include "lib.h"

struct PACKED bs_disk {
    char magic[8];
    uint32_t version;
    uint32_t crc; /* CRC-32 of the 512-byte sector with this field zero */
    struct bootstate s;
};
_Static_assert(sizeof(struct bs_disk) <= 512, "boot-state record exceeds a sector");

void bs_encode(const struct bootstate *s, uint8_t sec[512])
{
    struct bs_disk d;
    memset(sec, 0, 512);
    memset(&d, 0, sizeof d);
    memcpy(d.magic, BS_MAGIC, 8);
    d.version = 1;
    d.s = *s;
    d.s.trial_version[sizeof d.s.trial_version - 1] = 0;
    d.s.good_version[sizeof d.s.good_version - 1] = 0;
    memcpy(sec, &d, sizeof d);
    uint32_t crc = crc32(sec, 512);
    memcpy(sec + 12, &crc, 4);
}

static bool all_zero(const uint8_t *p)
{
    for (int i = 0; i < 512; i++)
        if (p[i])
            return false;
    return true;
}

/* 1 = valid, 0 = all zero, -1 = something else */
static int decode(const uint8_t sec[512], struct bootstate *out)
{
    if (all_zero(sec))
        return 0;
    struct bs_disk d;
    memcpy(&d, sec, sizeof d);
    if (memcmp(d.magic, BS_MAGIC, 8))
        return -1;
    uint8_t tmp[512];
    memcpy(tmp, sec, 512);
    memset(tmp + 12, 0, 4);
    if (d.version != 1 || crc32(tmp, 512) != d.crc)
        return 2; /* ours, but torn or damaged: ignore this copy */
    *out = d.s;
    out->trial_version[sizeof out->trial_version - 1] = 0;
    out->good_version[sizeof out->good_version - 1] = 0;
    return 1;
}

int bs_load(const uint8_t a[512], const uint8_t b[512], struct bootstate *out, int *slot)
{
    struct bootstate sa, sb;
    int ra = decode(a, &sa), rb = decode(b, &sb);
    memset(out, 0, sizeof *out);
    *slot = 0;
    if (ra < 0 || rb < 0)
        return BS_LOAD_FOREIGN;
    bool va = ra == 1, vb = rb == 1;
    if (va && (!vb || sa.seq >= sb.seq)) {
        *out = sa;
        *slot = 1;
    } else if (vb) {
        *out = sb;
        *slot = 0;
    } else if (ra == 0 && rb == 0) {
        return BS_LOAD_EMPTY;
    }
    /* both copies damaged (state stays zero): treat as empty but ours */
    return BS_LOAD_OK;
}

int bs_on_boot(struct bootstate *s, uint32_t booted_gen)
{
    if (s->state != BS_TRIAL || !booted_gen || booted_gen != s->trial_gen)
        return BS_ACT_NONE;
    if (s->failures >= BS_MAX_FAILURES)
        return BS_ACT_ROLLBACK;
    s->failures++;
    return BS_ACT_TRIAL;
}

void bs_rolled_back(struct bootstate *s)
{
    s->state = BS_ROLLED_BACK;
    s->failed_release = s->trial_release;
    s->notice = 1;
    s->rollbacks++;
}

static bool arg(const char *cmd, size_t n, const char *key, char *out, size_t cap)
{
    size_t kl = strlen(key);
    for (size_t i = 0; i + kl < n; i++) {
        if ((i == 0 || cmd[i - 1] == ' ') && !memcmp(cmd + i, key, kl) && cmd[i + kl] == '=') {
            size_t j = i + kl + 1, k = 0;
            while (j < n && cmd[j] != ' ' && cmd[j] != '\n') {
                char c = cmd[j++];
                if (c <= ' ' || c > '~' || k + 1 >= cap)
                    return false;
                out[k++] = c;
            }
            out[k] = 0;
            return k > 0;
        }
    }
    return false;
}

static bool num(const char *cmd, size_t n, const char *key, uint64_t max, uint64_t *v)
{
    char t[24];
    if (!arg(cmd, n, key, t, sizeof t))
        return false;
    uint64_t x = 0;
    for (const char *p = t; *p; p++) {
        if (*p < '0' || *p > '9' || x > (max - (uint64_t)(*p - '0')) / 10)
            return false;
        x = x * 10 + (uint64_t)(*p - '0');
    }
    *v = x;
    return true;
}

static bool is(const char *cmd, size_t n, const char *w)
{
    size_t l = strlen(w);
    return n == l && !memcmp(cmd, w, l);
}

int bs_command(struct bootstate *s, const char *cmd, size_t n, uint32_t booted_gen)
{
    while (n && (cmd[n - 1] == '\n' || cmd[n - 1] == ' '))
        n--;
    if (is(cmd, n, "ok")) {
        if (s->state != BS_TRIAL || !booted_gen || booted_gen != s->trial_gen)
            return 0; /* nothing on trial in this boot: no change */
        s->state = BS_GOOD;
        s->good_gen = s->trial_gen;
        s->good_release = s->trial_release;
        str_copy(s->good_version, s->trial_version, sizeof s->good_version);
        s->failures = 0;
        if (s->trial_release > s->floor_release)
            s->floor_release = s->trial_release;
        return 0;
    }
    if (is(cmd, n, "ack")) {
        s->notice = 0;
        return 0;
    }
    uint64_t a, b, c, d;
    if (n > 5 && !memcmp(cmd, "feed ", 5)) {
        if (!num(cmd, n, "serial", UINT64_MAX >> 1, &a) || a < s->feed_serial)
            return -1;
        s->feed_serial = a;
        return 0;
    }
    if (n > 6 && !memcmp(cmd, "trial ", 6)) {
        char v1[40], v2[40];
        if (!num(cmd, n, "gen", UINT32_MAX, &a) || !num(cmd, n, "release", UINT32_MAX, &b) ||
            !num(cmd, n, "good", UINT32_MAX, &c) || !num(cmd, n, "good_release", UINT32_MAX, &d) ||
            !arg(cmd, n, "version", v1, sizeof v1) || !arg(cmd, n, "good_version", v2, sizeof v2))
            return -1;
        /* the fallback is the system running now, and the new one is newer */
        if (!a || a == c || c != booted_gen || !booted_gen)
            return -1;
        s->state = BS_TRIAL;
        s->trial_gen = (uint32_t)a;
        s->trial_release = (uint32_t)b;
        s->good_gen = (uint32_t)c;
        s->good_release = (uint32_t)d;
        str_copy(s->trial_version, v1, sizeof s->trial_version);
        str_copy(s->good_version, v2, sizeof s->good_version);
        s->failures = 0;
        s->notice = 0;
        return 0;
    }
    return -1;
}

const char *bs_state_name(uint32_t state)
{
    switch (state) {
    case BS_GOOD: return "good";
    case BS_TRIAL: return "trial";
    case BS_ROLLED_BACK: return "rolled-back";
    }
    return "none";
}

size_t bs_format(const struct bootstate *s, bool area, uint32_t booted_gen, char *out, size_t cap)
{
    int n = k_snprintf(out, cap,
                       "area=%s\nbooted_gen=%u\nstate=%s\ntrial_gen=%u\ntrial_release=%u\ntrial_version=%s\n"
                       "good_gen=%u\ngood_release=%u\ngood_version=%s\nfailures=%u\nmax_failures=%u\n"
                       "floor_release=%u\nfailed_release=%u\nrollbacks=%u\nnotice=%u\nfeed_serial=%llu\nseq=%llu\n",
                       area ? "yes" : "none", booted_gen, bs_state_name(s->state), s->trial_gen, s->trial_release,
                       s->trial_version[0] ? s->trial_version : "-", s->good_gen, s->good_release,
                       s->good_version[0] ? s->good_version : "-", s->failures, BS_MAX_FAILURES, s->floor_release,
                       s->failed_release, s->rollbacks, s->notice, (unsigned long long)s->feed_serial,
                       (unsigned long long)s->seq);
    return n < 0 ? 0 : (size_t)n >= cap ? cap - 1 : (size_t)n;
}
