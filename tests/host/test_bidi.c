/* 1.6: the bidi algorithm (user/gui/common/bidi.c) against Unicode's
 * conformance test BidiCharacterTest.txt (17.0.0, pinned by
 * tools/fetch_deps.py): every line's paragraph level, per-character levels
 * after L1, and visual order after L2. */
#include "harness.h"
#include "gui/bidi.h"
#include <stdlib.h>

const char *t_suite = "bidi";

TEST(classes)
{
    CHECK_EQ(bidi_class_of('A'), BIDI_L);
    CHECK_EQ(bidi_class_of(0x05D0), BIDI_R);   /* HEBREW LETTER ALEF */
    CHECK_EQ(bidi_class_of(0x0627), BIDI_AL);  /* ARABIC LETTER ALEF */
    CHECK_EQ(bidi_class_of(0x0661), BIDI_AN);  /* ARABIC-INDIC DIGIT ONE */
    CHECK_EQ(bidi_class_of('1'), BIDI_EN);
    CHECK_EQ(bidi_class_of(' '), BIDI_WS);
    CHECK_EQ(bidi_class_of(0x2029), BIDI_B);
    CHECK_EQ(bidi_class_of(0x2067), BIDI_RLI);
    CHECK_EQ(bidi_class_of(0x0300), BIDI_NSM);
    CHECK_EQ(bidi_class_of(0x3042), BIDI_L);   /* HIRAGANA A */
    CHECK_EQ(bidi_class_of(0x10FFFF + 1), BIDI_L);
    CHECK_EQ(bidi_class_of(0x07BF), BIDI_AL); /* unassigned (Thaana block): AL by @missing */
    CHECK_EQ(bidi_mirror('('), ')');
    CHECK_EQ(bidi_mirror('A'), 0);
}

TEST(simple)
{
    /* "abc ALEF BET": two runs; the Hebrew run is reversed. */
    uint32_t t[] = { 'a', 'b', ' ', 0x05D0, 0x05D1 };
    uint8_t lv[5];
    uint32_t ord[5];
    CHECK_EQ(bidi_resolve(t, 5, BIDI_DIR_AUTO, lv), 0);
    CHECK_EQ(lv[3], 1);
    CHECK_EQ(bidi_reorder_line(t, 5, 0, lv, ord, false), 5);
    CHECK_EQ(ord[3], 4);
    CHECK_EQ(ord[4], 3);
    CHECK(bidi_needed(t, 5));
    CHECK(!bidi_needed(t, 3));
    CHECK_EQ(bidi_resolve(t, 0, BIDI_DIR_RTL, lv), 1);
    CHECK_EQ(bidi_resolve(t, BIDI_MAX_LEN + 1, BIDI_DIR_AUTO, NULL), -1);
}

static int parse_hex_list(char *s, uint32_t *out, int max)
{
    int n = 0;
    char *end;
    for (;;) {
        while (*s == ' ')
            s++;
        if (!*s)
            break;
        unsigned long v = strtoul(s, &end, 16);
        if (end == s || n >= max)
            return -1;
        out[n++] = (uint32_t)v;
        s = end;
    }
    return n;
}

static long long lines_run, lines_ok, level_fail, order_fail, para_fail;

TEST(conformance)
{
    /* tests/host/test_bidi.c -> repository root */
    char path[1024];
    const char *f = __FILE__;
    const char *cut = strstr(f, "tests");
    size_t pre = cut ? (size_t)(cut - f) : 0;
    snprintf(path, sizeof path, "%.*sthird_party/ucd_bidi_test-17.0.0/BidiCharacterTest.txt", (int)pre, f);
    FILE *fp = fopen(path, "rb");
    CHECK(fp != NULL);
    if (!fp)
        return;
    static char line[16384];
    static uint32_t cps[1024], want_order[1024], got_order[1024];
    static uint8_t lv[1024];
    static int want_lv[1024];
    while (fgets(line, sizeof line, fp)) {
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r')
            continue;
        line[strcspn(line, "\r\n")] = 0;
        char *fld[5];
        int nf = 0;
        char *p = line;
        fld[nf++] = p;
        while (*p && nf < 5) {
            if (*p == ';') {
                *p = 0;
                fld[nf++] = p + 1;
            }
            p++;
        }
        if (nf != 5)
            continue;
        int n = parse_hex_list(fld[0], cps, 1024);
        if (n <= 0)
            continue;
        int dir = atoi(fld[1]);
        int want_para = atoi(fld[2]);
        int nl = 0;
        for (char *q = strtok(fld[3], " "); q && nl < 1024; q = strtok(NULL, " "))
            want_lv[nl++] = q[0] == 'x' ? -1 : atoi(q);
        int no = 0;
        for (char *q = strtok(fld[4], " "); q && no < 1024; q = strtok(NULL, " "))
            want_order[no++] = (uint32_t)atoi(q);
        lines_run++;
        int para = bidi_resolve(cps, (size_t)n, dir, lv);
        size_t m = bidi_reorder_line(cps, (size_t)n, para, lv, got_order, true);
        bool ok = true;
        if (para != want_para) {
            para_fail++;
            ok = false;
        }
        bool lok = nl == n;
        for (int i = 0; i < n && lok; i++)
            if ((want_lv[i] < 0) != (lv[i] == BIDI_REMOVED) || (want_lv[i] >= 0 && want_lv[i] != lv[i]))
                lok = false;
        if (!lok) {
            if (level_fail < 5)
                fprintf(stderr, "  level mismatch: %s\n", fld[0]);
            level_fail++;
            ok = false;
        }
        bool ook = (int)m == no;
        for (int i = 0; i < no && ook; i++)
            if (got_order[i] != want_order[i])
                ook = false;
        if (!ook) {
            order_fail++;
            ok = false;
        }
        lines_ok += ok;
        CHECK(ok); /* one check per conformance line */
    }
    fclose(fp);
    printf("  BidiCharacterTest: %lld/%lld lines pass (paragraph %lld, levels %lld, order %lld failures)\n",
           lines_ok, lines_run, para_fail, level_fail, order_fail);
    CHECK(lines_run > 90000);
    CHECK_EQ(lines_ok, lines_run);
}

void run_tests(void)
{
    RUN(classes);
    RUN(simple);
    RUN(conformance);
}
