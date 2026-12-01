/* update: signed system updates (2.3; docs/updates.md, D-2.3-1..9).
 *
 *   update [status]          what runs, what the boot menu holds, the trial
 *   update check [--feed URL] [--connect IP]
 *                            fetches the signed feed over HTTPS, verifies it
 *                            with the built-in release key, checks freshness
 *                            and anti-rollback; remembers an accepted feed
 *   update download          fetches the files the feed names over HTTPS into
 *                            /boot/update on the ESP; resumes a partial file (HTTP Range);
 *                            every file must match the feed's size and SHA-256
 *   update install [--stop-after=N]
 *                            verifies everything again, puts the new system
 *                            on trial (/dev/bootstate) and installs it with
 *                            the 1.0e upgrade path on this machine's ESP; the
 *                            running system stays as entry 2 ("previous")
 *
 * Trust: /system/etc/update/trusted.pub (the release key; test builds: the
 * public test key, D-2.3-4). TLS: /system/etc/update/ca.pem if present
 * (test builds: the test CA), else the system CA bundle. The feed's
 * signature is what makes an update trusted; TLS only keeps it private and
 * the download honest about where it came from. --connect dials another
 * address while the certificate must still match the URL's host (tests).
 *
 * Writes only: the ESP of the boot disk (through fs/espboot.c), the boot-
 * state record (through the kernel's /dev/bootstate) and /tmp/update (the feed).
 * Never /home. download and install need root. */
#include <aurora.h>
#include <aurora09.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "bearssl.h"
#include "feed.h"
#include "fs/espboot.h"
#include "fs/fat32.h"

#ifndef AURORA_RELEASE
#define AURORA_RELEASE 0
#endif

#define ETC "/system/etc/update"
#define DIR_ "/tmp/update"
static const char *const fnames[FEED_NFILES] = { "kernel", "initramfs", "loader" };

static char connect_ip[64];
static int stop_after = -1;

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("update: ", stdout);
    vprintf(fmt, ap);
    fputc('\n', stdout);
    va_end(ap);
    fflush(stdout);
}

/* ---- small file helpers -------------------------------------------------------- */

static long read_file(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    size_t n = 0;
    for (;;) {
        ssize_t r = read(fd, buf + n, cap - n);
        if (r <= 0)
            break;
        n += (size_t)r;
        if (n == cap)
            break;
    }
    close(fd);
    return (long)n;
}

static int write_file(const char *path, const void *data, size_t len)
{
    char tmp[96];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || write(fd, data, len) != (ssize_t)len) {
        if (fd >= 0)
            close(fd);
        return -1;
    }
    close(fd);
    return rename(tmp, path);
}

/* /dev/bootstate (kernel, core/bootcount.c): key=value lines. */
static char bstext[1024];

static bool bs_read(void)
{
    long n = read_file("/dev/bootstate", bstext, sizeof bstext - 1);
    bstext[n > 0 ? n : 0] = 0;
    return n > 0;
}

static const char *bs_get(const char *key)
{
    static char v[64];
    size_t kl = strlen(key);
    v[0] = 0;
    for (const char *p = bstext; *p;) {
        if (!strncmp(p, key, kl) && p[kl] == '=') {
            size_t n = strcspn(p + kl + 1, "\n");
            if (n >= sizeof v)
                n = sizeof v - 1;
            memcpy(v, p + kl + 1, n);
            v[n] = 0;
            break;
        }
        const char *nl = strchr(p, '\n');
        if (!nl)
            break;
        p = nl + 1;
    }
    return v;
}

static unsigned long long bs_num(const char *key) { return strtoull(bs_get(key), NULL, 10); }

static int bs_command(const char *cmd)
{
    int fd = open("/dev/bootstate", O_WRONLY);
    if (fd < 0)
        return -1;
    int r = write(fd, cmd, strlen(cmd)) == (ssize_t)strlen(cmd) ? 0 : -1;
    close(fd);
    return r;
}

/* ---- HTTPS (BearSSL; the trust-anchor loader is the 0.9g https client's) ------- */

struct anchor_dn {
    uint8_t *buf;
    size_t len, cap;
};

static void dn_append(void *ctx, const void *buf, size_t len)
{
    struct anchor_dn *d = ctx;
    if (d->len + len > d->cap) {
        size_t nc = d->cap ? d->cap * 2 : 128;
        while (nc < d->len + len)
            nc *= 2;
        d->buf = realloc(d->buf, nc);
        d->cap = nc;
    }
    memcpy(d->buf + d->len, buf, len);
    d->len += len;
}

static br_x509_trust_anchor *anchors;
static size_t anchor_count;

static void add_anchor(const uint8_t *cert, size_t len)
{
    br_x509_decoder_context dc;
    struct anchor_dn dn = { 0, 0, 0 };
    br_x509_decoder_init(&dc, dn_append, &dn);
    br_x509_decoder_push(&dc, cert, len);
    const br_x509_pkey *pk = br_x509_decoder_get_pkey(&dc);
    if (!pk || br_x509_decoder_last_error(&dc) != 0) {
        free(dn.buf);
        return;
    }
    br_x509_trust_anchor ta;
    memset(&ta, 0, sizeof ta);
    ta.dn.data = dn.buf;
    ta.dn.len = dn.len;
    ta.flags = br_x509_decoder_isCA(&dc) ? BR_X509_TA_CA : 0;
    ta.pkey.key_type = pk->key_type;
    if (pk->key_type == BR_KEYTYPE_RSA) {
        ta.pkey.key.rsa.nlen = pk->key.rsa.nlen;
        ta.pkey.key.rsa.elen = pk->key.rsa.elen;
        ta.pkey.key.rsa.n = malloc(pk->key.rsa.nlen);
        ta.pkey.key.rsa.e = malloc(pk->key.rsa.elen);
        memcpy(ta.pkey.key.rsa.n, pk->key.rsa.n, pk->key.rsa.nlen);
        memcpy(ta.pkey.key.rsa.e, pk->key.rsa.e, pk->key.rsa.elen);
    } else if (pk->key_type == BR_KEYTYPE_EC) {
        ta.pkey.key.ec.curve = pk->key.ec.curve;
        ta.pkey.key.ec.qlen = pk->key.ec.qlen;
        ta.pkey.key.ec.q = malloc(pk->key.ec.qlen);
        memcpy(ta.pkey.key.ec.q, pk->key.ec.q, pk->key.ec.qlen);
    } else {
        free(dn.buf);
        return;
    }
    anchors = realloc(anchors, (anchor_count + 1) * sizeof *anchors);
    anchors[anchor_count++] = ta;
}

static struct {
    uint8_t *buf;
    size_t len, cap;
} der;

static void der_append(void *ctx, const void *buf, size_t len)
{
    (void)ctx;
    if (der.len + len > der.cap) {
        size_t nc = der.cap ? der.cap * 2 : 4096;
        while (nc < der.len + len)
            nc *= 2;
        der.buf = realloc(der.buf, nc);
        der.cap = nc;
    }
    memcpy(der.buf + der.len, buf, len);
    der.len += len;
}

static size_t load_ca(const char *path)
{
    static char pem[1 << 20];
    long n = read_file(path, pem, sizeof pem);
    if (n <= 0)
        return 0;
    br_pem_decoder_context pc;
    br_pem_decoder_init(&pc);
    bool in_cert = false;
    size_t off = 0;
    while (off < (size_t)n) {
        off += br_pem_decoder_push(&pc, pem + off, (size_t)n - off);
        int ev = br_pem_decoder_event(&pc);
        if (ev == BR_PEM_BEGIN_OBJ) {
            in_cert = strstr(br_pem_decoder_name(&pc), "CERTIFICATE") != NULL;
            der.len = 0;
            br_pem_decoder_setdest(&pc, der_append, NULL);
        } else if (ev == BR_PEM_END_OBJ) {
            if (in_cert && der.len)
                add_anchor(der.buf, der.len);
            in_cert = false;
        } else if (ev == BR_PEM_ERROR) {
            break;
        }
    }
    return anchor_count;
}

static int g_sock = -1;

static int sock_read(void *ctx, unsigned char *buf, size_t len)
{
    (void)ctx;
    for (;;) {
        long r = aurora_recv(g_sock, buf, len, 20000);
        if (r > 0)
            return (int)r;
        if (r < 0 && errno == EINTR)
            continue;
        return -1;
    }
}

static int sock_write(void *ctx, const unsigned char *buf, size_t len)
{
    (void)ctx;
    long r = aurora_send(g_sock, buf, len);
    return r <= 0 ? -1 : (int)r;
}

static unsigned char iobuf[BR_SSL_BUFSIZE_BIDI];
static br_ssl_client_context sc;
static br_x509_minimal_context xc;
static br_sslio_context ioc;

/* An HTTPS GET of url (from byte `from` if > 0). On success the headers have
 * been read: *status, *length (body bytes to come, -1 unknown) and
 * *range_start (the 206 response's first byte). Read the body with
 * body_read(). */
static int https_open(const char *url, long from, int *status, long *length, long *range_start, char *why,
                      size_t whycap)
{
    char host[128], path[256];
    if (strncmp(url, "https://", 8)) {
        snprintf(why, whycap, "not an https URL");
        return -1;
    }
    const char *h = url + 8, *slash = strchr(h, '/');
    size_t hl = slash ? (size_t)(slash - h) : strlen(h);
    if (!hl || hl >= sizeof host) {
        snprintf(why, whycap, "bad URL");
        return -1;
    }
    memcpy(host, h, hl);
    host[hl] = 0;
    snprintf(path, sizeof path, "%s", slash ? slash : "/");
    uint16_t port = 443;
    char *colon = strchr(host, ':');
    if (colon) {
        *colon = 0;
        port = (uint16_t)atol(colon + 1);
    }
    if (!anchor_count) {
        const char *ca = access(ETC "/ca.pem", R_OK) == 0 ? ETC "/ca.pem" : "/system/etc/cacert.pem";
        if (!load_ca(ca)) {
            snprintf(why, whycap, "no trust anchors in %s", ca);
            return -1;
        }
    }
    uint32_t ip;
    if (aurora_resolve(connect_ip[0] ? connect_ip : host, &ip, 5000)) {
        snprintf(why, whycap, "%s: name not found", host);
        return -1;
    }
    g_sock = aurora_socket(AURORA_SOCK_TCP);
    if (g_sock < 0 || aurora_connect(g_sock, ip, port, 10000)) {
        snprintf(why, whycap, "connect %s:%u: %s", host, port, strerror(errno));
        if (g_sock >= 0)
            close(g_sock);
        g_sock = -1;
        return -1;
    }
    br_ssl_client_init_full(&sc, &xc, anchors, anchor_count);
    uint8_t seed[32];
    aurora_getrandom(seed, sizeof seed, 0);
    br_ssl_engine_inject_entropy(&sc.eng, seed, sizeof seed);
    br_ssl_engine_set_buffer(&sc.eng, iobuf, sizeof iobuf, 1);
    br_ssl_client_reset(&sc, host, 0);
    br_sslio_init(&ioc, &sc.eng, sock_read, NULL, sock_write, NULL);
    char req[700], range[48] = "";
    if (from > 0)
        snprintf(range, sizeof range, "Range: bytes=%ld-\r\n", from);
    int rl = snprintf(req, sizeof req,
                      "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: aurora-update/%s\r\n%sConnection: close\r\n\r\n",
                      path, host, AURORA_VERSION, range);
    if (br_sslio_write_all(&ioc, req, (size_t)rl) || br_sslio_flush(&ioc)) {
        int e = br_ssl_engine_last_error(&sc.eng);
        snprintf(why, whycap, "TLS handshake with %s failed (%s, BearSSL error %d)", host,
                 e == BR_ERR_X509_NOT_TRUSTED ? "certificate not trusted" :
                 e == BR_ERR_X509_EXPIRED ? "certificate expired" :
                 e == BR_ERR_X509_BAD_SERVER_NAME ? "certificate for another name" : "TLS error", e);
        close(g_sock);
        g_sock = -1;
        return -1;
    }
    /* headers */
    char hdr[4096];
    size_t n = 0;
    while (n < sizeof hdr - 1) {
        if (br_sslio_read(&ioc, hdr + n, 1) != 1)
            break;
        n++;
        if (n >= 4 && !memcmp(hdr + n - 4, "\r\n\r\n", 4))
            break;
    }
    hdr[n] = 0;
    if (n < 12 || strncmp(hdr, "HTTP/1.", 7) || !strstr(hdr, "\r\n\r\n")) {
        snprintf(why, whycap, "no HTTP response from %s", host);
        close(g_sock);
        g_sock = -1;
        return -1;
    }
    *status = atoi(hdr + 9);
    *length = -1;
    *range_start = 0;
    for (char *l = strstr(hdr, "\r\n"); l && l[2] != '\r'; l = strstr(l + 2, "\r\n")) {
        char *k = l + 2;
        if (!strncasecmp(k, "Content-Length:", 15))
            *length = atol(k + 15);
        else if (!strncasecmp(k, "Content-Range:", 14)) {
            char *b = strstr(k, "bytes ");
            if (b)
                *range_start = atol(b + 6);
        } else if (!strncasecmp(k, "Transfer-Encoding:", 18)) {
            snprintf(why, whycap, "unsupported transfer encoding from %s", host);
            close(g_sock);
            g_sock = -1;
            return -1;
        }
    }
    return 0;
}

static long body_read(void *buf, size_t len) { return br_sslio_read(&ioc, buf, len); }

static void https_close(void)
{
    if (g_sock >= 0)
        close(g_sock); /* no close_notify wait: the body length is known */
    g_sock = -1;
}

/* GET into memory (the feed and its signature). */
static long https_get_small(const char *url, char *buf, size_t cap, char *why, size_t whycap)
{
    int status;
    long length, rs;
    if (https_open(url, 0, &status, &length, &rs, why, whycap))
        return -1;
    if (status != 200) {
        snprintf(why, whycap, "HTTP %d for %s", status, url);
        https_close();
        return -1;
    }
    size_t n = 0;
    for (;;) {
        if (n == cap) {
            snprintf(why, whycap, "%s is larger than %zu bytes", url, cap);
            https_close();
            return -1;
        }
        long r = body_read(buf + n, cap - n);
        if (r <= 0)
            break;
        n += (size_t)r;
    }
    https_close();
    if (length >= 0 && (size_t)length != n) {
        snprintf(why, whycap, "%s: got %zu of %ld bytes", url, n, length);
        return -1;
    }
    return (long)n;
}

/* ---- feed ------------------------------------------------------------------------- */

static uint8_t trusted[32];

static int load_key(void)
{
    char line[512];
    long n = read_file(ETC "/trusted.pub", line, sizeof line - 1);
    if (n <= 0 || feed_parse_pubkey(line, (size_t)n, trusted))
        return FEED_E_KEY;
    return 0;
}

static void policy(struct feed_policy *p)
{
    memset(p, 0, sizeof *p);
    p->now = (int64_t)time(NULL);
    p->running_release = AURORA_RELEASE;
    if (bs_read() && !strcmp(bs_get("area"), "yes")) {
        p->last_serial = bs_num("feed_serial");
        p->floor_release = (uint32_t)bs_num("floor_release");
        p->failed_release = (uint32_t)bs_num("failed_release");
    }
}

static const char *code(int r)
{
    switch (r) {
    case FEED_OK: return "available";
    case FEED_E_FORMAT: return "malformed";
    case FEED_E_SIGFORMAT: return "bad-signature-format";
    case FEED_E_BADSIG: return "bad-signature";
    case FEED_E_WRONGKEY: return "wrong-key";
    case FEED_E_NAMESPACE: return "wrong-namespace";
    case FEED_E_REPLAY: return "replay";
    case FEED_E_EXPIRED: return "expired";
    case FEED_E_FUTURE: return "future";
    case FEED_E_VALIDITY: return "validity";
    case FEED_E_DOWNGRADE: return "downgrade";
    case FEED_E_UPTODATE: return "uptodate";
    case FEED_E_ROLLEDBACK: return "rolled-back";
    case FEED_E_CLOCK: return "clock";
    case FEED_E_KEY: return "no-key";
    }
    return "error";
}

static char feedtext[FEED_MAX + 1], feedsig[FEED_SIG_MAX + 1];

/* The remembered feed (from `check`), verified again. */
static int saved_feed(struct feed *f)
{
    long n = read_file(DIR_ "/feed", feedtext, FEED_MAX + 1);
    long m = read_file(DIR_ "/feed.sig", feedsig, FEED_SIG_MAX + 1);
    if (n <= 0 || m <= 0) {
        say("no update has been checked in this session; run 'update check' first");
        return -1;
    }
    char c[64];
    long k = read_file(DIR_ "/connect", c, sizeof c - 1);
    if (k > 0) {
        c[k] = 0;
        c[strcspn(c, "\n")] = 0;
        snprintf(connect_ip, sizeof connect_ip, "%s", c);
    }
    int r = load_key();
    if (!r)
        r = feed_verify(feedtext, (size_t)n, feedsig, (size_t)m, trusted, f);
    if (!r) {
        struct feed_policy p;
        policy(&p);
        r = feed_check(f, &p);
    }
    if (r) {
        say("the saved feed is no longer acceptable: %s", feed_strerror(r));
        aurora_test_event("UPDATE stage=verify result=%s", code(r));
        return -1;
    }
    return 0;
}

static int cmd_check(const char *url)
{
    char feedurl[300], sigurl[320], why[200];
    if (!url) {
        long n = read_file(ETC "/feed.url", feedurl, sizeof feedurl - 1);
        if (n <= 0) {
            say("no feed URL configured (%s/feed.url); use --feed URL", ETC);
            return 1;
        }
        feedurl[n] = 0;
        feedurl[strcspn(feedurl, "\r\n")] = 0;
        url = feedurl;
    }
    snprintf(sigurl, sizeof sigurl, "%s.sig", url);
    int r = load_key();
    if (r) {
        say("%s (%s/trusted.pub)", feed_strerror(r), ETC);
        return 1;
    }
    long n = https_get_small(url, feedtext, FEED_MAX + 1, why, sizeof why);
    long m = n < 0 ? -1 : https_get_small(sigurl, feedsig, FEED_SIG_MAX + 1, why, sizeof why);
    if (n < 0 || m < 0) {
        say("cannot fetch the feed: %s", why);
        aurora_test_event("UPDATE check=fetch-failed");
        return 1;
    }
    struct feed f;
    r = feed_verify(feedtext, (size_t)n, feedsig, (size_t)m, trusted, &f);
    struct feed_policy p;
    policy(&p);
    if (!r)
        r = feed_check(&f, &p);
    if (r && r != FEED_E_UPTODATE) {
        say("feed rejected: %s", feed_strerror(r));
        if (r == FEED_E_REPLAY)
            say("feed serial %llu, this machine has seen serial %llu", (unsigned long long)f.serial,
                (unsigned long long)p.last_serial);
        if (r == FEED_E_DOWNGRADE)
            say("feed release %u, running release %u, installed floor %u", f.release, p.running_release,
                p.floor_release);
        aurora_test_event("UPDATE check=%s serial=%llu release=%u", code(r), (unsigned long long)f.serial, f.release);
        return 1;
    }
    /* a valid, fresh feed: its serial is the new replay floor */
    bool root = getuid() == 0;
    if (root && f.serial > p.last_serial && bs_read() && !strcmp(bs_get("area"), "yes")) {
        char cmd[64];
        snprintf(cmd, sizeof cmd, "feed serial=%llu", (unsigned long long)f.serial);
        if (bs_command(cmd))
            say("warning: could not record feed serial %llu", (unsigned long long)f.serial);
    }
    if (r == FEED_E_UPTODATE) {
        say("up to date: Aurora %s (release %u) is the newest release in the feed", AURORA_VERSION, AURORA_RELEASE);
        aurora_test_event("UPDATE check=uptodate serial=%llu release=%u", (unsigned long long)f.serial, f.release);
        return 0;
    }
    if (root) {
        mkdir(DIR_, 0700);
        if (write_file(DIR_ "/feed", feedtext, (size_t)n) || write_file(DIR_ "/feed.sig", feedsig, (size_t)m) ||
            write_file(DIR_ "/connect", connect_ip, strlen(connect_ip))) {
            say("cannot save the feed in %s: %s", DIR_, strerror(errno));
            return 1;
        }
    }
    say("Aurora %s (release %u) is available; running %s (release %u). Feed serial %llu, valid until %lld.", f.version,
        f.release, AURORA_VERSION, AURORA_RELEASE, (unsigned long long)f.serial, (long long)f.expires);
    say("files: kernel %u B, initramfs %u B, loader %u B. Next: update download", f.f[0].size, f.f[1].size,
        f.f[2].size);
    aurora_test_event("UPDATE check=available version=%s release=%u serial=%llu", f.version, f.release,
                      (unsigned long long)f.serial);
    return 0;
}

/* ---- the boot partition (ESP) ------------------------------------------------------ */

static int disk = -1;
static uint64_t esp_first;
static struct fat32 esp;
static struct aurora_blkinfo esp_part;

static int raw_read(void *ctx, uint64_t lba, uint32_t n, void *buf)
{
    (void)ctx;
    if (lseek(disk, (off_t)((esp_first + lba) * 512), SEEK_SET) < 0)
        return -1;
    return read(disk, buf, n * 512) == (ssize_t)(n * 512) ? 0 : -1;
}

static int raw_write(void *ctx, uint64_t lba, uint32_t n, const void *buf)
{
    (void)ctx;
    if (lseek(disk, (off_t)((esp_first + lba) * 512), SEEK_SET) < 0)
        return -1;
    return write(disk, buf, n * 512) == (ssize_t)(n * 512) ? 0 : -1;
}

static int raw_flush(void *ctx)
{
    (void)ctx;
    return ioctl(disk, AURORA_BLK_FLUSH, 0) < 0 ? -1 : 0;
}

/* The partition the kernel was loaded from (the ESP) and its disk. */
static bool find_boot(struct aurora_blkinfo *part)
{
    char buf[4096];
    long n = read_file("/dev/disks", buf, sizeof buf - 1);
    if (n <= 0)
        return false;
    buf[n] = 0;
    for (char *line = strtok(buf, "\n"); line; line = strtok(NULL, "\n")) {
        char name[32], path[64];
        if (sscanf(line, "%31s", name) != 1)
            continue;
        snprintf(path, sizeof path, "/dev/disk/%s", name);
        int fd = open(path, O_RDONLY);
        if (fd < 0)
            continue;
        bool ok = ioctl(fd, AURORA_BLK_GETINFO, part) == 0 && (part->flags & 12) == 12;
        close(fd);
        if (ok)
            return true;
    }
    return false;
}

/* Mounts the ESP of the boot disk (read-write needs root). */
static bool esp_open(bool rw)
{
    if (disk >= 0)
        return true;
    if (!find_boot(&esp_part)) {
        say("cannot find the partition this system booted from");
        return false;
    }
    char path[64];
    snprintf(path, sizeof path, "/dev/disk/%s", esp_part.parent);
    disk = open(path, rw ? O_RDWR : O_RDONLY);
    if (disk < 0) {
        say("%s: %s", path, strerror(errno));
        return false;
    }
    esp_first = esp_part.first_lba;
    struct fat_dev fd = { NULL, esp_part.sectors, raw_read, raw_write, raw_flush };
    if (fat32_mount(&esp, &fd)) {
        say("the boot partition %s is not FAT32", esp_part.name);
        close(disk);
        disk = -1;
        return false;
    }
    return true;
}

/* ---- download ----------------------------------------------------------------------- */

/* Staging on the ESP (D-2.3-8): /boot/update/<name>.part while incomplete,
 * /boot/update/<name> once size and SHA-256 match the feed. No menu entry
 * names these files; `install` deletes them before it writes. */
#define STAGE "/boot/update"

static void sha256(const uint8_t *p, size_t n, uint8_t out[32])
{
    br_sha256_context h;
    br_sha256_init(&h);
    br_sha256_update(&h, p, n);
    br_sha256_out(&h, out);
}

/* Reads a staged file of exactly `want` bytes (NULL if absent or another size). */
static uint8_t *stage_read(const char *path, uint32_t want, uint32_t *got)
{
    uint32_t size = 0;
    *got = 0;
    if (fat32_stat(&esp, path, &size, NULL, NULL) || size > want)
        return NULL;
    uint8_t *b = malloc(want ? want : 1);
    if (b && size && fat32_read_file(&esp, path, b, want, got)) {
        free(b);
        return NULL;
    }
    return b;
}

static int stage_write(const char *path, const uint8_t *data, uint32_t len)
{
    fat32_remove(&esp, path, true);
    int r = fat32_write_file(&esp, path, data, len);
    if (!r)
        r = fat32_barrier(&esp);
    return r;
}

/* 0 done, 1 incomplete (resume later), -1 failed (bad data removed) */
static int fetch_one(int i, const struct feed_file *ff)
{
    char final[64], part[64], why[200];
    snprintf(final, sizeof final, STAGE "/%s", fnames[i]);
    snprintf(part, sizeof part, STAGE "/%s.part", fnames[i]);
    uint8_t h[32];
    uint32_t got;
    uint8_t *buf = stage_read(final, ff->size, &got);
    if (buf && got == ff->size && (sha256(buf, got, h), !memcmp(h, ff->sha256, 32))) {
        say("%s: already downloaded and verified", fnames[i]);
        free(buf);
        return 0;
    }
    free(buf);
    fat32_remove(&esp, final, true);
    buf = stage_read(part, ff->size, &got);
    if (!buf)
        buf = malloc(ff->size);
    if (!buf) {
        say("%s: out of memory", fnames[i]);
        return -1;
    }
    long have = got;
    int status;
    long length, rs;
    if (have < (long)ff->size) {
        if (https_open(ff->url, have, &status, &length, &rs, why, sizeof why)) {
            say("%s: %s", fnames[i], why);
            free(buf);
            return 1;
        }
        if (status == 206 && rs == have) {
            if (have)
                say("%s: resuming at byte %ld of %u", fnames[i], have, ff->size);
        } else if (status == 200) {
            if (have)
                say("%s: the server does not resume; starting again", fnames[i]);
            have = 0;
        } else {
            say("%s: HTTP %d for %s", fnames[i], status, ff->url);
            https_close();
            free(buf);
            return 1;
        }
        long next_report = have + (1 << 20);
        aurora_test_event("UPDATE_DL name=%s bytes=%ld of=%u", fnames[i], have, ff->size);
        bool overflow = false;
        while (have < (long)ff->size) {
            long r = body_read(buf + have, ff->size - (uint32_t)have);
            if (r <= 0)
                break;
            have += r;
            if (have >= next_report) {
                aurora_test_event("UPDATE_DL name=%s bytes=%ld of=%u", fnames[i], have, ff->size);
                next_report = have + (1 << 20);
            }
        }
        if (have == (long)ff->size) {
            uint8_t extra;
            overflow = body_read(&extra, 1) > 0;
        }
        https_close();
        if (overflow) {
            say("%s: the server sent more than the feed's %u bytes; discarded", fnames[i], ff->size);
            aurora_test_event("UPDATE download=too-long name=%s", fnames[i]);
            fat32_remove(&esp, part, true);
            free(buf);
            return -1;
        }
    }
    if (have < (long)ff->size) {
        int r = have ? stage_write(part, buf, (uint32_t)have) : 0;
        free(buf);
        if (r) {
            say("%s: cannot keep the partial download (FAT error %d)", fnames[i], r);
            return -1;
        }
        say("%s: incomplete (%ld of %u bytes); run 'update download' again to resume", fnames[i], have, ff->size);
        aurora_test_event("UPDATE download=incomplete name=%s bytes=%ld of=%u", fnames[i], have, ff->size);
        return 1;
    }
    sha256(buf, ff->size, h);
    if (memcmp(h, ff->sha256, 32)) {
        say("%s: SHA-256 does not match the signed feed; discarded (tampered or corrupt download)", fnames[i]);
        aurora_test_event("UPDATE download=hash-mismatch name=%s", fnames[i]);
        fat32_remove(&esp, part, true);
        free(buf);
        return -1;
    }
    /* The verified file is in memory: the partial copy goes first, so a
     * resumed download needs room for the file once, not file + partial
     * (final integration: three test generations left no room for both). */
    fat32_remove(&esp, part, true);
    int r = stage_write(final, buf, ff->size);
    free(buf);
    if (r) {
        say("%s: cannot store it on the boot partition (FAT error %d)", fnames[i], r);
        return -1;
    }
    say("%s: %u bytes, SHA-256 verified", fnames[i], ff->size);
    return 0;
}

static int cmd_download(void)
{
    if (getuid() != 0) {
        say("download needs root (sudo update download)");
        return 1;
    }
    struct feed f;
    if (saved_feed(&f))
        return 1;
    if (!esp_open(true) || fat32_mkdir_p(&esp, STAGE))
        return 1;
    int worst = 0;
    for (int i = 0; i < FEED_NFILES; i++) {
        int r = fetch_one(i, &f.f[i]);
        if (r < 0)
            worst = -1;
        else if (r > 0 && worst == 0)
            worst = 1;
        if (r)
            break;
    }
    fat32_barrier(&esp);
    if (worst) {
        aurora_test_event("UPDATE download=%s", worst < 0 ? "failed" : "incomplete");
        return 1;
    }
    say("Aurora %s downloaded and verified. Next: update install", f.version);
    aurora_test_event("UPDATE download=ok version=%s", f.version);
    return 0;
}

/* ---- install -------------------------------------------------------------------------- */

static const char *const step_names[] = { "", "clean", "kernel", "initramfs", "commit", "loader", "prune", "verify" };

static void on_step(void *arg, int s)
{
    (void)arg;
    say("install step %d (%s) done", s, step_names[s]);
    aurora_test_event("UPDATE_STEP n=%d name=%s", s, step_names[s]);
    if (s == stop_after) {
        say("stopping after step %d as asked (--stop-after)", s);
        aurora_test_event("UPDATE_PAUSED n=%d", s);
        for (;;)
            sleep(1);
    }
}

static int cmd_install(void)
{
    if (getuid() != 0) {
        say("install needs root (sudo update install)");
        return 1;
    }
    struct feed f;
    if (saved_feed(&f))
        return 1;
    if (!bs_read() || strcmp(bs_get("area"), "yes")) {
        say("this is not an installed system with a boot-state record (a live image or another layout);"
            " use 'install' from a live image instead");
        aurora_test_event("UPDATE install=refused reason=no-bootstate");
        return 1;
    }
    uint32_t booted = (uint32_t)bs_num("booted_gen");
    if (!esp_open(true))
        return 1;
    uint8_t *data[FEED_NFILES];
    for (int i = 0; i < FEED_NFILES; i++) {
        char path[64];
        uint32_t got;
        uint8_t h[32];
        snprintf(path, sizeof path, STAGE "/%s", fnames[i]);
        data[i] = stage_read(path, f.f[i].size, &got);
        if (data[i] && got == f.f[i].size)
            sha256(data[i], got, h);
        if (!data[i] || got != f.f[i].size || memcmp(h, f.f[i].sha256, 32)) {
            say("%s is missing or does not match the feed; run 'update download'", fnames[i]);
            aurora_test_event("UPDATE install=refused reason=not-downloaded name=%s", fnames[i]);
            return 1;
        }
    }
    struct espb_image img = { data[FEED_KERNEL], data[FEED_INITRAMFS], data[FEED_LOADER], f.f[FEED_KERNEL].size,
                              f.f[FEED_INITRAMFS].size, f.f[FEED_LOADER].size, f.version };
    struct espb_conf conf;
    if (espb_read_conf(&esp, &conf)) {
        say("the boot partition %s holds no Aurora boot menu", esp_part.name);
        return 1;
    }
    const struct espb_entry *cur = &conf.e[conf.def];
    if (cur->gen != booted) {
        say("running generation %u, but the menu's default is generation %u; restart into the default first", booted,
            cur->gen);
        aurora_test_event("UPDATE install=refused reason=not-default booted=%u default=%u", booted, cur->gen);
        return 1;
    }
    char good_version[40];
    snprintf(good_version, sizeof good_version, "%s", cur->version);
    uint32_t gen = espb_next_gen(&conf);
    char cmd[256];
    snprintf(cmd, sizeof cmd, "trial gen=%u release=%u version=%s good=%u good_release=%u good_version=%s", gen,
             f.release, f.version, booted, AURORA_RELEASE, good_version);
    if (bs_command(cmd)) {
        say("cannot record the trial in /dev/bootstate: %s", strerror(errno));
        return 1;
    }
    say("installing Aurora %s as generation %u; Aurora %s (generation %u) stays as the fallback. /home is not touched.",
        f.version, gen, good_version, booted);
    /* The staged copies are in memory and verified: free their space, so the
     * ESP never holds more than three generations (D-INT-3's budget). */
    for (int i = 0; i < FEED_NFILES; i++) {
        char path[64];
        snprintf(path, sizeof path, STAGE "/%s", fnames[i]);
        fat32_remove(&esp, path, true);
    }
    fat32_barrier(&esp);
    uint32_t scratch_len = img.klen > img.ilen ? img.klen : img.ilen;
    if (scratch_len < img.elen)
        scratch_len = img.elen;
    if (scratch_len < fat32_map_bytes(&esp))
        scratch_len = fat32_map_bytes(&esp);
    uint8_t *scratch = malloc(scratch_len);
    struct espb_report rep;
    memset(&rep, 0, sizeof rep);
    int r = scratch ? espb_upgrade(&esp, &img, scratch, scratch_len, on_step, NULL, &rep) : ESPB_E_ARGS;
    if (r) {
        say("install failed (%d, fat %d); the running system still boots by default", r, rep.fat_err);
        aurora_test_event("UPDATE install=failed err=%d fat=%d", r, rep.fat_err);
        return 1;
    }
    close(disk);
    say("done: generation %u (Aurora %s) boots next, on trial; if it does not reach the desktop twice, Aurora %s "
        "comes back by itself. Restart to finish.",
        rep.new_gen, f.version, good_version);
    aurora_test_event("UPDATE install=ok gen=%u prev_gen=%u version=%s stale=%d reclaimed=%u", rep.new_gen,
                      rep.prev_gen, f.version, rep.removed_stale, rep.reclaimed);
    return 0;
}

/* ---- status --------------------------------------------------------------------------- */

static int cmd_status(void)
{
    printf("Aurora %s, release %u\n", AURORA_VERSION, AURORA_RELEASE);
    if (!bs_read()) {
        printf("no /dev/bootstate (kernel without 2.3 boot counting)\n");
        return 0;
    }
    if (strcmp(bs_get("area"), "yes")) {
        printf("not an installed system (no boot-state record): updates install with 'install' from a live image\n");
        aurora_test_event("UPDATE status area=none");
        return 0;
    }
    char state[24], tv[48], gv[48];
    snprintf(state, sizeof state, "%s", bs_get("state"));
    snprintf(tv, sizeof tv, "%s", bs_get("trial_version"));
    snprintf(gv, sizeof gv, "%s", bs_get("good_version"));
    printf("booted generation %llu; boot state: %s\n", bs_num("booted_gen"), state);
    if (!strcmp(state, "trial"))
        printf("  on trial: generation %llu (%s), %llu failed start(s) of %llu allowed; fallback generation %llu (%s)\n",
               bs_num("trial_gen"), tv, bs_num("failures"), bs_num("max_failures"), bs_num("good_gen"), gv);
    else if (!strcmp(state, "rolled-back"))
        printf("  ROLLED BACK: generation %llu (%s, release %llu) did not reach the desktop %llu times; now running "
               "generation %llu (%s). Automatic rollbacks so far: %llu\n",
               bs_num("trial_gen"), tv, bs_num("failed_release"), bs_num("max_failures"), bs_num("good_gen"), gv,
               bs_num("rollbacks"));
    else if (!strcmp(state, "good"))
        printf("  confirmed: generation %llu (%s) reached the desktop\n", bs_num("good_gen"), gv);
    printf("  feed serial seen: %llu; anti-rollback floor: release %llu\n", bs_num("feed_serial"),
           bs_num("floor_release"));
    aurora_test_event("UPDATE status state=%s booted=%llu trial=%llu good=%llu failures=%llu rollbacks=%llu "
                      "failed_release=%llu floor=%llu serial=%llu",
                      state, bs_num("booted_gen"), bs_num("trial_gen"), bs_num("good_gen"), bs_num("failures"),
                      bs_num("rollbacks"), bs_num("failed_release"), bs_num("floor_release"), bs_num("feed_serial"));
    if (esp_open(false)) {
        struct espb_conf conf;
        if (!espb_read_conf(&esp, &conf))
            for (int i = 0; i < conf.n; i++)
                printf("  menu entry %d%s: Aurora %s, generation %u\n", i + 1, i == conf.def ? " (default)" : "",
                       conf.e[i].version, conf.e[i].gen);
        for (int i = 0; i < FEED_NFILES; i++) {
            char p1[64], p2[64];
            uint32_t sz;
            snprintf(p1, sizeof p1, STAGE "/%s", fnames[i]);
            snprintf(p2, sizeof p2, STAGE "/%s.part", fnames[i]);
            if (!fat32_stat(&esp, p1, &sz, NULL, NULL))
                printf("  downloaded: %s (%u bytes)\n", fnames[i], sz);
            else if (!fat32_stat(&esp, p2, &sz, NULL, NULL))
                printf("  partial download: %s (%u bytes)\n", fnames[i], sz);
        }
    }
    return 0;
}

static int usage(void)
{
    fprintf(stderr, "usage: update [status]\n"
                    "       update check [--feed URL] [--connect IP]\n"
                    "       update download\n"
                    "       update install\n");
    return 2;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *cmd = argc > 1 ? argv[1] : "status", *feed = NULL;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--feed") && i + 1 < argc)
            feed = argv[++i];
        else if (!strcmp(argv[i], "--connect") && i + 1 < argc)
            snprintf(connect_ip, sizeof connect_ip, "%s", argv[++i]);
        else if (!strncmp(argv[i], "--stop-after=", 13))
            stop_after = atoi(argv[i] + 13);
        else
            return usage();
    }
    if (!strcmp(cmd, "status"))
        return cmd_status();
    if (!strcmp(cmd, "check"))
        return cmd_check(feed);
    if (!strcmp(cmd, "download"))
        return cmd_download();
    if (!strcmp(cmd, "install"))
        return cmd_install();
    return usage();
}
