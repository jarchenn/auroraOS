/* 2.4: the Mail app's network side: IMAP and SMTP, both over TLS from
 * the first byte (IMAPS 993, SMTPS 465; BearSSL, as https and update).
 * The server certificate must chain to /system/etc/cacert.pem or to
 * ~/.mail-ca.pem (a CA the user chose to trust) and name the server; there
 * is no way to skip the check. One connection per operation. */
#include "mailnet.h"
#include "mailproto.h"
#include "bearssl.h"
#include <aurora.h>
#include <aurora09.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* ---- trust anchors (as user/bin/https.c) ------------------------------------- */

struct grow {
    uint8_t *buf;
    size_t len, cap;
};

static void grow_append(void *ctx, const void *buf, size_t len)
{
    struct grow *d = ctx;
    if (d->len + len > d->cap) {
        size_t nc = d->cap ? d->cap * 2 : 256;
        while (nc < d->len + len)
            nc *= 2;
        uint8_t *nb = realloc(d->buf, nc);
        if (!nb)
            return;
        d->buf = nb;
        d->cap = nc;
    }
    memcpy(d->buf + d->len, buf, len);
    d->len += len;
}

static br_x509_trust_anchor *anchors;
static size_t nanchors;

static void add_anchor(const uint8_t *cert, size_t len)
{
    br_x509_decoder_context dc;
    struct grow dn = { 0 };
    br_x509_decoder_init(&dc, grow_append, &dn);
    br_x509_decoder_push(&dc, cert, len);
    const br_x509_pkey *pk = br_x509_decoder_get_pkey(&dc);
    br_x509_trust_anchor ta;
    memset(&ta, 0, sizeof ta);
    if (!pk || br_x509_decoder_last_error(&dc) != 0 || (pk->key_type != BR_KEYTYPE_RSA && pk->key_type != BR_KEYTYPE_EC)) {
        free(dn.buf);
        return;
    }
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
    } else {
        ta.pkey.key.ec.curve = pk->key.ec.curve;
        ta.pkey.key.ec.qlen = pk->key.ec.qlen;
        ta.pkey.key.ec.q = malloc(pk->key.ec.qlen);
        memcpy(ta.pkey.key.ec.q, pk->key.ec.q, pk->key.ec.qlen);
    }
    br_x509_trust_anchor *na = realloc(anchors, (nanchors + 1) * sizeof *anchors);
    if (na) {
        anchors = na;
        anchors[nanchors++] = ta;
    }
}

static void load_pem(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return;
    struct grow pem = { 0 };
    char tmp[4096];
    size_t n;
    while ((n = fread(tmp, 1, sizeof tmp, f)) > 0 && pem.len < (4u << 20))
        grow_append(&pem, tmp, n);
    fclose(f);
    br_pem_decoder_context pc;
    br_pem_decoder_init(&pc);
    struct grow der = { 0 };
    bool cert = false;
    for (size_t off = 0; off < pem.len;) {
        off += br_pem_decoder_push(&pc, pem.buf + off, pem.len - off);
        int ev = br_pem_decoder_event(&pc);
        if (ev == BR_PEM_BEGIN_OBJ) {
            cert = strstr(br_pem_decoder_name(&pc), "CERTIFICATE") != NULL;
            der.len = 0;
            br_pem_decoder_setdest(&pc, grow_append, &der);
        } else if (ev == BR_PEM_END_OBJ) {
            if (cert && der.len)
                add_anchor(der.buf, der.len);
            cert = false;
        } else if (ev == BR_PEM_ERROR) {
            break;
        }
    }
    free(pem.buf);
    free(der.buf);
}

static void load_anchors(void)
{
    if (nanchors)
        return;
    load_pem("/system/etc/cacert.pem");
    const char *h = getenv("HOME");
    char p[160];
    snprintf(p, sizeof p, "%s/.mail-ca.pem", h && h[0] ? h : "/home");
    load_pem(p);
}

/* ---- one TLS connection ----------------------------------------------------------- */

struct conn {
    int sock;
    br_ssl_client_context sc;
    br_x509_minimal_context xc;
    br_sslio_context io;
    unsigned char iobuf[BR_SSL_BUFSIZE_BIDI];
    char in[4096];
    size_t inlen;
};

static int sock_read(void *ctx, unsigned char *buf, size_t len)
{
    long r = aurora_recv(*(int *)ctx, buf, len, 15000);
    return r > 0 ? (int)r : -1;
}

static int sock_write(void *ctx, const unsigned char *buf, size_t len)
{
    long r = aurora_send(*(int *)ctx, buf, len);
    return r > 0 ? (int)r : -1;
}

static const char *tls_why(struct conn *c)
{
    int e = br_ssl_engine_last_error(&c->sc.eng);
    return e == BR_ERR_X509_EXPIRED ? "the certificate has expired"
         : e == BR_ERR_X509_NOT_TRUSTED ? "the certificate is not trusted"
         : e == BR_ERR_X509_BAD_SERVER_NAME ? "the certificate is for another server"
         : e ? "TLS failed" : "the connection closed";
}

static struct conn *dial(const char *host, int port, const char *connect_ip, char *err, size_t ecap)
{
    load_anchors();
    if (!nanchors) {
        snprintf(err, ecap, "no trusted certificates");
        return NULL;
    }
    uint32_t ip;
    if (aurora_resolve(connect_ip && connect_ip[0] ? connect_ip : host, &ip, 4000)) {
        snprintf(err, ecap, "%s: name not found", host);
        return NULL;
    }
    struct conn *c = calloc(1, sizeof *c);
    if (!c) {
        snprintf(err, ecap, "out of memory");
        return NULL;
    }
    c->sock = aurora_socket(AURORA_SOCK_TCP);
    if (c->sock < 0 || aurora_connect(c->sock, ip, (uint16_t)port, 8000)) {
        snprintf(err, ecap, "cannot connect to %s:%d: %s", host, port, strerror(errno));
        if (c->sock >= 0)
            close(c->sock);
        free(c);
        return NULL;
    }
    br_ssl_client_init_full(&c->sc, &c->xc, anchors, nanchors);
    uint8_t seed[32];
    aurora_getrandom(seed, sizeof seed, 0);
    br_ssl_engine_inject_entropy(&c->sc.eng, seed, sizeof seed);
    br_ssl_engine_set_buffer(&c->sc.eng, c->iobuf, sizeof c->iobuf, 1);
    br_ssl_client_reset(&c->sc, host, 0);
    br_sslio_init(&c->io, &c->sc.eng, sock_read, &c->sock, sock_write, &c->sock);
    return c;
}

static void hangup(struct conn *c)
{
    if (!c)
        return;
    br_sslio_close(&c->io);
    close(c->sock);
    free(c);
}

static bool send_all(struct conn *c, const void *p, size_t n)
{
    return br_sslio_write_all(&c->io, p, n) == 0 && br_sslio_flush(&c->io) == 0;
}

/* One line (CRLF stripped) into out; false on EOF/error or an overlong line. */
static bool read_line(struct conn *c, char *out, size_t cap)
{
    for (;;) {
        char *nl = memchr(c->in, '\n', c->inlen);
        if (nl) {
            size_t l = (size_t)(nl - c->in);
            if (l >= cap)
                return false;
            memcpy(out, c->in, l);
            out[l && out[l - 1] == '\r' ? l - 1 : l] = 0;
            memmove(c->in, nl + 1, c->inlen - l - 1);
            c->inlen -= l + 1;
            return true;
        }
        if (c->inlen == sizeof c->in)
            return false;
        int r = br_sslio_read(&c->io, c->in + c->inlen, sizeof c->in - c->inlen);
        if (r <= 0)
            return false;
        c->inlen += (size_t)r;
    }
}

/* Exactly n bytes (an IMAP literal); at most cap - 1 kept, the rest dropped. */
static bool read_bytes(struct conn *c, char *out, size_t cap, size_t n)
{
    size_t got = 0;
    while (got < n) {
        if (!c->inlen) {
            int r = br_sslio_read(&c->io, c->in, sizeof c->in);
            if (r <= 0)
                return false;
            c->inlen = (size_t)r;
        }
        size_t k = MIN_(c->inlen, n - got);
        if (got < cap - 1)
            memcpy(out + got, c->in, MIN_(k, cap - 1 - got));
        memmove(c->in, c->in + k, c->inlen - k);
        c->inlen -= k;
        got += k;
    }
    out[MIN_(n, cap - 1)] = 0;
    return true;
}

/* ---- IMAP -------------------------------------------------------------------------- */

typedef void (*imap_cb)(void *ctx, const char *line, const char *lit, size_t litlen);

/* Sends "tag cmd" and reads to the tagged reply; untagged lines (with
 * their literal, if any) go to cb. 0 on OK. */
static int imap_cmd(struct conn *c, int tag, const char *cmd, imap_cb cb, void *ctx, char *err, size_t ecap)
{
    static char line[4096], lit[MAIL_BODY_MAX];
    char out[600];
    int n = snprintf(out, sizeof out, "a%d %s\r\n", tag, cmd);
    if (n <= 0 || (size_t)n >= sizeof out || !send_all(c, out, (size_t)n)) {
        snprintf(err, ecap, "IMAP: %s", tls_why(c));
        return -1;
    }
    char want[16];
    snprintf(want, sizeof want, "a%d ", tag);
    for (;;) {
        if (!read_line(c, line, sizeof line)) {
            snprintf(err, ecap, "IMAP: %s", tls_why(c));
            return -1;
        }
        if (!strncmp(line, want, strlen(want))) {
            if (strncmp(line + strlen(want), "OK", 2)) {
                snprintf(err, ecap, "IMAP: %.200s", line + strlen(want));
                return -1;
            }
            return 0;
        }
        long l = imap_literal(line);
        size_t litlen = 0;
        if (l >= 0) {
            if (!read_bytes(c, lit, sizeof lit, (size_t)l)) {
                snprintf(err, ecap, "IMAP: %s", tls_why(c));
                return -1;
            }
            litlen = MIN_((size_t)l, sizeof lit - 1);
            char rest[256]; /* the end of the FETCH response: ")" */
            if (!read_line(c, rest, sizeof rest)) {
                snprintf(err, ecap, "IMAP: %s", tls_why(c));
                return -1;
            }
        }
        if (cb)
            cb(ctx, line, l >= 0 ? lit : NULL, litlen);
    }
}

static struct conn *imap_login(const struct mail_account *a, char *err, size_t ecap)
{
    struct conn *c = dial(a->imap_host, a->imap_port, a->connect, err, ecap);
    if (!c)
        return NULL;
    char line[512], u[140], p[140], cmd[320];
    if (!read_line(c, line, sizeof line) || strncmp(line, "* OK", 4)) {
        snprintf(err, ecap, "IMAP: %s", line[0] && strncmp(line, "* OK", 4) ? line : tls_why(c));
        hangup(c);
        return NULL;
    }
    if (!imap_quote(a->user, u, sizeof u) || !imap_quote(a->password, p, sizeof p)) {
        snprintf(err, ecap, "the user name or password has characters IMAP cannot send");
        hangup(c);
        return NULL;
    }
    snprintf(cmd, sizeof cmd, "LOGIN %s %s", u, p);
    if (imap_cmd(c, 1, cmd, NULL, NULL, err, ecap)) {
        hangup(c);
        return NULL;
    }
    return c;
}

struct list_ctx {
    struct mail_summary *out;
    int max, n, exists;
};

static void on_list(void *ctx, const char *line, const char *lit, size_t litlen)
{
    struct list_ctx *l = ctx;
    int seq;
    if (sscanf(line, "* %d EXISTS", &seq) == 1 && strstr(line, "EXISTS"))
        l->exists = seq;
    if (!lit || sscanf(line, "* %d FETCH", &seq) != 1 || l->n >= l->max)
        return;
    struct mail_summary *m = &l->out[l->n++];
    memset(m, 0, sizeof *m);
    m->seq = seq;
    mail_header(lit, litlen, "From", m->from, sizeof m->from);
    mail_header(lit, litlen, "Subject", m->subject, sizeof m->subject);
    mail_header(lit, litlen, "Date", m->date, sizeof m->date);
}

int mail_list(const struct mail_account *a, struct mail_summary *out, int max, char *err, size_t ecap)
{
    struct conn *c = imap_login(a, err, ecap);
    if (!c)
        return -1;
    struct list_ctx l = { out, max, 0, 0 };
    int r = imap_cmd(c, 2, "SELECT INBOX", on_list, &l, err, ecap);
    if (!r && l.exists > 0) {
        char cmd[96];
        int first = l.exists > max ? l.exists - max + 1 : 1;
        snprintf(cmd, sizeof cmd, "FETCH %d:%d (BODY.PEEK[HEADER.FIELDS (FROM SUBJECT DATE)])", first, l.exists);
        r = imap_cmd(c, 3, cmd, on_list, &l, err, ecap);
    }
    if (!r)
        imap_cmd(c, 4, "LOGOUT", NULL, NULL, err, ecap);
    hangup(c);
    return r ? -1 : l.n;
}

struct body_ctx {
    char *buf;
    size_t cap;
    bool got;
};

static void on_body(void *ctx, const char *line, const char *lit, size_t litlen)
{
    struct body_ctx *b = ctx;
    (void)line;
    if (!lit || b->got)
        return;
    size_t n = MIN_(litlen, b->cap - 1);
    memcpy(b->buf, lit, n);
    b->buf[n] = 0;
    b->got = true;
}

int mail_body(const struct mail_account *a, int seq, char *buf, size_t cap, char *err, size_t ecap)
{
    struct conn *c = imap_login(a, err, ecap);
    if (!c)
        return -1;
    struct body_ctx b = { buf, cap, false };
    char cmd[64];
    snprintf(cmd, sizeof cmd, "FETCH %d (BODY.PEEK[TEXT])", seq);
    int r = imap_cmd(c, 2, "SELECT INBOX", NULL, NULL, err, ecap);
    if (!r)
        r = imap_cmd(c, 3, cmd, on_body, &b, err, ecap);
    if (!r)
        imap_cmd(c, 4, "LOGOUT", NULL, NULL, err, ecap);
    hangup(c);
    if (!r && !b.got)
        snprintf(err, ecap, "IMAP: no message %d", seq);
    return r || !b.got ? -1 : 0;
}

/* ---- SMTP -------------------------------------------------------------------------- */

static int smtp_reply(struct conn *c, char *last, size_t cap)
{
    bool more = true;
    int code = -1;
    while (more) {
        if (!read_line(c, last, cap))
            return -1;
        code = smtp_code(last, &more);
        if (code < 0)
            return -1;
    }
    return code;
}

static int smtp_step(struct conn *c, const char *line, int want, char *err, size_t ecap)
{
    char reply[512];
    if (line && !send_all(c, line, strlen(line))) {
        snprintf(err, ecap, "SMTP: %s", tls_why(c));
        return -1;
    }
    int code = smtp_reply(c, reply, sizeof reply);
    if (code != want) {
        snprintf(err, ecap, "SMTP: %.200s", code < 0 ? tls_why(c) : reply);
        return -1;
    }
    return 0;
}

int mail_send(const struct mail_account *a, const char *to, const char *subject, const char *text, char *err,
              size_t ecap)
{
    if (strpbrk(to, "\r\n<>") || strpbrk(subject, "\r\n") || !strchr(to, '@')) {
        snprintf(err, ecap, "the address or subject is not valid");
        return -1;
    }
    struct conn *c = dial(a->smtp_host, a->smtp_port, a->connect, err, ecap);
    if (!c)
        return -1;
    static char msg[MAIL_BODY_MAX + 1024], data[2 * MAIL_BODY_MAX + 2048];
    char line[400], auth[300], b64[420];
    int r = smtp_step(c, NULL, 220, err, ecap);
    if (!r)
        r = smtp_step(c, "EHLO aurora\r\n", 250, err, ecap);
    if (!r) {
        size_t ul = strlen(a->user), pl = strlen(a->password);
        if (ul + pl + 2 > sizeof auth) {
            snprintf(err, ecap, "the user name or password is too long");
            r = -1;
        } else {
            auth[0] = 0;
            memcpy(auth + 1, a->user, ul);
            auth[1 + ul] = 0;
            memcpy(auth + 2 + ul, a->password, pl);
            mail_base64((const uint8_t *)auth, ul + pl + 2, b64, sizeof b64);
            memset(auth, 0, sizeof auth);
            snprintf(line, sizeof line, "AUTH PLAIN %s\r\n", b64);
            r = smtp_step(c, line, 235, err, ecap);
        }
    }
    if (!r) {
        snprintf(line, sizeof line, "MAIL FROM:<%s>\r\n", a->email);
        r = smtp_step(c, line, 250, err, ecap);
    }
    if (!r) {
        snprintf(line, sizeof line, "RCPT TO:<%s>\r\n", to);
        r = smtp_step(c, line, 250, err, ecap);
    }
    if (!r)
        r = smtp_step(c, "DATA\r\n", 354, err, ecap);
    if (!r) {
        time_t now = time(NULL);
        struct tm tm;
        gmtime_r(&now, &tm);
        char date[64];
        strftime(date, sizeof date, "%a, %d %b %Y %H:%M:%S +0000", &tm);
        uint8_t id[8];
        aurora_getrandom(id, sizeof id, 0);
        snprintf(msg, sizeof msg,
                 "From: <%s>\nTo: <%s>\nSubject: %s\nDate: %s\nMessage-ID: <%02x%02x%02x%02x%02x%02x%02x%02x@aurora>\n"
                 "MIME-Version: 1.0\nContent-Type: text/plain; charset=utf-8\nContent-Transfer-Encoding: 8bit\n\n%s",
                 a->email, to, subject, date, id[0], id[1], id[2], id[3], id[4], id[5], id[6], id[7], text);
        size_t n = smtp_body(msg, data, sizeof data);
        if (!n) {
            snprintf(err, ecap, "the message is too long");
            r = -1;
        } else if (!send_all(c, data, n)) {
            snprintf(err, ecap, "SMTP: %s", tls_why(c));
            r = -1;
        } else {
            r = smtp_step(c, NULL, 250, err, ecap);
        }
    }
    if (!r)
        smtp_step(c, "QUIT\r\n", 221, err, ecap);
    hangup(c);
    return r;
}

/* ---- the account file ------------------------------------------------------------------ */

static void rc_path(char *out, size_t cap)
{
    const char *h = getenv("HOME");
    snprintf(out, cap, "%s/.mailrc", h && h[0] ? h : "/home");
}

static void host_port(const char *v, char *host, size_t cap, int *port)
{
    snprintf(host, cap, "%s", v);
    char *colon = strrchr(host, ':');
    if (colon) {
        *colon = 0;
        *port = atoi(colon + 1);
    }
}

bool mail_account_load(struct mail_account *a)
{
    memset(a, 0, sizeof *a);
    a->imap_port = 993;
    a->smtp_port = 465;
    char p[160], line[256];
    rc_path(p, sizeof p);
    FILE *f = fopen(p, "r");
    if (!f)
        return false;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *eq = strchr(line, '=');
        if (!eq)
            continue;
        *eq = 0;
        const char *v = eq + 1;
        if (!strcmp(line, "email"))
            snprintf(a->email, sizeof a->email, "%s", v);
        else if (!strcmp(line, "user"))
            snprintf(a->user, sizeof a->user, "%s", v);
        else if (!strcmp(line, "password"))
            snprintf(a->password, sizeof a->password, "%s", v);
        else if (!strcmp(line, "imap"))
            host_port(v, a->imap_host, sizeof a->imap_host, &a->imap_port);
        else if (!strcmp(line, "smtp"))
            host_port(v, a->smtp_host, sizeof a->smtp_host, &a->smtp_port);
        else if (!strcmp(line, "connect"))
            snprintf(a->connect, sizeof a->connect, "%s", v);
    }
    fclose(f);
    if (!a->user[0])
        snprintf(a->user, sizeof a->user, "%s", a->email);
    return a->email[0] && a->imap_host[0] && a->smtp_host[0];
}

int mail_account_save(const struct mail_account *a)
{
    char p[160];
    rc_path(p, sizeof p);
    unlink(p);
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600); /* the password is in it */
    FILE *f = fd >= 0 ? fdopen(fd, "w") : NULL;
    if (!f) {
        if (fd >= 0)
            close(fd);
        return -1;
    }
    fprintf(f, "email=%s\nuser=%s\npassword=%s\nimap=%s:%d\nsmtp=%s:%d\nconnect=%s\n", a->email, a->user,
            a->password, a->imap_host, a->imap_port, a->smtp_host, a->smtp_port, a->connect);
    return fclose(f) == 0 ? 0 : -1;
}
