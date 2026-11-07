/* The "kana" input method (1.6): romaji typed on a Latin keyboard become
 * hiragana as you type (wapuro romanization: ka, shi/si, tsu/tu, kya, a
 * doubled consonant gives a small tsu, nn / n' / n before a consonant give
 * n). Space converts the whole composition: candidates come from
 * /system/share/ime/kana.dict ("reading<TAB>candidate candidate ..."),
 * followed by the hiragana and katakana spellings; Space or Down picks the
 * next one, Up the previous, 1-9 one directly. Enter commits; Escape goes
 * back from conversion to kana, then discards; Backspace edits. */
#include "ime.h"
#include "lib.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef KANA_DICT_PATH
#define KANA_DICT_PATH "/system/share/ime/kana.dict"
#endif
#define PRE_MAX 96   /* bytes of kana */
#define ROMA_MAX 8
#define CAND_MAX 9

static char kana[PRE_MAX];      /* hiragana composed so far */
static char roma[ROMA_MAX];     /* romaji not yet converted */
static char shown[PRE_MAX + ROMA_MAX];
static bool converting;
static int cand_sel, ncand;
static char cand[CAND_MAX][PRE_MAX];

/* ---- romaji table ----------------------------------------------------------------- */

struct romaji {
    const char *in;
    const char *out;
};

static const struct romaji table[] = {
    { "a", "あ" }, { "i", "い" }, { "u", "う" }, { "e", "え" }, { "o", "お" },
    { "ka", "か" }, { "ki", "き" }, { "ku", "く" }, { "ke", "け" }, { "ko", "こ" },
    { "kya", "きゃ" }, { "kyu", "きゅ" }, { "kyo", "きょ" },
    { "sa", "さ" }, { "si", "し" }, { "shi", "し" }, { "su", "す" }, { "se", "せ" }, { "so", "そ" },
    { "sha", "しゃ" }, { "shu", "しゅ" }, { "sho", "しょ" }, { "sya", "しゃ" }, { "syu", "しゅ" }, { "syo", "しょ" },
    { "ta", "た" }, { "ti", "ち" }, { "chi", "ち" }, { "tu", "つ" }, { "tsu", "つ" }, { "te", "て" }, { "to", "と" },
    { "cha", "ちゃ" }, { "chu", "ちゅ" }, { "cho", "ちょ" }, { "tya", "ちゃ" }, { "tyu", "ちゅ" }, { "tyo", "ちょ" },
    { "na", "な" }, { "ni", "に" }, { "nu", "ぬ" }, { "ne", "ね" }, { "no", "の" },
    { "nya", "にゃ" }, { "nyu", "にゅ" }, { "nyo", "にょ" }, { "nn", "ん" }, { "n'", "ん" },
    { "ha", "は" }, { "hi", "ひ" }, { "hu", "ふ" }, { "fu", "ふ" }, { "he", "へ" }, { "ho", "ほ" },
    { "hya", "ひゃ" }, { "hyu", "ひゅ" }, { "hyo", "ひょ" },
    { "fa", "ふぁ" }, { "fi", "ふぃ" }, { "fe", "ふぇ" }, { "fo", "ふぉ" },
    { "ma", "ま" }, { "mi", "み" }, { "mu", "む" }, { "me", "め" }, { "mo", "も" },
    { "mya", "みゃ" }, { "myu", "みゅ" }, { "myo", "みょ" },
    { "ya", "や" }, { "yu", "ゆ" }, { "yo", "よ" },
    { "ra", "ら" }, { "ri", "り" }, { "ru", "る" }, { "re", "れ" }, { "ro", "ろ" },
    { "rya", "りゃ" }, { "ryu", "りゅ" }, { "ryo", "りょ" },
    { "wa", "わ" }, { "wo", "を" },
    { "ga", "が" }, { "gi", "ぎ" }, { "gu", "ぐ" }, { "ge", "げ" }, { "go", "ご" },
    { "gya", "ぎゃ" }, { "gyu", "ぎゅ" }, { "gyo", "ぎょ" },
    { "za", "ざ" }, { "zi", "じ" }, { "ji", "じ" }, { "zu", "ず" }, { "ze", "ぜ" }, { "zo", "ぞ" },
    { "ja", "じゃ" }, { "ju", "じゅ" }, { "jo", "じょ" }, { "zya", "じゃ" }, { "zyu", "じゅ" }, { "zyo", "じょ" },
    { "jya", "じゃ" }, { "jyu", "じゅ" }, { "jyo", "じょ" },
    { "da", "だ" }, { "di", "ぢ" }, { "du", "づ" }, { "de", "で" }, { "do", "ど" },
    { "ba", "ば" }, { "bi", "び" }, { "bu", "ぶ" }, { "be", "べ" }, { "bo", "ぼ" },
    { "bya", "びゃ" }, { "byu", "びゅ" }, { "byo", "びょ" },
    { "pa", "ぱ" }, { "pi", "ぴ" }, { "pu", "ぷ" }, { "pe", "ぺ" }, { "po", "ぽ" },
    { "pya", "ぴゃ" }, { "pyu", "ぴゅ" }, { "pyo", "ぴょ" },
    { "vu", "ゔ" },
    { "xa", "ぁ" }, { "xi", "ぃ" }, { "xu", "ぅ" }, { "xe", "ぇ" }, { "xo", "ぉ" },
    { "la", "ぁ" }, { "li", "ぃ" }, { "lu", "ぅ" }, { "le", "ぇ" }, { "lo", "ぉ" },
    { "xtu", "っ" }, { "ltu", "っ" }, { "xya", "ゃ" }, { "xyu", "ゅ" }, { "xyo", "ょ" },
    { "-", "ー" }, { ",", "、" }, { ".", "。" }, { "[", "「" }, { "]", "」" }, { "?", "？" }, { "!", "！" },
};

static bool is_vowel(char c) { return c == 'a' || c == 'i' || c == 'u' || c == 'e' || c == 'o'; }

static void append_kana(const char *k)
{
    size_t n = strlen(kana), m = strlen(k);
    if (n + m < sizeof kana) {
        memcpy(kana + n, k, m + 1);
    }
}

/* Converts as much of roma[] as possible. */
static void convert_roma(bool flush)
{
    for (;;) {
        size_t n = strlen(roma);
        if (!n)
            return;
        /* Doubled consonant (not n): small tsu. */
        if (n >= 2 && roma[0] == roma[1] && roma[0] != 'n' && roma[0] >= 'a' && roma[0] <= 'z' && !is_vowel(roma[0])) {
            append_kana("っ");
            memmove(roma, roma + 1, n);
            continue;
        }
        /* n before a consonant other than y: n. */
        if (n >= 2 && roma[0] == 'n' && !is_vowel(roma[1]) && roma[1] != 'y' && roma[1] != 'n' && roma[1] != '\'') {
            append_kana("ん");
            memmove(roma, roma + 1, n);
            continue;
        }
        bool prefix = false;
        const struct romaji *exact = NULL;
        for (size_t i = 0; i < ARRAY_LEN(table); i++) {
            if (!strncmp(table[i].in, roma, n)) {
                if (table[i].in[n] == 0)
                    exact = &table[i];
                else
                    prefix = true;
            }
        }
        if (exact && !(prefix && !flush)) {
            append_kana(exact->out);
            roma[0] = 0;
            return;
        }
        if (prefix && !flush)
            return; /* wait for more */
        if (exact) {
            append_kana(exact->out);
            roma[0] = 0;
            return;
        }
        if (flush && n == 1 && roma[0] == 'n') {
            append_kana("ん");
            roma[0] = 0;
            return;
        }
        /* No entry starts with this: the first letter stays as typed. */
        char lit[2] = { roma[0], 0 };
        append_kana(lit);
        memmove(roma, roma + 1, n);
    }
}

/* ---- dictionary ---------------------------------------------------------------------- */

static char *dict;
static bool dict_tried;

static void load_dict(void)
{
    if (dict_tried)
        return;
    dict_tried = true;
    FILE *f = fopen(KANA_DICT_PATH, "rb");
    if (!f)
        return;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n > 0 && n < (1l << 20) && (dict = malloc((size_t)n + 1))) {
        if (fread(dict, 1, (size_t)n, f) != (size_t)n) {
            free(dict);
            dict = NULL;
        } else {
            dict[n] = 0;
        }
    }
    fclose(f);
}

static void add_cand(const char *c, size_t len)
{
    if (ncand >= CAND_MAX || len == 0 || len >= PRE_MAX)
        return;
    for (int i = 0; i < ncand; i++)
        if (strlen(cand[i]) == len && !memcmp(cand[i], c, len))
            return;
    memcpy(cand[ncand], c, len);
    cand[ncand][len] = 0;
    ncand++;
}

static void to_katakana(const char *in, char *out, size_t cap)
{
    size_t o = 0;
    for (size_t i = 0; in[i] && o + 4 < cap;) {
        size_t len;
        uint32_t cp = utf8_decode(in + i, strlen(in + i), &len);
        if (cp >= 0x3041 && cp <= 0x3096)
            cp += 0x60;
        o += utf8_encode(cp, out + o);
        i += len;
    }
    out[o] = 0;
}

static void build_candidates(void)
{
    ncand = 0;
    load_dict();
    size_t kl = strlen(kana);
    for (const char *line = dict; line && *line;) {
        const char *end = strchr(line, '\n');
        size_t ll = end ? (size_t)(end - line) : strlen(line);
        const char *tab = memchr(line, '\t', ll);
        if (tab && (size_t)(tab - line) == kl && !memcmp(line, kana, kl)) {
            const char *p = tab + 1, *stop = line + ll;
            while (p < stop) {
                const char *sp = memchr(p, ' ', (size_t)(stop - p));
                const char *e = sp ? sp : stop;
                if (e > p && e[-1] == '\r')
                    add_cand(p, (size_t)(e - 1 - p));
                else
                    add_cand(p, (size_t)(e - p));
                p = e + 1;
            }
        }
        line = end ? end + 1 : NULL;
    }
    add_cand(kana, kl);
    char kat[PRE_MAX];
    to_katakana(kana, kat, sizeof kat);
    add_cand(kat, strlen(kat));
    cand_sel = 0;
}

/* ---- engine ---------------------------------------------------------------------------- */

static void reset(void)
{
    kana[0] = roma[0] = 0;
    converting = false;
    ncand = cand_sel = 0;
}

static const char *preedit(void)
{
    if (converting && ncand)
        return cand[cand_sel];
    snprintf(shown, sizeof shown, "%s%s", kana, roma);
    return shown;
}

static int candidates(const char **out, int max, int *selected)
{
    if (!converting) {
        *selected = -1;
        return 0;
    }
    int n = MIN(ncand, max);
    for (int i = 0; i < n; i++)
        out[i] = cand[i];
    *selected = cand_sel;
    return n;
}

static void commit_all(void)
{
    convert_roma(true);
    char out[PRE_MAX];
    str_copy(out, preedit(), sizeof out);
    reset();
    ime_commit(out);
    ime_changed();
}

static bool key(const struct key_out *o)
{
    const struct key_event *e = &o->key;
    bool empty = !kana[0] && !roma[0];
    if (e->mods & (MOD_CTRL | MOD_ALT)) {
        if (!empty)
            commit_all();
        return false; /* shortcuts go through */
    }
    if (converting) {
        if (e->key == KEY_CHAR && e->ascii == ' ') {
            cand_sel = (cand_sel + 1) % MAX(ncand, 1);
            ime_changed();
            return true;
        }
        if (e->key == KEY_DOWN || e->key == KEY_UP) {
            cand_sel = (cand_sel + (e->key == KEY_DOWN ? 1 : ncand - 1)) % MAX(ncand, 1);
            ime_changed();
            return true;
        }
        if (e->key == KEY_CHAR && e->ascii >= '1' && e->ascii <= '9' && e->ascii - '1' < ncand) {
            cand_sel = e->ascii - '1';
            commit_all();
            return true;
        }
        if (e->key == KEY_ENTER) {
            commit_all();
            return true;
        }
        if (e->key == KEY_ESC || e->key == KEY_BACKSPACE) {
            converting = false;
            ime_changed();
            return true;
        }
        /* Anything else: commit the candidate, then handle the key. */
        commit_all();
        empty = true;
    }
    if (e->key == KEY_CHAR && o->text[0] && !o->text[1]) {
        char c = o->text[0];
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
        bool roman = (c >= 'a' && c <= 'z') || c == '-' || c == ',' || c == '.' || c == '[' || c == ']' ||
                     c == '\'' || c == '?' || c == '!';
        if (c == ' ') {
            if (empty)
                return false; /* a plain space */
            convert_roma(true);
            build_candidates();
            converting = true;
            ime_changed();
            return true;
        }
        if (roman) {
            size_t n = strlen(roma);
            if (n + 1 < sizeof roma) {
                roma[n] = c;
                roma[n + 1] = 0;
            }
            convert_roma(false);
            ime_changed();
            return true;
        }
        if (!empty)
            commit_all();
        return false;
    }
    if (empty)
        return false;
    switch (e->key) {
    case KEY_ENTER:
        commit_all();
        return true;
    case KEY_ESC:
        reset();
        ime_changed();
        return true;
    case KEY_BACKSPACE: {
        size_t n = strlen(roma);
        if (n)
            roma[n - 1] = 0;
        else
            kana[utf8_prev(kana, strlen(kana))] = 0;
        ime_changed();
        return true;
    }
    default:
        commit_all();
        return false;
    }
}

const struct ime_engine ime_kana = {
    .name = "kana",
    .label = "Japanese (romaji to kana)",
    .badge = "\xE3\x81\x82", /* hiragana a */
    .reset = reset,
    .key = key,
    .preedit = preedit,
    .candidates = candidates,
};
