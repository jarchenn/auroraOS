/* 2.4: the portable parts of the new apps: the calculator's evaluator,
 * the code editor's highlighter, locale formatting and catalogs, the
 * mail protocol helpers (tools/build.py adds their sources). */
#include "harness.h"
#include "../../user/gui/apps/calculator/calc_eval.h"
#include "../../user/gui/apps/code/syntax.h"
#include "../../user/gui/apps/mail/mailproto.h"
#include "gui/i18n.h"
#include "../../user/print/ipp.h"
#include <math.h>
#include <stdlib.h>

const char *t_suite = "apps24";

static double ev(const char *s, int *err)
{
    double v = -12345;
    *err = calc_eval(s, &v);
    return v;
}

TEST(calc_values)
{
    int e;
    CHECK(ev("1+2*3", &e) == 7 && e == CALC_OK);
    CHECK(ev("(1+2)*3", &e) == 9);
    CHECK(ev("12*(3+4)-5/2", &e) == 81.5);
    CHECK(ev("2^3^2", &e) == 512);          /* right-associative */
    CHECK(ev("-2^2", &e) == 4); /* documented: the sign binds tighter than ^, (-2)^2 */
    CHECK(ev("7%3", &e) == 1);
    CHECK(ev("--3", &e) == 3);
    CHECK(ev("1,5+1", &e) == 2.5);          /* the German decimal comma */
    CHECK(ev("3\xC3\x97" "4", &e) == 12);   /* U+00D7 */
    CHECK(ev("8\xC3\xB7" "2", &e) == 4);    /* U+00F7 */
    CHECK(ev("5\xE2\x88\x92" "7", &e) == -2); /* U+2212 */
    CHECK(ev(" 2 x 3 ", &e) == 6 && e == CALC_OK);
    CHECK(ev("0*-1", &e) == 0 && !signbit(ev("0*-1", &e)));
}

TEST(calc_errors)
{
    int e;
    static const char *const bad[] = { "", "   ", "1+", "(1", "1)", "*2", ".", "1..2", "2(3)", "abc", "1/0", "5%0",
                                       "10^400", "((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((1" };
    static const int want[] = { CALC_EEMPTY, CALC_EEMPTY, CALC_ESYNTAX, CALC_ESYNTAX, CALC_ESYNTAX, CALC_ESYNTAX,
                                CALC_ESYNTAX, CALC_ESYNTAX, CALC_ESYNTAX, CALC_ESYNTAX, CALC_EDIV0, CALC_EDIV0, CALC_ERANGE,
                                CALC_ESYNTAX };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        ev(bad[i], &e);
        CHECK_EQ(e, want[i]);
    }
    /* deep nesting is refused, not a stack overflow */
    char deep[4096];
    memset(deep, '-', sizeof deep - 2);
    deep[sizeof deep - 2] = '1';
    deep[sizeof deep - 1] = 0;
    ev(deep, &e);
    CHECK_EQ(e, CALC_ESYNTAX);
    /* random garbage never crashes and gives a defined result */
    srand(24);
    for (int k = 0; k < 20000; k++) {
        char s[24];
        for (size_t i = 0; i < sizeof s - 1; i++)
            s[i] = "0123456789.+-*/%^() x,"[rand() % 22];
        s[sizeof s - 1] = 0;
        ev(s, &e);
        CHECK(e >= CALC_OK && e <= CALC_ERANGE);
    }
}

static int cls_at(int lang, const char *src, const char *needle)
{
    static uint8_t out[512];
    syntax_classify(lang, src, strlen(src), out);
    const char *p = strstr(src, needle);
    return p ? out[p - src] : -1;
}

TEST(syntax_c)
{
    const char *src = "#include <stdio.h>\nint main(void) { /* c */ return 42; } // end\nchar *s = \"a\\\"b\"; x = 'q';";
    CHECK_EQ(syntax_lang("/home/a.c"), LANG_C);
    CHECK_EQ(syntax_lang("/x/y.PY"), LANG_PYTHON);
    CHECK_EQ(syntax_lang("/x.dir/readme"), LANG_NONE);
    CHECK_EQ(cls_at(LANG_C, src, "#include"), SY_PREPROC);
    CHECK_EQ(cls_at(LANG_C, src, "stdio"), SY_PREPROC);
    CHECK_EQ(cls_at(LANG_C, src, "int"), SY_TYPE);
    CHECK_EQ(cls_at(LANG_C, src, "main"), SY_TEXT);
    CHECK_EQ(cls_at(LANG_C, src, "/* c */"), SY_COMMENT);
    CHECK_EQ(cls_at(LANG_C, src, "return"), SY_KEYWORD);
    CHECK_EQ(cls_at(LANG_C, src, "42"), SY_NUMBER);
    CHECK_EQ(cls_at(LANG_C, src, "// end"), SY_COMMENT);
    CHECK_EQ(cls_at(LANG_C, src, "b\";"), SY_STRING); /* the escaped quote stays inside the string */
    CHECK_EQ(cls_at(LANG_C, src, "'q'"), SY_STRING);
    CHECK_EQ(cls_at(LANG_C, src, "x ="), SY_TEXT);
    /* an unterminated block comment colours to the end, a string stops at the line end */
    CHECK_EQ(cls_at(LANG_C, "a /* open\nint b;", "int"), SY_COMMENT);
    CHECK_EQ(cls_at(LANG_C, "s = \"open\nint b;", "int"), SY_TYPE);
}

TEST(syntax_other)
{
    CHECK_EQ(cls_at(LANG_PYTHON, "def f(x):\n    return None # hi", "def"), SY_KEYWORD);
    CHECK_EQ(cls_at(LANG_PYTHON, "def f(x):\n    return None # hi", "# hi"), SY_COMMENT);
    CHECK_EQ(cls_at(LANG_LUA, "local x = 1 -- note", "local"), SY_KEYWORD);
    CHECK_EQ(cls_at(LANG_LUA, "local x = 1 -- note", "-- note"), SY_COMMENT);
    CHECK_EQ(cls_at(LANG_SHELL, "if [ -f x ]; then echo \"y\"; fi", "then"), SY_KEYWORD);
    CHECK_EQ(cls_at(LANG_NONE, "int x; // nothing", "int"), SY_TEXT);
    /* random bytes: never out of range */
    static char buf[300];
    static uint8_t out[300];
    srand(7);
    for (int k = 0; k < 5000; k++) {
        for (size_t i = 0; i < sizeof buf; i++)
            buf[i] = (char)(rand() % 256);
        syntax_classify(1 + k % 4, buf, sizeof buf, out);
        bool ok = true;
        for (size_t i = 0; i < sizeof buf; i++)
            ok &= out[i] <= SY_TYPE;
        CHECK(ok);
    }
}

TEST(i18n_numbers_dates)
{
    char b[64];
    i18n_set("en");
    i18n_number(1234567.25, b, sizeof b);
    CHECK_STR(b, "1,234,567.25");
    i18n_number(-81.5, b, sizeof b);
    CHECK_STR(b, "-81.5");
    i18n_number(0, b, sizeof b);
    CHECK_STR(b, "0");
    i18n_number(1e20, b, sizeof b);
    CHECK_STR(b, "1e+20");
    i18n_number(123456789012.0, b, sizeof b);
    CHECK_STR(b, "123,456,789,012");
    i18n_integer(999, b, sizeof b);
    CHECK_STR(b, "999");
    i18n_integer(-1000, b, sizeof b);
    CHECK_STR(b, "-1,000");
    i18n_datetime(1796048700, b, sizeof b); /* 2026-11-30 14:25 UTC */
    CHECK_STR(b, "Nov 30, 2026 2:25 PM");
    i18n_set("en-GB");
    i18n_datetime(1796048700, b, sizeof b);
    CHECK_STR(b, "30 Nov 2026 14:25");
    i18n_set("de");
    i18n_number(1234567.25, b, sizeof b);
    CHECK_STR(b, "1.234.567,25");
    i18n_number(1e20, b, sizeof b);
    CHECK_STR(b, "1e+20");
    i18n_number(0.5, b, sizeof b);
    CHECK_STR(b, "0,5");
    i18n_datetime(1796048700, b, sizeof b);
    CHECK_STR(b, "30.11.2026, 14:25");
    i18n_set("xx"); /* unknown: English */
    CHECK_STR(i18n_name(), "en");
}

TEST(i18n_catalog)
{
    const char cat[] = "# comment\nFiles\tDateien\nTab\\there\tTab\\tda\nbroken line\n\tno id\nempty\t\r\nCalculator\tRechner\r\n";
    CHECK_EQ(i18n_load_text(cat, sizeof cat - 1), 3);
    CHECK_STR(_("Files"), "Dateien");
    CHECK_STR(_("Calculator"), "Rechner");
    CHECK_STR(_("Tab\there"), "Tab\tda");
    CHECK_STR(_("Unknown"), "Unknown");
    CHECK_STR(_("broken line"), "broken line");
    i18n_set("en");
    CHECK_STR(_("Files"), "Files"); /* English has no catalog */
}

TEST(mail_helpers)
{
    char b[256];
    mail_base64((const uint8_t *)"\0ada@aurora.test\0correct horse", 30, b, sizeof b);
    CHECK_STR(b, "AGFkYUBhdXJvcmEudGVzdABjb3JyZWN0IGhvcnNl");
    mail_base64((const uint8_t *)"ab", 2, b, sizeof b);
    CHECK_STR(b, "YWI=");
    CHECK(imap_quote("a\"b\\c", b, sizeof b));
    CHECK_STR(b, "\"a\\\"b\\\\c\"");
    CHECK(!imap_quote("line\r\nA2 LOGOUT", b, sizeof b)); /* no command injection */
    CHECK(!imap_quote("toolong", b, 6));
    CHECK_EQ(imap_literal("* 1 FETCH (BODY[TEXT] {42}"), 42);
    CHECK_EQ(imap_literal("* 1 FETCH (BODY[TEXT] {}"), -1);
    CHECK_EQ(imap_literal("{12345678901}"), -1);
    CHECK_EQ(imap_literal("a1 OK done"), -1);
    const char hdr[] = "From: Grace <g@x>\r\nSubject: a long\r\n subject\r\nDATE: Mon\r\n\r\n";
    CHECK(mail_header(hdr, sizeof hdr - 1, "from", b, sizeof b));
    CHECK_STR(b, "Grace <g@x>");
    CHECK(mail_header(hdr, sizeof hdr - 1, "Subject", b, sizeof b));
    CHECK_STR(b, "a long subject");
    CHECK(mail_header(hdr, sizeof hdr - 1, "Date", b, sizeof b));
    CHECK_STR(b, "Mon");
    CHECK(!mail_header(hdr, sizeof hdr - 1, "To", b, sizeof b));
    CHECK(mail_header(hdr, sizeof hdr - 1, "From", b, 6)); /* bounded */
    CHECK_STR(b, "Grace");
    char out[128];
    size_t n = smtp_body("Hi\n.dot\n..two\nend", out, sizeof out);
    CHECK_EQ(n, strlen("Hi\r\n..dot\r\n...two\r\nend\r\n.\r\n"));
    CHECK_STR(out, "Hi\r\n..dot\r\n...two\r\nend\r\n.\r\n");
    CHECK_EQ(smtp_body("x", out, 4), 0); /* does not fit */
    bool more;
    CHECK_EQ(smtp_code("250-AUTH PLAIN", &more), 250);
    CHECK(more);
    CHECK_EQ(smtp_code("235 ok", &more), 235);
    CHECK(!more);
    CHECK_EQ(smtp_code("2x0 no", &more), -1);
}

TEST(ipp_messages)
{
    uint8_t b[512];
    size_t n = ipp_print_job(b, sizeof b, 7, "ipp://h/p", "ada", "a.txt", "text/plain");
    CHECK(n > 20);
    CHECK_EQ(b[0], 1);
    CHECK_EQ(b[1], 1);                  /* IPP/1.1 */
    CHECK_EQ(b[2] << 8 | b[3], IPP_OP_PRINT_JOB);
    CHECK_EQ(b[7], 7);
    CHECK_EQ(b[8], IPP_TAG_OPERATION);
    CHECK_EQ(b[9], IPP_TAG_CHARSET);    /* attributes-charset first (RFC 8011 4.1.4) */
    CHECK(!memcmp(b + 10, "\x00\x12" "attributes-charset" "\x00\x05" "utf-8", 2 + 18 + 2 + 5));
    CHECK_EQ(b[n - 1], IPP_TAG_END);
    CHECK_EQ(ipp_print_job(b, 40, 7, "ipp://h/p", "ada", "a.txt", "text/plain"), 0); /* does not fit */
    char big[1100];
    memset(big, 'x', sizeof big - 1);
    big[sizeof big - 1] = 0;
    CHECK_EQ(ipp_print_job(b, sizeof b, 7, big, "ada", "a.txt", "text/plain"), 0);
    /* a response: status, job-id, job-state, status-message */
    static const uint8_t rsp[] = { 1, 1, 0, 0, 0, 0, 0, 9, 0x01,
        0x47, 0, 18, 'a','t','t','r','i','b','u','t','e','s','-','c','h','a','r','s','e','t', 0, 5, 'u','t','f','-','8',
        0x41, 0, 14, 's','t','a','t','u','s','-','m','e','s','s','a','g','e', 0, 2, 'o','k',
        0x02, 0x21, 0, 6, 'j','o','b','-','i','d', 0, 4, 0, 0, 0, 42,
        0x23, 0, 9, 'j','o','b','-','s','t','a','t','e', 0, 4, 0, 0, 0, 9, 0x03 };
    struct ipp_response r;
    CHECK(ipp_parse_response(rsp, sizeof rsp, &r));
    CHECK_EQ(r.status, 0);
    CHECK_EQ(r.request_id, 9);
    CHECK_EQ(r.job_id, 42);
    CHECK_EQ(r.job_state, 9);
    CHECK_STR(r.message, "ok");
    /* every truncation is refused, never read past the end */
    for (size_t k = 0; k < sizeof rsp; k++) {
        uint8_t *cut = malloc(k ? k : 1);
        memcpy(cut, rsp, k);
        CHECK(!ipp_parse_response(cut, k, &r));
        free(cut);
    }
    srand(11);
    for (int k = 0; k < 20000; k++) {
        uint8_t m[64];
        for (size_t i = 0; i < sizeof m; i++)
            m[i] = (uint8_t)rand();
        ipp_parse_response(m, (size_t)(rand() % 64), &r);
    }
    char host[64], path[64];
    uint16_t port;
    CHECK(ipp_split_uri("ipp://10.0.2.2:8631/printers/x", host, sizeof host, &port, path, sizeof path));
    CHECK_STR(host, "10.0.2.2");
    CHECK_EQ(port, 8631);
    CHECK_STR(path, "/printers/x");
    CHECK(ipp_split_uri("ipp://printer", host, sizeof host, &port, path, sizeof path));
    CHECK_EQ(port, 631);
    CHECK_STR(path, "/");
    CHECK(!ipp_split_uri("ipps://p/x", host, sizeof host, &port, path, sizeof path));
    CHECK(!ipp_split_uri("ipp://p:99999/x", host, sizeof host, &port, path, sizeof path));
    CHECK(!ipp_split_uri("ipp://:631/x", host, sizeof host, &port, path, sizeof path));
}

void run_tests(void)
{
    RUN(calc_values);
    RUN(calc_errors);
    RUN(syntax_c);
    RUN(syntax_other);
    RUN(i18n_numbers_dates);
    RUN(i18n_catalog);
    RUN(mail_helpers);
    RUN(ipp_messages);
}
