/* The signed release feed: parser, SSHSIG verification, freshness and
 * anti-rollback rules (feed.h). Everything here handles untrusted bytes. */
#include "feed.h"
#include "ed25519.h"
#include <string.h>

const char *feed_strerror(int e)
{
    switch (e) {
    case FEED_OK: return "ok";
    case FEED_E_FORMAT: return "malformed feed";
    case FEED_E_SIGFORMAT: return "malformed signature";
    case FEED_E_BADSIG: return "bad signature";
    case FEED_E_WRONGKEY: return "signed by an untrusted key";
    case FEED_E_NAMESPACE: return "signature is for another purpose";
    case FEED_E_REPLAY: return "older than a feed already seen (replay)";
    case FEED_E_EXPIRED: return "feed expired";
    case FEED_E_FUTURE: return "feed issued in the future";
    case FEED_E_VALIDITY: return "feed validity too long";
    case FEED_E_DOWNGRADE: return "older than the installed release (downgrade)";
    case FEED_E_UPTODATE: return "up to date";
    case FEED_E_ROLLEDBACK: return "this release was rolled back on this machine";
    case FEED_E_CLOCK: return "the clock is not set";
    case FEED_E_KEY: return "no usable trusted key";
    }
    return "error";
}

/* ---- feed text ------------------------------------------------------------------- */

struct cursor {
    const char *p, *end;
};

/* The next line without its LF; false at the end or on a CR/NUL/control. */
static bool next_line(struct cursor *c, const char **line, size_t *n)
{
    if (c->p >= c->end)
        return false;
    const char *s = c->p;
    while (c->p < c->end && *c->p != '\n') {
        unsigned char ch = (unsigned char)*c->p;
        if (ch < 0x20 || ch > 0x7e)
            return false;
        c->p++;
    }
    if (c->p >= c->end)
        return false; /* every line, the last included, ends with LF */
    *line = s;
    *n = (size_t)(c->p - s);
    c->p++;
    return true;
}

/* Splits off the next space-separated word (single spaces only). */
static bool word(const char **s, size_t *n, const char **w, size_t *wl)
{
    if (!*n || **s == ' ')
        return false;
    size_t i = 0;
    while (i < *n && (*s)[i] != ' ')
        i++;
    *w = *s;
    *wl = i;
    if (i < *n) {
        i++; /* the separator */
        if (i == *n)
            return false; /* trailing space */
    }
    *s += i;
    *n -= i;
    return true;
}

static bool eq(const char *w, size_t wl, const char *lit) { return wl == strlen(lit) && !memcmp(w, lit, wl); }

static bool num(const char *w, size_t wl, uint64_t max, uint64_t *out)
{
    if (!wl || wl > 20 || (wl > 1 && w[0] == '0'))
        return false;
    uint64_t v = 0;
    for (size_t i = 0; i < wl; i++) {
        if (w[i] < '0' || w[i] > '9')
            return false;
        uint64_t d = (uint64_t)(w[i] - '0');
        if (v > (max - d) / 10)
            return false;
        v = v * 10 + d;
    }
    *out = v;
    return true;
}

static bool token(const char *w, size_t wl, char *out, size_t cap)
{
    if (!wl || wl >= cap)
        return false;
    for (size_t i = 0; i < wl; i++) {
        char ch = w[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '.' ||
              ch == '+' || ch == '-' || ch == '_'))
            return false;
    }
    memcpy(out, w, wl);
    out[wl] = 0;
    return true;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1; /* lower case only: one spelling per hash */
}

static bool url_ok(const char *w, size_t wl, char *out, size_t cap)
{
    if (wl < 9 || wl >= cap || memcmp(w, "https://", 8) || w[8] == '/')
        return false;
    for (size_t i = 0; i < wl; i++)
        if (w[i] == '"' || w[i] == '\\' || w[i] == '<' || w[i] == '>' || w[i] == '`' || w[i] == '#')
            return false;
    memcpy(out, w, wl);
    out[wl] = 0;
    return true;
}

/* "key value" with exactly one value word. */
static bool keyed(struct cursor *c, const char *key, const char **v, size_t *vl)
{
    const char *line, *k;
    size_t n, kl;
    if (!next_line(c, &line, &n) || !word(&line, &n, &k, &kl) || !eq(k, kl, key) || !word(&line, &n, v, vl) || n)
        return false;
    return true;
}

int feed_parse(const char *text, size_t len, struct feed *out)
{
    static const char *const names[FEED_NFILES] = { "kernel", "initramfs", "loader" };
    memset(out, 0, sizeof *out);
    if (!text || len == 0 || len > FEED_MAX)
        return FEED_E_FORMAT;
    struct cursor c = { text, text + len };
    const char *v;
    size_t vl;
    uint64_t x;
    if (!keyed(&c, "aurora-update-feed", &v, &vl) || !eq(v, vl, "1"))
        return FEED_E_FORMAT;
    if (!keyed(&c, "channel", &v, &vl) || !token(v, vl, out->channel, sizeof out->channel))
        return FEED_E_FORMAT;
    if (!keyed(&c, "serial", &v, &vl) || !num(v, vl, UINT64_MAX >> 1, &out->serial))
        return FEED_E_FORMAT;
    if (!keyed(&c, "issued", &v, &vl) || !num(v, vl, (uint64_t)1 << 40, &x))
        return FEED_E_FORMAT;
    out->issued = (int64_t)x;
    if (!keyed(&c, "expires", &v, &vl) || !num(v, vl, (uint64_t)1 << 40, &x))
        return FEED_E_FORMAT;
    out->expires = (int64_t)x;
    if (!keyed(&c, "release", &v, &vl) || !num(v, vl, UINT32_MAX, &x) || !x)
        return FEED_E_FORMAT;
    out->release = (uint32_t)x;
    if (!keyed(&c, "version", &v, &vl) || !token(v, vl, out->version, sizeof out->version))
        return FEED_E_FORMAT;
    for (int i = 0; i < FEED_NFILES; i++) {
        const char *line, *w;
        size_t n, wl;
        struct feed_file *f = &out->f[i];
        if (!next_line(&c, &line, &n) || !word(&line, &n, &w, &wl) || !eq(w, wl, "file") ||
            !word(&line, &n, &w, &wl) || !eq(w, wl, names[i]))
            return FEED_E_FORMAT;
        if (!word(&line, &n, &w, &wl) || !num(w, wl, FEED_MAX_FILE, &x) || !x)
            return FEED_E_FORMAT;
        f->size = (uint32_t)x;
        if (!word(&line, &n, &w, &wl) || wl != 64)
            return FEED_E_FORMAT;
        for (int k = 0; k < 32; k++) {
            int hi = hexval(w[2 * k]), lo = hexval(w[2 * k + 1]);
            if (hi < 0 || lo < 0)
                return FEED_E_FORMAT;
            f->sha256[k] = (uint8_t)(hi << 4 | lo);
        }
        if (!word(&line, &n, &w, &wl) || n || !url_ok(w, wl, f->url, sizeof f->url))
            return FEED_E_FORMAT;
    }
    if (c.p != c.end)
        return FEED_E_FORMAT; /* nothing may follow */
    return FEED_OK;
}

/* ---- base64, SSH wire strings ------------------------------------------------------ */

static int b64val(char c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    if (c == '+')
        return 62;
    if (c == '/')
        return 63;
    return -1;
}

long feed_b64decode(const char *in, size_t len, uint8_t *out, size_t cap)
{
    uint32_t acc = 0;
    int bits = 0, pad = 0;
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        char ch = in[i];
        if (ch == '\n' || ch == '\r' || ch == ' ' || ch == '\t')
            continue;
        if (ch == '=') {
            pad++;
            continue;
        }
        int v = b64val(ch);
        if (v < 0 || pad)
            return -1; /* data after padding */
        acc = acc << 6 | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n >= cap)
                return -1;
            out[n++] = (uint8_t)(acc >> bits);
        }
    }
    if (pad > 2 || bits >= 6 || (acc & ((1u << bits) - 1)))
        return -1;
    return (long)n;
}

struct wire {
    const uint8_t *p;
    size_t n;
};

static bool wstr(struct wire *w, const uint8_t **s, uint32_t *len)
{
    if (w->n < 4)
        return false;
    uint32_t l = (uint32_t)w->p[0] << 24 | (uint32_t)w->p[1] << 16 | (uint32_t)w->p[2] << 8 | w->p[3];
    if (l > w->n - 4)
        return false;
    *s = w->p + 4;
    *len = l;
    w->p += 4 + l;
    w->n -= 4 + l;
    return true;
}

static bool wlit(const uint8_t *s, uint32_t len, const char *lit) { return len == strlen(lit) && !memcmp(s, lit, len); }

/* An "ssh-ed25519" public-key blob. */
static bool ed_blob(const uint8_t *b, uint32_t len, uint8_t pk[32])
{
    struct wire w = { b, len };
    const uint8_t *s;
    uint32_t l;
    if (!wstr(&w, &s, &l) || !wlit(s, l, "ssh-ed25519") || !wstr(&w, &s, &l) || l != 32 || w.n)
        return false;
    memcpy(pk, s, 32);
    return true;
}

int feed_parse_pubkey(const char *line, size_t len, uint8_t pk[32])
{
    if (len < 12 || memcmp(line, "ssh-ed25519 ", 12))
        return -1;
    size_t i = 12, j = 12;
    while (j < len && line[j] != ' ' && line[j] != '\n' && line[j] != '\r')
        j++;
    uint8_t blob[64];
    long n = feed_b64decode(line + i, j - i, blob, sizeof blob);
    return n > 0 && ed_blob(blob, (uint32_t)n, pk) ? 0 : -1;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

#define ARMOR_BEGIN "-----BEGIN SSH SIGNATURE-----"
#define ARMOR_END "-----END SSH SIGNATURE-----"

int feed_sshsig_verify(const char *sig, size_t siglen, const char *ns, const uint8_t *msg, size_t mlen,
                       const uint8_t pk[32])
{
    static const size_t bl = sizeof ARMOR_BEGIN - 1, el = sizeof ARMOR_END - 1;
    if (!sig || siglen > FEED_SIG_MAX || siglen < bl + el + 2 || memcmp(sig, ARMOR_BEGIN, bl) || sig[bl] != '\n')
        return FEED_E_SIGFORMAT;
    size_t end = siglen;
    while (end && (sig[end - 1] == '\n' || sig[end - 1] == '\r'))
        end--;
    if (end < bl + 1 + el || memcmp(sig + end - el, ARMOR_END, el))
        return FEED_E_SIGFORMAT;
    uint8_t blob[FEED_SIG_MAX];
    long n = feed_b64decode(sig + bl + 1, end - el - bl - 1, blob, sizeof blob);
    if (n < 10 || memcmp(blob, "SSHSIG", 6))
        return FEED_E_SIGFORMAT;
    struct wire w = { blob + 10, (size_t)n - 10 };
    if (blob[6] || blob[7] || blob[8] || blob[9] != 1) /* version 1 */
        return FEED_E_SIGFORMAT;
    const uint8_t *pub, *nsp, *res, *halg, *sg, *s;
    uint32_t publ, nsl, resl, halgl, sgl, l;
    uint8_t signer[32];
    if (!wstr(&w, &pub, &publ) || !wstr(&w, &nsp, &nsl) || !wstr(&w, &res, &resl) || !wstr(&w, &halg, &halgl) ||
        !wstr(&w, &sg, &sgl) || w.n)
        return FEED_E_SIGFORMAT;
    if (!ed_blob(pub, publ, signer))
        return FEED_E_SIGFORMAT;
    if (!wlit(halg, halgl, "sha512"))
        return FEED_E_SIGFORMAT;
    struct wire sw = { sg, sgl };
    if (!wstr(&sw, &s, &l) || !wlit(s, l, "ssh-ed25519") || !wstr(&sw, &s, &l) || l != 64 || sw.n)
        return FEED_E_SIGFORMAT;
    if (memcmp(signer, pk, 32))
        return FEED_E_WRONGKEY;
    if (!wlit(nsp, nsl, ns))
        return FEED_E_NAMESPACE;
    /* signed data: "SSHSIG" || string ns || string reserved || string "sha512" || string H(msg) */
    uint8_t h[64];
    sha512(msg, mlen, h);
    uint8_t tbs[512];
    size_t tn;
    if ((size_t)6 + 4 + nsl + 4 + resl + 4 + 6 + 4 + 64 > sizeof tbs)
        return FEED_E_SIGFORMAT;
    memcpy(tbs, "SSHSIG", 6);
    tn = 6;
    put32(tbs + tn, nsl);
    memcpy(tbs + tn + 4, nsp, nsl);
    tn += 4 + nsl;
    put32(tbs + tn, resl);
    memcpy(tbs + tn + 4, res, resl);
    tn += 4 + resl;
    put32(tbs + tn, 6);
    memcpy(tbs + tn + 4, "sha512", 6);
    tn += 10;
    put32(tbs + tn, 64);
    memcpy(tbs + tn + 4, h, 64);
    tn += 68;
    return ed25519_verify(s, tbs, tn, pk) ? FEED_OK : FEED_E_BADSIG;
}

int feed_verify(const char *text, size_t len, const char *sig, size_t siglen, const uint8_t pk[32], struct feed *out)
{
    memset(out, 0, sizeof *out);
    if (len > FEED_MAX)
        return FEED_E_FORMAT;
    int r = feed_sshsig_verify(sig, siglen, FEED_NAMESPACE, (const uint8_t *)text, len, pk);
    if (r)
        return r;
    return feed_parse(text, len, out);
}

/* 2026-01-01T00:00:00Z: an RTC before this is not set. */
#define CLOCK_MIN 1767225600

int feed_check(const struct feed *f, const struct feed_policy *p)
{
    if (p->now < CLOCK_MIN)
        return FEED_E_CLOCK;
    if (f->serial < p->last_serial)
        return FEED_E_REPLAY;
    if (f->expires <= f->issued || f->expires - f->issued > FEED_MAX_VALIDITY)
        return FEED_E_VALIDITY;
    if (p->now >= f->expires)
        return FEED_E_EXPIRED;
    if (f->issued > p->now + FEED_MAX_SKEW)
        return FEED_E_FUTURE;
    if (p->failed_release && f->release == p->failed_release)
        return FEED_E_ROLLEDBACK;
    if (f->release < p->running_release || f->release < p->floor_release)
        return FEED_E_DOWNGRADE;
    if (f->release == p->running_release)
        return FEED_E_UPTODATE;
    return FEED_OK;
}
