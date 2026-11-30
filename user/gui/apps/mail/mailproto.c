/* 2.4: Mail protocol helpers (mailproto.h). Everything here handles
 * server-controlled bytes: lengths are checked, output is bounded. */
#include "mailproto.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

size_t mail_base64(const uint8_t *in, size_t n, char *out, size_t cap)
{
    static const char tab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    if (!cap)
        return 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        if (o + 5 > cap)
            break;
        out[o++] = tab[v >> 18 & 63];
        out[o++] = tab[v >> 12 & 63];
        out[o++] = i + 1 < n ? tab[v >> 6 & 63] : '=';
        out[o++] = i + 2 < n ? tab[v & 63] : '=';
    }
    out[o] = 0;
    return o;
}

bool imap_quote(const char *s, char *out, size_t cap)
{
    size_t o = 0;
    if (cap < 3)
        return false;
    out[o++] = '"';
    for (; *s; s++) {
        if (*s == '\r' || *s == '\n')
            return false;
        if (o + 4 > cap)
            return false;
        if (*s == '"' || *s == '\\')
            out[o++] = '\\';
        out[o++] = *s;
    }
    out[o++] = '"';
    out[o] = 0;
    return true;
}

long imap_literal(const char *line)
{
    size_t n = strlen(line);
    if (n < 3 || line[n - 1] != '}')
        return -1;
    size_t i = n - 1;
    while (i > 0 && isdigit((unsigned char)line[i - 1]))
        i--;
    if (i == 0 || line[i - 1] != '{' || i == n - 1 || n - 1 - i > 9)
        return -1;
    return strtol(line + i, NULL, 10);
}

bool mail_header(const char *hdr, size_t len, const char *name, char *out, size_t cap)
{
    size_t nl = strlen(name);
    if (!cap)
        return false;
    for (size_t i = 0; i < len;) {
        size_t e = i;
        while (e < len && hdr[e] != '\n')
            e++;
        if (e - i > nl && !strncasecmp(hdr + i, name, nl) && hdr[i + nl] == ':') {
            size_t o = 0;
            size_t k = i + nl + 1;
            for (;;) { /* the value, unfolded */
                while (k < e && (hdr[k] == ' ' || hdr[k] == '\t') && o == 0)
                    k++;
                for (; k < e && o + 1 < cap; k++)
                    if (hdr[k] != '\r')
                        out[o++] = hdr[k];
                if (e + 1 < len && (hdr[e + 1] == ' ' || hdr[e + 1] == '\t')) {
                    k = e + 1;
                    e = k;
                    while (e < len && hdr[e] != '\n')
                        e++;
                    continue;
                }
                break;
            }
            out[o] = 0;
            return true;
        }
        i = e + 1;
    }
    out[0] = 0;
    return false;
}

size_t smtp_body(const char *text, char *out, size_t cap)
{
    size_t o = 0;
    bool bol = true;
    for (const char *s = text; *s; s++) {
        if (o + 6 > cap)
            return 0;
        if (*s == '\r')
            continue;
        if (bol && *s == '.')
            out[o++] = '.';
        if (*s == '\n') {
            out[o++] = '\r';
            out[o++] = '\n';
            bol = true;
            continue;
        }
        out[o++] = *s;
        bol = false;
    }
    if (o + 6 > cap)
        return 0;
    if (!bol) {
        out[o++] = '\r';
        out[o++] = '\n';
    }
    memcpy(out + o, ".\r\n", 3);
    o += 3;
    out[o] = 0;
    return o;
}

int smtp_code(const char *line, bool *more)
{
    *more = false;
    if (!isdigit((unsigned char)line[0]) || !isdigit((unsigned char)line[1]) || !isdigit((unsigned char)line[2]))
        return -1;
    *more = line[3] == '-';
    return (line[0] - '0') * 100 + (line[1] - '0') * 10 + (line[2] - '0');
}
