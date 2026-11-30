/* 2.4: IPP message encoding and decoding (ipp.h). The response comes from
 * the network: every length is checked against what is left. */
#include "ipp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct wbuf {
    uint8_t *p;
    size_t n, cap;
    bool bad;
};

static void put(struct wbuf *w, const void *d, size_t n)
{
    if (w->bad || w->n + n > w->cap) {
        w->bad = true;
        return;
    }
    memcpy(w->p + w->n, d, n);
    w->n += n;
}

static void put8(struct wbuf *w, uint8_t v) { put(w, &v, 1); }

static void put16(struct wbuf *w, uint16_t v)
{
    uint8_t b[2] = { (uint8_t)(v >> 8), (uint8_t)v };
    put(w, b, 2);
}

static void put32(struct wbuf *w, uint32_t v)
{
    uint8_t b[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    put(w, b, 4);
}

static void attr(struct wbuf *w, uint8_t tag, const char *name, const char *value)
{
    size_t nl = strlen(name), vl = strlen(value);
    if (nl > 1023 || vl > 1023) {
        w->bad = true;
        return;
    }
    put8(w, tag);
    put16(w, (uint16_t)nl);
    put(w, name, nl);
    put16(w, (uint16_t)vl);
    put(w, value, vl);
}

size_t ipp_print_job(uint8_t *out, size_t cap, uint32_t request_id, const char *printer_uri, const char *user,
                     const char *job_name, const char *format)
{
    struct wbuf w = { out, 0, cap, false };
    put16(&w, 0x0101); /* IPP/1.1 */
    put16(&w, IPP_OP_PRINT_JOB);
    put32(&w, request_id);
    put8(&w, IPP_TAG_OPERATION);
    attr(&w, IPP_TAG_CHARSET, "attributes-charset", "utf-8");
    attr(&w, IPP_TAG_LANGUAGE, "attributes-natural-language", "en");
    attr(&w, IPP_TAG_URI, "printer-uri", printer_uri);
    attr(&w, IPP_TAG_NAME, "requesting-user-name", user);
    attr(&w, IPP_TAG_NAME, "job-name", job_name);
    attr(&w, IPP_TAG_MIMETYPE, "document-format", format);
    put8(&w, IPP_TAG_END);
    return w.bad ? 0 : w.n;
}

static uint32_t be(const uint8_t *p, int n)
{
    uint32_t v = 0;
    for (int i = 0; i < n; i++)
        v = v << 8 | p[i];
    return v;
}

bool ipp_parse_response(const uint8_t *in, size_t len, struct ipp_response *r)
{
    memset(r, 0, sizeof *r);
    r->job_id = r->job_state = -1;
    if (len < 9)
        return false;
    r->version = (uint16_t)be(in, 2);
    r->status = (uint16_t)be(in + 2, 2);
    r->request_id = be(in + 4, 4);
    size_t i = 8;
    char name[64] = "";
    while (i < len) {
        uint8_t tag = in[i++];
        if (tag == IPP_TAG_END)
            return true;
        if (tag < 0x10) /* a delimiter: the next attribute group */
            continue;
        if (i + 2 > len)
            return false;
        size_t nl = be(in + i, 2);
        i += 2;
        if (i + nl + 2 > len)
            return false;
        if (nl) { /* nl == 0: another value of the same attribute */
            size_t k = nl < sizeof name ? nl : sizeof name - 1;
            memcpy(name, in + i, k);
            name[k] = 0;
        }
        i += nl;
        size_t vl = be(in + i, 2);
        i += 2;
        if (i + vl > len)
            return false;
        const uint8_t *v = in + i;
        if ((tag == IPP_TAG_INTEGER || tag == IPP_TAG_ENUM) && vl == 4) {
            if (!strcmp(name, "job-id"))
                r->job_id = (int32_t)be(v, 4);
            else if (!strcmp(name, "job-state"))
                r->job_state = (int32_t)be(v, 4);
        } else if (tag == IPP_TAG_TEXT && !strcmp(name, "status-message")) {
            size_t k = vl < sizeof r->message ? vl : sizeof r->message - 1;
            memcpy(r->message, v, k);
            r->message[k] = 0;
        }
        i += vl;
    }
    return false; /* no end-of-attributes tag */
}

bool ipp_split_uri(const char *uri, char *host, size_t hcap, uint16_t *port, char *path, size_t pcap)
{
    const char *s;
    if (!strncmp(uri, "ipp://", 6))
        s = uri + 6;
    else if (!strncmp(uri, "http://", 7))
        s = uri + 7;
    else
        return false;
    const char *slash = strchr(s, '/');
    size_t hl = slash ? (size_t)(slash - s) : strlen(s);
    const char *colon = memchr(s, ':', hl);
    size_t nl = colon ? (size_t)(colon - s) : hl;
    if (!nl || nl >= hcap)
        return false;
    memcpy(host, s, nl);
    host[nl] = 0;
    *port = 631;
    if (colon) {
        long p = strtol(colon + 1, NULL, 10);
        if (p <= 0 || p > 65535)
            return false;
        *port = (uint16_t)p;
    }
    if (snprintf(path, pcap, "%s", slash ? slash : "/") >= (int)pcap)
        return false;
    return true;
}
