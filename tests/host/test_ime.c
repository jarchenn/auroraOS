/* 1.6: the kana input method (user/gui/server/ime_kana.c): romaji to
 * hiragana (doubled consonants, n rules, palatal combinations, literal
 * fallbacks), conversion through the shipped dictionary
 * (initramfs/system/share/ime/kana.dict), candidate cycling and commit,
 * katakana, editing keys. The engine is compiled into this test with the
 * framework's two callbacks replaced by recorders. */
#include "harness.h"
#include <stdlib.h>

static const char *dict_path(void)
{
    static char path[1024];
    const char *f = __FILE__;
    const char *cut = strstr(f, "tests");
    snprintf(path, sizeof path, "%.*sinitramfs/system/share/ime/kana.dict", (int)(cut ? cut - f : 0), f);
    return path;
}
#define KANA_DICT_PATH dict_path()
#include "../../user/gui/server/ime_kana.c"

const char *t_suite = "ime";

static char committed[512];
static int changes;
void ime_commit(const char *utf8) { strncat(committed, utf8, sizeof committed - strlen(committed) - 1); }
void ime_changed(void) { changes++; }

/* UTF-8 helpers (the desktop's live in text.c, which pulls in the font
 * stack; these are equivalent for valid input). */
uint32_t utf8_decode(const char *s, size_t n, size_t *len)
{
    const uint8_t *u = (const uint8_t *)s;
    *len = 1;
    if (!n)
        return 0xFFFD;
    if (u[0] < 0x80)
        return u[0];
    int need = (u[0] & 0xE0) == 0xC0 ? 1 : (u[0] & 0xF0) == 0xE0 ? 2 : 3;
    if ((size_t)need >= n)
        return 0xFFFD;
    uint32_t cp = u[0] & (0x3F >> need);
    for (int i = 1; i <= need; i++)
        cp = cp << 6 | (u[i] & 0x3F);
    *len = (size_t)need + 1;
    return cp;
}
size_t utf8_encode(uint32_t cp, char out[4])
{
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | cp >> 6);
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    out[0] = (char)(0xE0 | cp >> 12);
    out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
}
size_t utf8_prev(const char *s, size_t i)
{
    if (!i)
        return 0;
    size_t k = i - 1;
    while (k > 0 && ((uint8_t)s[k] & 0xC0) == 0x80)
        k--;
    return k;
}

static bool feed_key(uint16_t key, char ch)
{
    struct key_out o;
    memset(&o, 0, sizeof o);
    o.key.key = key;
    o.key.ascii = (uint8_t)ch;
    o.key.pressed = true;
    if (key == KEY_CHAR) {
        o.text[0] = ch;
        o.text[1] = 0;
    }
    return ime_kana.key(&o);
}

static void type(const char *s)
{
    for (; *s; s++)
        feed_key(KEY_CHAR, *s);
}

static const char *pre(void) { return ime_kana.preedit(); }

TEST(romaji)
{
    static const struct { const char *in, *out; } cases[] = {
        { "aiueo", "あいうえお" }, { "kakikukeko", "かきくけこ" }, { "shisitsutu", "ししつつ" },
        { "chachuchocha", "ちゃちゅちょちゃ" }, { "kitte", "きって" }, { "zasshi", "ざっし" },
        { "konnnichiha", "こんにちは" }, { "shinbun", "しんぶん" }, { "kan'i", "かんい" },
        { "kyouto", "きょうと" }, { "ryokou", "りょこう" }, { "fuji", "ふじ" }, { "nya", "にゃ" },
        { "ra-men", "らーめん" }, { "q", "q" }, { "xtu", "っ" }, { "wo", "を" },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        ime_kana.reset();
        type(cases[i].in);
        convert_roma(true); /* what Space/Enter do first */
        if (strcmp(pre(), cases[i].out))
            fprintf(stderr, "  romaji %s -> %s (want %s)\n", cases[i].in, pre(), cases[i].out);
        CHECK_STR(pre(), cases[i].out);
    }
}

TEST(convert_and_commit)
{
    committed[0] = 0;
    ime_kana.reset();
    type("nihongo");
    CHECK_STR(pre(), "にほんご");
    CHECK(feed_key(KEY_CHAR, ' '));          /* convert */
    CHECK_STR(pre(), "日本語");
    const char *c[9];
    int sel = -1;
    int n = ime_kana.candidates(c, 9, &sel);
    CHECK_EQ(n, 3);                           /* 日本語, にほんご, ニホンゴ */
    CHECK_EQ(sel, 0);
    CHECK_STR(c[2], "ニホンゴ");
    CHECK(feed_key(KEY_CHAR, ' '));          /* next candidate */
    CHECK_STR(pre(), "にほんご");
    CHECK(feed_key(KEY_UP, 0));              /* back */
    CHECK_STR(pre(), "日本語");
    CHECK(feed_key(KEY_ENTER, 0));
    CHECK_STR(committed, "日本語");
    CHECK_STR(pre(), "");
    /* A word with several dictionary candidates; pick the second by number. */
    committed[0] = 0;
    type("kanji ");
    CHECK(ime_kana.candidates(c, 9, &sel) >= 4);
    CHECK(feed_key(KEY_CHAR, '2'));
    CHECK_STR(committed, "感じ");
}

TEST(editing)
{
    committed[0] = 0;
    ime_kana.reset();
    CHECK(!feed_key(KEY_CHAR, ' '));         /* empty: a plain space goes through */
    CHECK(!feed_key(KEY_ENTER, 0));
    type("sekai");
    CHECK(feed_key(KEY_BACKSPACE, 0));
    CHECK_STR(pre(), "せか");
    CHECK(feed_key(KEY_ESC, 0));
    CHECK_STR(pre(), "");
    CHECK_STR(committed, "");
    type("sekai ");
    CHECK_STR(pre(), "世界");
    CHECK(feed_key(KEY_ESC, 0));             /* back from conversion to kana */
    CHECK_STR(pre(), "せかい");
    CHECK(feed_key(KEY_ENTER, 0));
    CHECK_STR(committed, "せかい");
    /* An unknown reading: kana, then katakana. */
    committed[0] = 0;
    type("pyuu ");
    const char *c[9];
    int sel;
    CHECK_EQ(ime_kana.candidates(c, 9, &sel), 2);
    feed_key(KEY_CHAR, ' ');
    feed_key(KEY_ENTER, 0);
    CHECK_STR(committed, "ピュウ");
    /* Ctrl shortcuts commit the composition and pass through. */
    committed[0] = 0;
    type("ok");
    struct key_out o;
    memset(&o, 0, sizeof o);
    o.key.key = KEY_CHAR;
    o.key.ascii = 's';
    o.key.mods = MOD_CTRL;
    o.key.pressed = true;
    CHECK(!ime_kana.key(&o));
    CHECK_STR(committed, "おk");
    CHECK(changes > 0);
}

void run_tests(void)
{
    RUN(romaji);
    RUN(convert_and_commit);
    RUN(editing);
}
