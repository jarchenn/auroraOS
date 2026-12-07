/* 2.4: translatable strings, numbers and dates (gui/i18n.h). */
#include "gui/i18n.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const struct i18n_locale locales[] = {
    { "en", "English (United States)", "en", '.', ',', 0, 0 },
    { "en-GB", "English (United Kingdom)", "en", '.', ',', 1, 1 },
    { "de", "Deutsch (Deutschland)", "de", ',', '.', 2, 1 },
};
static const struct i18n_locale *cur = &locales[0];

#define MAX_MSGS 512
static struct {
    char *id, *str;
} msgs[MAX_MSGS];
static int nmsgs;
static char *catalog;

const struct i18n_locale *i18n_locales(int *count)
{
    *count = (int)(sizeof locales / sizeof locales[0]);
    return locales;
}

const struct i18n_locale *i18n_locale(void) { return cur; }
const char *i18n_name(void) { return cur->name; }

/* Undoes \t, \n and \\ in place. */
static void unescape(char *s)
{
    char *o = s;
    for (; *s; s++) {
        if (*s == '\\' && (s[1] == 't' || s[1] == 'n' || s[1] == '\\')) {
            s++;
            *o++ = *s == 't' ? '\t' : *s == 'n' ? '\n' : '\\';
        } else {
            *o++ = *s;
        }
    }
    *o = 0;
}

int i18n_load_text(const char *text, size_t len)
{
    free(catalog);
    nmsgs = 0;
    catalog = malloc(len + 1);
    if (!catalog)
        return 0;
    memcpy(catalog, text, len);
    catalog[len] = 0;
    for (char *ln = catalog; ln && *ln;) {
        char *nl = strchr(ln, '\n');
        if (nl)
            *nl = 0;
        size_t l = strlen(ln);
        if (l && ln[l - 1] == '\r')
            ln[l - 1] = 0;
        char *tab = strchr(ln, '\t');
        if (ln[0] != '#' && tab && tab != ln && tab[1] && nmsgs < MAX_MSGS) {
            *tab = 0;
            unescape(ln);
            unescape(tab + 1);
            msgs[nmsgs].id = ln;
            msgs[nmsgs].str = tab + 1;
            nmsgs++;
        }
        ln = nl ? nl + 1 : NULL;
    }
    return nmsgs;
}

static void load_catalog(void)
{
    nmsgs = 0;
    if (!strcmp(cur->lang, "en"))
        return; /* the source language */
    char path[96];
    snprintf(path, sizeof path, "/system/share/locale/%s.cat", cur->lang);
    FILE *f = fopen(path, "rb");
    if (!f)
        return;
    static char buf[65536];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    i18n_load_text(buf, n);
}

void i18n_set(const char *name)
{
    for (size_t i = 0; i < sizeof locales / sizeof locales[0]; i++)
        if (name && !strcmp(name, locales[i].name)) {
            cur = &locales[i];
            load_catalog();
            return;
        }
    cur = &locales[0];
    nmsgs = 0;
}

static void locale_file(char *out, size_t cap)
{
    const char *h = getenv("HOME");
    snprintf(out, cap, "%s/.locale", h && h[0] ? h : "/home");
}

void i18n_init(const char *app)
{
    (void)app; /* one catalog per language for every app */
    char name[16] = "en";
    const char *env = getenv("AURORA_LOCALE");
    if (env && env[0]) {
        snprintf(name, sizeof name, "%s", env);
    } else {
        char path[96];
        locale_file(path, sizeof path);
        FILE *f = fopen(path, "r");
        if (f) {
            if (fgets(name, sizeof name, f))
                name[strcspn(name, "\r\n ")] = 0;
            fclose(f);
        }
    }
    i18n_set(name);
}

int i18n_save(const char *name)
{
    char path[96];
    locale_file(path, sizeof path);
    FILE *f = fopen(path, "w");
    if (!f)
        return -1;
    fprintf(f, "%s\n", name);
    return fclose(f) == 0 ? 0 : -1;
}

const char *i18n_get(const char *msgid)
{
    for (int i = 0; i < nmsgs; i++)
        if (!strcmp(msgs[i].id, msgid))
            return msgs[i].str;
    return msgid;
}

/* digits "-1234567.25" (C locale) -> the locale's separators */
static void localize(const char *in, char *out, size_t cap)
{
    const char *dot = strchr(in, '.');
    const char *digits = in + (in[0] == '-');
    size_t intlen = (size_t)((dot ? dot : in + strlen(in)) - digits);
    size_t o = 0;
    if (in[0] == '-' && o + 1 < cap)
        out[o++] = '-';
    for (size_t i = 0; i < intlen && o + 1 < cap; i++) {
        if (i && cur->group && (intlen - i) % 3 == 0 && o + 2 < cap)
            out[o++] = cur->group;
        out[o++] = digits[i];
    }
    if (dot) {
        if (o + 1 < cap)
            out[o++] = cur->decimal;
        for (const char *s = dot + 1; *s && o + 1 < cap; s++)
            out[o++] = *s;
    }
    out[o] = 0;
}

void i18n_number(double v, char *out, size_t cap)
{
    char tmp[64];
    if (v != v || v > 1e15 || v < -1e15 || (v != 0 && v < 1e-9 && v > -1e-9)) {
        snprintf(tmp, sizeof tmp, "%.12g", v); /* exponent form: only the decimal point changes */
        for (char *s = tmp; *s; s++)
            if (*s == '.')
                *s = cur->decimal;
        snprintf(out, cap, "%s", tmp);
        return;
    }
    snprintf(tmp, sizeof tmp, "%.12g", v);
    if (strchr(tmp, 'e')) /* %g chose an exponent below 1e15: print in full */
        snprintf(tmp, sizeof tmp, "%.0f", v);
    localize(tmp, out, cap);
}

void i18n_integer(long long v, char *out, size_t cap)
{
    char tmp[32];
    snprintf(tmp, sizeof tmp, "%lld", v);
    localize(tmp, out, cap);
}

static const char *const months[12] = { N_("Jan"), N_("Feb"), N_("Mar"), N_("Apr"), N_("May"), N_("Jun"),
                                        N_("Jul"), N_("Aug"), N_("Sep"), N_("Oct"), N_("Nov"), N_("Dec") };

/* UTC broken-down time without the C library (gmtime_r is not portable to
 * the Windows host compiler); days to civil date after H. Hinnant. */
struct utc {
    int tm_year, tm_mon, tm_mday, tm_hour, tm_min;
};

static void utc_of(int64_t t, struct utc *u)
{
    int64_t days = t / 86400, rem = t % 86400;
    if (rem < 0) {
        rem += 86400;
        days--;
    }
    u->tm_hour = (int)(rem / 3600);
    u->tm_min = (int)(rem / 60 % 60);
    days += 719468;
    int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    int64_t doe = days - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int64_t d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    u->tm_year = (int)(yoe + era * 400 + (m <= 2)) - 1900;
    u->tm_mon = (int)m - 1;
    u->tm_mday = (int)d;
}

void i18n_date(int64_t t, char *out, size_t cap)
{
    struct utc tm;
    utc_of(t, &tm);
    if (cur->date == 2)
        snprintf(out, cap, "%02d.%02d.%04d", tm.tm_mday, tm.tm_mon + 1, tm.tm_year + 1900);
    else if (cur->date == 1)
        snprintf(out, cap, "%d %s %04d", tm.tm_mday, _(months[tm.tm_mon]), tm.tm_year + 1900);
    else
        snprintf(out, cap, "%s %d, %04d", _(months[tm.tm_mon]), tm.tm_mday, tm.tm_year + 1900);
}

void i18n_datetime(int64_t t, char *out, size_t cap)
{
    struct utc tm;
    utc_of(t, &tm);
    char d[48];
    i18n_date(t, d, sizeof d);
    if (cur->hour24)
        snprintf(out, cap, "%s%s %02d:%02d", d, cur->date == 2 ? "," : "", tm.tm_hour, tm.tm_min);
    else
        snprintf(out, cap, "%s %d:%02d %s", d, tm.tm_hour % 12 ? tm.tm_hour % 12 : 12, tm.tm_min,
                 tm.tm_hour < 12 ? "AM" : "PM");
}
