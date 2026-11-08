/* 0.9g: a minimal HTTPS client over BearSSL (TLS 1.2). Validates the
 * server's certificate chain and hostname against a CA bundle before
 * sending the request.
 *
 *   https <url> [save-to-file] [--cafile path] [--connect ip]
 *
 * The CA bundle defaults to /system/etc/cacert.pem (shipped in the image,
 * updatable by replacing that file). There is no option to skip validation.
 * --connect dials the given address while the URL's host remains the name
 * the certificate must match (used by the tests). On any validation failure
 * the connection is refused and the reason (expired, not-trusted,
 * bad-server-name) is reported.
 *
 * Trust anchors are built at run time from the PEM bundle with BearSSL's
 * X.509 decoder (the approach BearSSL's own brssl tool uses). */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <aurora.h>
#include <aurora09.h>
#include "bearssl.h"

/* ---- trust anchors from a PEM CA bundle ---------------------------------- */

struct anchor_dn {
    uint8_t *buf;
    size_t len, cap;
};

static void dn_append(void *ctx, const void *buf, size_t len)
{
    struct anchor_dn *d = ctx;
    if (d->len + len > d->cap) {
        size_t nc = (d->cap ? d->cap * 2 : 128);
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

/* Converts one DER certificate into a trust anchor appended to `anchors`. */
static int add_anchor(const uint8_t *cert, size_t len)
{
    br_x509_decoder_context dc;
    struct anchor_dn dn = { 0, 0, 0 };
    br_x509_decoder_init(&dc, dn_append, &dn);
    br_x509_decoder_push(&dc, cert, len);
    const br_x509_pkey *pk = br_x509_decoder_get_pkey(&dc);
    if (!pk || br_x509_decoder_last_error(&dc) != 0) {
        free(dn.buf);
        return -1;
    }
    br_x509_trust_anchor ta;
    memset(&ta, 0, sizeof ta);
    ta.dn.data = dn.buf;
    ta.dn.len = dn.len;
    ta.flags = br_x509_decoder_isCA(&dc) ? BR_X509_TA_CA : 0;
    /* Deep-copy the public key (the decoder's storage is reused). */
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
        return -1;
    }
    anchors = realloc(anchors, (anchor_count + 1) * sizeof *anchors);
    anchors[anchor_count++] = ta;
    return 0;
}

/* Growing buffer that collects one certificate's DER bytes. */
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

/* PEM-decodes the CA bundle, calling add_anchor for each CERTIFICATE. */
static size_t load_ca(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "https: cannot open CA bundle %s: %s\n", path, strerror(errno));
        return 0;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > (8 << 20)) {
        fclose(f);
        return 0;
    }
    uint8_t *pem = malloc((size_t)n);
    if (fread(pem, 1, (size_t)n, f) != (size_t)n) {
        free(pem);
        fclose(f);
        return 0;
    }
    fclose(f);

    br_pem_decoder_context pc;
    br_pem_decoder_init(&pc);
    int in_cert = 0, begins = 0, ends = 0;
    size_t off = 0;
    while (off < (size_t)n) {
        size_t pushed = br_pem_decoder_push(&pc, pem + off, (size_t)n - off);
        off += pushed;
        int ev = br_pem_decoder_event(&pc);
        if (ev == BR_PEM_BEGIN_OBJ) {
            begins++;
            /* BearSSL 0.6 leaves the trailing dashes on the object name, so
             * match a substring rather than the exact "CERTIFICATE". */
            in_cert = strstr(br_pem_decoder_name(&pc), "CERTIFICATE") != NULL;
            der.len = 0;
            br_pem_decoder_setdest(&pc, der_append, NULL);
        } else if (ev == BR_PEM_END_OBJ) {
            ends++;
            if (in_cert && der.len)
                add_anchor(der.buf, der.len);
            in_cert = 0;
        }
    }
    (void)begins;
    (void)ends;
    free(pem);
    free(der.buf);
    der.buf = NULL;
    der.cap = 0;
    return anchor_count;
}

/* ---- socket glue for BearSSL's I/O ---------------------------------------- */

static int g_sock = -1;

static int sock_read(void *ctx, unsigned char *buf, size_t len)
{
    (void)ctx;
    for (;;) {
        long r = aurora_recv(g_sock, buf, len, 15000);
        if (r > 0)
            return (int)r;
        if (r == 0)
            return -1; /* closed */
        if (errno == EINTR)
            continue;
        return -1;
    }
}

static int sock_write(void *ctx, const unsigned char *buf, size_t len)
{
    (void)ctx;
    long r = aurora_send(g_sock, buf, len);
    if (r <= 0)
        return -1;
    return (int)r;
}

/* ---- main ---------------------------------------------------------------- */

static unsigned char iobuf[BR_SSL_BUFSIZE_BIDI];

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *url = NULL, *savefile = NULL, *cafile = "/system/etc/cacert.pem", *connect_ip = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--cafile") && i + 1 < argc)
            cafile = argv[++i];
        else if (!strcmp(argv[i], "--connect") && i + 1 < argc)
            connect_ip = argv[++i]; /* dial this address; the URL's host is still the name checked */
        else if (!url)
            url = argv[i];
        else
            savefile = argv[i];
    }
    if (!url || strncmp(url, "https://", 8) != 0) {
        printf("usage: https https://host[:port]/path [file] [--cafile path] [--connect ip]\n");
        return 2;
    }
    char host[128], path[256];
    const char *h = url + 8;
    const char *slash = strchr(h, '/');
    size_t hl = slash ? (size_t)(slash - h) : strlen(h);
    if (!hl || hl >= sizeof host) {
        printf("https: bad URL\n");
        return 2;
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

    if (load_ca(cafile) == 0) {
        printf("https: no trust anchors loaded from %s\n", cafile);
        return 1;
    }

    uint32_t ip;
    int r = aurora_resolve(connect_ip ? connect_ip : host, &ip, 4000);
    if (r) {
        printf("https: %s: %s\n", host, errno == ENOENT ? "name not found" : strerror(errno));
        return 1;
    }
    g_sock = aurora_socket(AURORA_SOCK_TCP);
    if (g_sock < 0 || aurora_connect(g_sock, ip, port, 8000)) {
        printf("https: connect %s:%u: %s\n", host, port, strerror(errno));
        return 1;
    }

    br_ssl_client_context sc;
    br_x509_minimal_context xc;
    br_ssl_client_init_full(&sc, &xc, anchors, anchor_count);
    /* Seed the engine's PRNG from the kernel CSPRNG. */
    uint8_t seed[32];
    aurora_getrandom(seed, sizeof seed, 0);
    br_ssl_engine_inject_entropy(&sc.eng, seed, sizeof seed);
    br_ssl_engine_set_buffer(&sc.eng, iobuf, sizeof iobuf, 1);
    br_ssl_client_reset(&sc, host, 0);

    br_sslio_context ioc;
    br_sslio_init(&ioc, &sc.eng, sock_read, NULL, sock_write, NULL);

    char req[512];
    int rl = snprintf(req, sizeof req,
                      "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: aurora-https/0.9\r\nConnection: close\r\n\r\n",
                      path, host);
    if (br_sslio_write_all(&ioc, req, (size_t)rl) != 0 || br_sslio_flush(&ioc) != 0) {
        int e = br_ssl_engine_last_error(&sc.eng);
        const char *why = e == BR_ERR_X509_EXPIRED           ? "expired"
                          : e == BR_ERR_X509_NOT_TRUSTED     ? "not-trusted"
                          : e == BR_ERR_X509_BAD_SERVER_NAME ? "bad-server-name"
                          : e >= BR_ERR_X509_OK              ? "x509-other"
                                                             : "tls";
        printf("@@HTTPS result=handshake-failed reason=%s ssl=%d host=%s\n", why, e, host);
        printf("https: handshake failed (error %d)\n", e);
        close(g_sock);
        return 1;
    }

    FILE *out = savefile ? fopen(savefile, "wb") : NULL;
    size_t total = 0;
    uint32_t crc = 0;
    for (;;) {
        unsigned char tmp[2048];
        int rd = br_sslio_read(&ioc, tmp, sizeof tmp);
        if (rd < 0)
            break;
        total += (size_t)rd;
        if (out)
            fwrite(tmp, 1, (size_t)rd, out);
        for (int i = 0; i < rd; i++) {
            crc ^= tmp[i];
            for (int k = 0; k < 8; k++)
                crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1)));
        }
    }
    if (out)
        fclose(out);
    int e = br_ssl_engine_last_error(&sc.eng);
    close(g_sock);
    /* A clean close is error 0; a truncated close is BR_ERR_IO. */
    printf("@@HTTPS result=ok bytes=%zu ssl_error=%d host=%s\n", total, e, host);
    return 0;
}
