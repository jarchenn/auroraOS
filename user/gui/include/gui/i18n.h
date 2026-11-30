#ifndef AURORA_GUI_I18N_H
#define AURORA_GUI_I18N_H
/* 2.4: translatable UI strings and locale-aware numbers and dates
 * (user/gui/common/i18n.c, D-2.4-8).
 *
 * The locale comes from $AURORA_LOCALE, else the first line of
 * ~/.locale (Settings > Language writes it), else "en". Strings are looked
 * up in /system/share/locale/<language>.cat: lines "English<TAB>
 * translation" (UTF-8; \t and \n escapes; # comments). A missing catalog
 * or entry gives the English text. */
#include <stddef.h>
#include <stdint.h>

struct i18n_locale {
    const char *name;      /* "en", "en-GB", "de" */
    const char *label;     /* shown in Settings */
    const char *lang;      /* catalog name */
    char decimal;          /* '.' or ',' */
    char group;            /* thousands separator: ',' '.' or 0 */
    int date;              /* 0 "Nov 30, 2026", 1 "30 Nov 2026", 2 "30.11.2026" */
    int hour24;            /* 1: 14:05, 0: 2:05 PM */
};

void i18n_init(const char *app);           /* loads the locale and its catalog */
void i18n_set(const char *name);           /* switches (tests, Settings) */
const char *i18n_name(void);
const struct i18n_locale *i18n_locale(void);
const struct i18n_locale *i18n_locales(int *count);
const char *i18n_get(const char *msgid);   /* the translation, or msgid */
#define _(s) i18n_get(s)
#define N_(s) (s)                          /* marks a string for the catalog, translated later */
/* Formats with the locale's separators: up to 12 significant digits,
 * no exponent below 1e15. */
void i18n_number(double v, char *out, size_t cap);
void i18n_integer(long long v, char *out, size_t cap);
/* Seconds since 1970 (UTC; Aurora has no time zones yet). */
void i18n_date(int64_t t, char *out, size_t cap);
void i18n_datetime(int64_t t, char *out, size_t cap);
/* Writes the user's choice to ~/.locale. 0 on success. */
int i18n_save(const char *name);
/* Parses one catalog text (host tests); returns the number of entries. */
int i18n_load_text(const char *text, size_t len);

#endif
