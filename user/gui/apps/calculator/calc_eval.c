/* Calculator (2.4): the expression evaluator, a recursive-descent parser
 * over doubles (also built into tests/host/test_apps24.c).
 *
 *   expr   := term (('+' | '-') term)*
 *   term   := power (('*' | '/' | '%') power)*
 *   power  := unary ('^' power)?          right-associative
 *   unary  := ('-' | '+') unary | atom
 *   atom   := number | '(' expr ')'
 *
 * The characters x and the multiplication sign also mean '*', the
 * division sign '/', and the decimal separator may be '.' or ','
 * (locales). Errors: syntax, division by zero, overflow (inf/nan). */
#include "calc_eval.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

struct parser {
    const char *s;
    int err;
    int depth;
};

static void skip(struct parser *p)
{
    while (*p->s == ' ')
        p->s++;
}

/* The operator at p->s, as one ASCII character (UTF-8 signs mapped). */
static char peek(struct parser *p)
{
    skip(p);
    const unsigned char *u = (const unsigned char *)p->s;
    if (u[0] == 0xC3 && u[1] == 0x97) /* U+00D7 multiplication sign */
        return '*';
    if (u[0] == 0xC3 && u[1] == 0xB7) /* U+00F7 division sign */
        return '/';
    if (u[0] == 0xE2 && u[1] == 0x88 && u[2] == 0x92) /* U+2212 minus sign */
        return '-';
    return *p->s == 'x' ? '*' : *p->s;
}

static void next(struct parser *p)
{
    const unsigned char *u = (const unsigned char *)p->s;
    p->s += u[0] == 0xE2 ? 3 : u[0] == 0xC3 ? 2 : 1;
}

static double expr(struct parser *p);

static double atom(struct parser *p)
{
    char c = peek(p);
    if (c == '(') {
        next(p);
        if (++p->depth > 64) {
            p->err = CALC_ESYNTAX;
            return 0;
        }
        double v = expr(p);
        p->depth--;
        if (peek(p) != ')') {
            p->err = CALC_ESYNTAX;
            return 0;
        }
        next(p);
        return v;
    }
    if ((c >= '0' && c <= '9') || c == '.' || c == ',') {
        char buf[64];
        size_t n = 0;
        bool dot = false;
        while (n < sizeof buf - 1 && ((*p->s >= '0' && *p->s <= '9') || ((*p->s == '.' || *p->s == ',') && !dot))) {
            if (*p->s == '.' || *p->s == ',') {
                dot = true;
                buf[n++] = '.';
            } else {
                buf[n++] = *p->s;
            }
            p->s++;
        }
        buf[n] = 0;
        if (!strcmp(buf, ".")) {
            p->err = CALC_ESYNTAX;
            return 0;
        }
        return strtod(buf, NULL);
    }
    p->err = CALC_ESYNTAX;
    return 0;
}

static double unary(struct parser *p)
{
    char c = peek(p);
    if (c == '-' || c == '+') {
        next(p);
        if (++p->depth > 64) {
            p->err = CALC_ESYNTAX;
            return 0;
        }
        double v = unary(p);
        p->depth--;
        return c == '-' ? -v : v;
    }
    return atom(p);
}

static double power(struct parser *p)
{
    double b = unary(p);
    if (!p->err && peek(p) == '^') {
        next(p);
        if (++p->depth > 64) {
            p->err = CALC_ESYNTAX;
            return 0;
        }
        double e = power(p);
        p->depth--;
        return pow(b, e);
    }
    return b;
}

static double term(struct parser *p)
{
    double v = power(p);
    for (;;) {
        char c = peek(p);
        if (p->err || (c != '*' && c != '/' && c != '%'))
            return v;
        next(p);
        double r = power(p);
        if (c == '*')
            v *= r;
        else if (r == 0) {
            p->err = CALC_EDIV0;
            return 0;
        } else if (c == '/')
            v /= r;
        else
            v = fmod(v, r);
    }
}

static double expr(struct parser *p)
{
    double v = term(p);
    for (;;) {
        char c = peek(p);
        if (p->err || (c != '+' && c != '-'))
            return v;
        next(p);
        double r = term(p);
        v = c == '+' ? v + r : v - r;
    }
}

int calc_eval(const char *text, double *out)
{
    struct parser p = { text, CALC_OK, 0 };
    if (peek(&p) == 0)
        return CALC_EEMPTY;
    double v = expr(&p);
    if (!p.err && peek(&p) != 0)
        p.err = CALC_ESYNTAX;
    if (!p.err && (isnan(v) || isinf(v)))
        p.err = CALC_ERANGE;
    if (!p.err)
        *out = v == 0 ? 0 : v; /* no "-0" */
    return p.err;
}

const char *calc_strerror(int err)
{
    switch (err) {
    case CALC_OK: return "";
    case CALC_EEMPTY: return "Empty";
    case CALC_EDIV0: return "Division by zero";
    case CALC_ERANGE: return "Out of range";
    default: return "Syntax error";
    }
}
