/* The Unicode Bidirectional Algorithm, UAX #9 (gui/bidi.h). Written from
 * the specification; rule names in the comments are the standard's. */
#include "gui/bidi.h"
#include <stdlib.h>
#include <string.h>

extern const struct { uint32_t lo, hi; uint8_t cls; } bidi_ranges[];
extern const unsigned bidi_nranges;
extern const struct { uint32_t cp, pair; uint8_t open; } bidi_brackets[];
extern const unsigned bidi_nbrackets;
extern const struct { uint32_t cp, mirror; } bidi_mirrors[];
extern const unsigned bidi_nmirrors;

#define MAX_DEPTH 125

uint8_t bidi_class_of(uint32_t cp)
{
    if (cp > 0x10FFFF)
        return BIDI_L;
    unsigned lo = 0, hi = bidi_nranges;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (cp < bidi_ranges[mid].lo)
            hi = mid;
        else if (cp > bidi_ranges[mid].hi)
            lo = mid + 1;
        else
            return bidi_ranges[mid].cls;
    }
    return BIDI_L;
}

uint32_t bidi_mirror(uint32_t cp)
{
    unsigned lo = 0, hi = bidi_nmirrors;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (cp < bidi_mirrors[mid].cp)
            hi = mid;
        else if (cp > bidi_mirrors[mid].cp)
            lo = mid + 1;
        else
            return bidi_mirrors[mid].mirror;
    }
    return 0;
}

/* Bidi_Paired_Bracket: 0 if none; *open = 1 for an opening bracket. */
static uint32_t bracket(uint32_t cp, int *open)
{
    unsigned lo = 0, hi = bidi_nbrackets;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (cp < bidi_brackets[mid].cp)
            hi = mid;
        else if (cp > bidi_brackets[mid].cp)
            lo = mid + 1;
        else {
            *open = bidi_brackets[mid].open;
            return bidi_brackets[mid].pair;
        }
    }
    return 0;
}

/* Brackets match under canonical equivalence: U+2329/232A decompose to
 * U+3008/3009. */
static uint32_t canon_bracket(uint32_t cp)
{
    if (cp == 0x2329)
        return 0x3008;
    if (cp == 0x232A)
        return 0x3009;
    return cp;
}

bool bidi_needed(const uint32_t *cp, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        uint8_t c = bidi_class_of(cp[i]);
        if (c == BIDI_R || c == BIDI_AL || c == BIDI_AN || c == BIDI_RLE || c == BIDI_RLO || c == BIDI_RLI ||
            c == BIDI_FSI)
            return true;
    }
    return false;
}

static bool is_isolate_init(uint8_t c) { return c == BIDI_LRI || c == BIDI_RLI || c == BIDI_FSI; }
static bool is_removed_class(uint8_t c)
{
    return c == BIDI_RLE || c == BIDI_LRE || c == BIDI_RLO || c == BIDI_LRO || c == BIDI_PDF || c == BIDI_BN;
}
static bool is_ni(uint8_t c)
{
    return c == BIDI_B || c == BIDI_S || c == BIDI_WS || c == BIDI_ON || is_isolate_init(c) || c == BIDI_PDI;
}

struct ctx {
    const uint32_t *cp;
    size_t n;            /* this paragraph */
    uint8_t *init;       /* original classes */
    uint8_t *cls;        /* working classes */
    uint8_t *lev;
    uint8_t *xlev;       /* explicit levels (X1-X8), kept for sos/eos */
    size_t *match;       /* isolate initiator -> matching PDI (n = none); PDI -> initiator (n = none) */
    size_t *seq;         /* scratch: indices of one isolating run sequence */
    size_t *runs;        /* level runs: start, end pairs */
    int para;
};

/* BD9: the matching PDI of every isolate initiator (and back). */
static void match_isolates(struct ctx *c)
{
    for (size_t i = 0; i < c->n; i++)
        c->match[i] = c->n;
    /* A stack of open initiators; depth is bounded by n. */
    size_t *stack = c->seq, top = 0;
    for (size_t i = 0; i < c->n; i++) {
        uint8_t t = c->init[i];
        if (is_isolate_init(t)) {
            stack[top++] = i;
        } else if (t == BIDI_PDI && top) {
            size_t o = stack[--top];
            c->match[o] = i;
            c->match[i] = o;
        }
    }
}

/* P2/P3 on [from, to): 0 for L, 1 for R/AL, -1 if no strong character. */
static int first_strong(struct ctx *c, size_t from, size_t to)
{
    for (size_t i = from; i < to; i++) {
        uint8_t t = c->init[i];
        if (t == BIDI_L)
            return 0;
        if (t == BIDI_R || t == BIDI_AL)
            return 1;
        if (is_isolate_init(t)) {
            if (c->match[i] >= c->n)
                return -1; /* the isolate runs to the paragraph end */
            i = c->match[i];
        }
    }
    return -1;
}

struct entry {
    uint8_t level;
    uint8_t override; /* BIDI_ON = neutral, else BIDI_L / BIDI_R */
    bool isolate;
};

/* X1-X8 */
static void explicit_levels(struct ctx *c)
{
    struct entry stack[MAX_DEPTH + 2];
    int sp = 0;
    stack[0] = (struct entry){ (uint8_t)c->para, BIDI_ON, false };
    int overflow_isolate = 0, overflow_embedding = 0, valid_isolate = 0;
    for (size_t i = 0; i < c->n; i++) {
        uint8_t t = c->init[i];
        struct entry *top = &stack[sp];
        switch (t) {
        case BIDI_RLE: case BIDI_LRE: case BIDI_RLO: case BIDI_LRO: {
            bool rtl = t == BIDI_RLE || t == BIDI_RLO;
            int nl = rtl ? (top->level + 1) | 1 : (top->level + 2) & ~1;
            c->lev[i] = top->level;
            if (nl <= MAX_DEPTH && !overflow_isolate && !overflow_embedding) {
                uint8_t ov = t == BIDI_RLO ? BIDI_R : t == BIDI_LRO ? BIDI_L : BIDI_ON;
                stack[++sp] = (struct entry){ (uint8_t)nl, ov, false };
            } else if (!overflow_isolate) {
                overflow_embedding++;
            }
            break;
        }
        case BIDI_RLI: case BIDI_LRI: case BIDI_FSI: {
            bool rtl = t == BIDI_RLI;
            if (t == BIDI_FSI) {
                size_t end = c->match[i] < c->n ? c->match[i] : c->n;
                rtl = first_strong(c, i + 1, end) == 1;
            }
            c->lev[i] = top->level;
            if (top->override != BIDI_ON)
                c->cls[i] = top->override;
            int nl = rtl ? (top->level + 1) | 1 : (top->level + 2) & ~1;
            if (nl <= MAX_DEPTH && !overflow_isolate && !overflow_embedding) {
                valid_isolate++;
                stack[++sp] = (struct entry){ (uint8_t)nl, BIDI_ON, true };
            } else {
                overflow_isolate++;
            }
            break;
        }
        case BIDI_PDI:
            if (overflow_isolate) {
                overflow_isolate--;
            } else if (valid_isolate) {
                overflow_embedding = 0;
                while (!stack[sp].isolate)
                    sp--;
                sp--;
                valid_isolate--;
            }
            top = &stack[sp];
            c->lev[i] = top->level;
            if (top->override != BIDI_ON)
                c->cls[i] = top->override;
            break;
        case BIDI_PDF:
            c->lev[i] = top->level;
            if (overflow_isolate) {
            } else if (overflow_embedding) {
                overflow_embedding--;
            } else if (!top->isolate && sp >= 1) {
                sp--;
            }
            break;
        case BIDI_B:
            c->lev[i] = (uint8_t)c->para;
            break;
        case BIDI_BN:
            c->lev[i] = top->level;
            break;
        default:
            c->lev[i] = top->level;
            if (top->override != BIDI_ON)
                c->cls[i] = top->override;
            break;
        }
    }
}

static bool removed(struct ctx *c, size_t i) { return is_removed_class(c->init[i]); }

/* Strong direction for N0/N1: L stays L; R, AL, EN, AN count as R. */
static int strong_dir(uint8_t t)
{
    if (t == BIDI_L)
        return BIDI_L;
    if (t == BIDI_R || t == BIDI_AL || t == BIDI_EN || t == BIDI_AN)
        return BIDI_R;
    return -1;
}

struct pair {
    size_t open, close; /* positions within the sequence */
};

static int cmp_pair(const void *a, const void *b)
{
    const struct pair *x = a, *y = b;
    return x->open < y->open ? -1 : x->open > y->open;
}

/* W1-W7, N0-N2, I1-I2 on one isolating run sequence s[0..m). */
static void resolve_sequence(struct ctx *c, const size_t *s, size_t m, uint8_t sos, uint8_t eos)
{
    uint8_t level = c->lev[s[0]];
    uint8_t *cl = c->cls;
    /* W1 */
    for (size_t k = 0; k < m; k++) {
        if (cl[s[k]] != BIDI_NSM)
            continue;
        if (k == 0) {
            cl[s[k]] = sos;
        } else {
            uint8_t p = cl[s[k - 1]];
            cl[s[k]] = (is_isolate_init(p) || p == BIDI_PDI) ? BIDI_ON : p;
        }
    }
    /* W2, W3 */
    uint8_t last_strong = sos;
    for (size_t k = 0; k < m; k++) {
        uint8_t t = cl[s[k]];
        if (t == BIDI_L || t == BIDI_R || t == BIDI_AL)
            last_strong = t;
        if (t == BIDI_EN && last_strong == BIDI_AL)
            cl[s[k]] = BIDI_AN;
    }
    for (size_t k = 0; k < m; k++)
        if (cl[s[k]] == BIDI_AL)
            cl[s[k]] = BIDI_R;
    /* W4 */
    for (size_t k = 1; k + 1 < m; k++) {
        uint8_t t = cl[s[k]], a = cl[s[k - 1]], b = cl[s[k + 1]];
        if (t == BIDI_ES && a == BIDI_EN && b == BIDI_EN)
            cl[s[k]] = BIDI_EN;
        else if (t == BIDI_CS && a == BIDI_EN && b == BIDI_EN)
            cl[s[k]] = BIDI_EN;
        else if (t == BIDI_CS && a == BIDI_AN && b == BIDI_AN)
            cl[s[k]] = BIDI_AN;
    }
    /* W5 */
    for (size_t k = 0; k < m; k++) {
        if (cl[s[k]] != BIDI_ET)
            continue;
        size_t e = k;
        while (e < m && cl[s[e]] == BIDI_ET)
            e++;
        bool en = (k > 0 && cl[s[k - 1]] == BIDI_EN) || (e < m && cl[s[e]] == BIDI_EN);
        if (en)
            for (size_t j = k; j < e; j++)
                cl[s[j]] = BIDI_EN;
        k = e - 1;
    }
    /* W6 */
    for (size_t k = 0; k < m; k++) {
        uint8_t t = cl[s[k]];
        if (t == BIDI_ES || t == BIDI_ET || t == BIDI_CS)
            cl[s[k]] = BIDI_ON;
    }
    /* W7 */
    last_strong = sos;
    for (size_t k = 0; k < m; k++) {
        uint8_t t = cl[s[k]];
        if (t == BIDI_L || t == BIDI_R)
            last_strong = t;
        if (t == BIDI_EN && last_strong == BIDI_L)
            cl[s[k]] = BIDI_L;
    }
    /* N0: BD16 bracket pairs, then their resolution in order. */
    uint8_t e_dir = (level & 1) ? BIDI_R : BIDI_L;
    struct { uint32_t close; size_t pos; } st[63];
    int sp = 0;
    size_t npairs = 0, cap = 0;
    struct pair *pairs = NULL;
    for (size_t k = 0; k < m; k++) {
        size_t i = s[k];
        if (cl[i] != BIDI_ON)
            continue;
        int open = 0;
        uint32_t pb = bracket(c->cp[i], &open);
        if (!pb)
            continue;
        if (open) {
            if (sp == 63)
                break; /* BD16: stop processing on overflow */
            st[sp].close = canon_bracket(pb);
            st[sp].pos = k;
            sp++;
        } else {
            uint32_t me = canon_bracket(c->cp[i]);
            for (int j = sp - 1; j >= 0; j--) {
                if (st[j].close == me) {
                    if (npairs == cap) {
                        cap = cap ? cap * 2 : 16;
                        struct pair *np = realloc(pairs, cap * sizeof *pairs);
                        if (!np)
                            goto n0_done;
                        pairs = np;
                    }
                    pairs[npairs++] = (struct pair){ st[j].pos, k };
                    sp = j;
                    break;
                }
            }
        }
    }
    if (npairs)
        qsort(pairs, npairs, sizeof *pairs, cmp_pair);
    for (size_t p = 0; p < npairs; p++) {
        size_t o = pairs[p].open, cpos = pairs[p].close;
        bool found_e = false, found_opp = false;
        for (size_t k = o + 1; k < cpos; k++) {
            int d = strong_dir(cl[s[k]]);
            if (d < 0)
                continue;
            if (d == e_dir)
                found_e = true;
            else
                found_opp = true;
        }
        int set = -1;
        if (found_e) {
            set = e_dir;
        } else if (found_opp) {
            int before = sos;
            for (size_t k = o; k-- > 0;) {
                int d = strong_dir(cl[s[k]]);
                if (d >= 0) {
                    before = d;
                    break;
                }
            }
            set = before != e_dir ? before : e_dir;
        }
        if (set < 0)
            continue;
        cl[s[o]] = (uint8_t)set;
        cl[s[cpos]] = (uint8_t)set;
        for (size_t k = o + 1; k < m && c->init[s[k]] == BIDI_NSM; k++)
            cl[s[k]] = (uint8_t)set;
        for (size_t k = cpos + 1; k < m && c->init[s[k]] == BIDI_NSM; k++)
            cl[s[k]] = (uint8_t)set;
    }
n0_done:
    free(pairs);
    /* N1, N2 */
    for (size_t k = 0; k < m; k++) {
        if (!is_ni(cl[s[k]]))
            continue;
        size_t e = k;
        while (e < m && is_ni(cl[s[e]]))
            e++;
        int before = k == 0 ? sos : strong_dir(cl[s[k - 1]]);
        int after = e == m ? eos : strong_dir(cl[s[e]]);
        if (before < 0)
            before = e_dir; /* cannot happen after W rules; defensive */
        if (after < 0)
            after = e_dir;
        uint8_t v = before == after ? (uint8_t)before : e_dir;
        for (size_t j = k; j < e; j++)
            cl[s[j]] = v;
        k = e - 1;
    }
    /* I1, I2 */
    for (size_t k = 0; k < m; k++) {
        size_t i = s[k];
        uint8_t t = cl[i];
        if (!(c->lev[i] & 1)) {
            if (t == BIDI_R)
                c->lev[i] += 1;
            else if (t == BIDI_AN || t == BIDI_EN)
                c->lev[i] += 2;
        } else if (t == BIDI_L || t == BIDI_EN || t == BIDI_AN) {
            c->lev[i] += 1;
        }
    }
}

/* X10: level runs, isolating run sequences, sos/eos. */
static void resolve_runs(struct ctx *c)
{
    size_t nruns = 0;
    size_t *runs = c->runs;
    for (size_t i = 0; i < c->n;) {
        if (removed(c, i)) {
            i++;
            continue;
        }
        size_t start = i, end = i;
        uint8_t l = c->lev[i];
        size_t j = i + 1;
        while (j < c->n) {
            if (removed(c, j)) {
                j++;
                continue;
            }
            if (c->lev[j] != l)
                break;
            end = j;
            j++;
        }
        runs[2 * nruns] = start;
        runs[2 * nruns + 1] = end;
        nruns++;
        i = j;
    }
    /* The run containing a position (runs are in order). */
    for (size_t r = 0; r < nruns; r++) {
        size_t first = runs[2 * r];
        if (c->init[first] == BIDI_PDI && c->match[first] < c->n)
            continue; /* continues an earlier sequence */
        size_t m = 0, cur = r;
        for (;;) {
            for (size_t i = runs[2 * cur]; i <= runs[2 * cur + 1]; i++)
                if (!removed(c, i))
                    c->seq[m++] = i;
            size_t last = runs[2 * cur + 1];
            if (!is_isolate_init(c->init[last]) || c->match[last] >= c->n)
                break;
            size_t pdi = c->match[last];
            size_t nr = cur + 1;
            while (nr < nruns && runs[2 * nr] != pdi)
                nr++;
            if (nr >= nruns)
                break;
            cur = nr;
        }
        size_t s0 = c->seq[0], sl = c->seq[m - 1];
        uint8_t level = c->xlev[s0];
        int prev = c->para;
        for (size_t k = s0; k-- > 0;)
            if (!removed(c, k)) {
                prev = c->xlev[k];
                break;
            }
        int next = c->para;
        if (!(is_isolate_init(c->init[sl]))) {
            for (size_t k = sl + 1; k < c->n; k++)
                if (!removed(c, k)) {
                    next = c->xlev[k];
                    break;
                }
        }
        uint8_t sos = ((prev > level ? prev : level) & 1) ? BIDI_R : BIDI_L;
        uint8_t eos = ((next > level ? next : level) & 1) ? BIDI_R : BIDI_L;
        resolve_sequence(c, c->seq, m, sos, eos);
    }
}

static int resolve_paragraph(const uint32_t *cp, size_t n, int dir, uint8_t *levels, uint8_t *mem_cls,
                             uint8_t *mem_init, size_t *mem)
{
    struct ctx c = { cp, n, mem_init, mem_cls, levels, mem_init + n, mem, mem + n, mem + 2 * n, 0 };
    for (size_t i = 0; i < n; i++)
        c.init[i] = c.cls[i] = bidi_class_of(cp[i]);
    match_isolates(&c);
    if (dir == BIDI_DIR_AUTO) {
        int f = first_strong(&c, 0, n);
        c.para = f < 0 ? 0 : f;
    } else {
        c.para = dir == BIDI_DIR_RTL ? 1 : 0;
    }
    explicit_levels(&c);
    memcpy(c.xlev, levels, n);
    resolve_runs(&c);
    for (size_t i = 0; i < n; i++)
        if (removed(&c, i))
            levels[i] = BIDI_REMOVED;
    return c.para;
}

int bidi_resolve(const uint32_t *cp, size_t n, int dir, uint8_t *levels)
{
    if (n > BIDI_MAX_LEN)
        return -1;
    if (n == 0)
        return dir == BIDI_DIR_RTL ? 1 : 0;
    uint8_t *cls = malloc(3 * n);
    size_t *mem = malloc(4 * n * sizeof(size_t));
    if (!cls || !mem) {
        free(cls);
        free(mem);
        return -1;
    }
    int first = -1;
    /* P1: split into paragraphs after each paragraph separator. */
    for (size_t start = 0; start < n;) {
        size_t end = start;
        while (end < n && bidi_class_of(cp[end]) != BIDI_B)
            end++;
        if (end < n)
            end++; /* the separator belongs to its paragraph */
        int p = resolve_paragraph(cp + start, end - start, dir, levels + start, cls, cls + n, mem); /* xlev follows init */

        if (first < 0)
            first = p;
        start = end;
    }
    free(cls);
    free(mem);
    return first;
}

size_t bidi_reorder_line(const uint32_t *cp, size_t n, int para_level, uint8_t *levels, uint32_t *order,
                         bool skip_removed)
{
    /* L1 */
    bool trailing = true;
    for (size_t i = n; i-- > 0;) {
        uint8_t t = bidi_class_of(cp[i]);
        if (t == BIDI_S || t == BIDI_B) {
            levels[i] = (uint8_t)para_level;
            trailing = true;
            continue;
        }
        if (t == BIDI_WS || is_isolate_init(t) || t == BIDI_PDI || is_removed_class(t)) {
            if (trailing && levels[i] != BIDI_REMOVED)
                levels[i] = (uint8_t)para_level;
            continue;
        }
        trailing = false;
    }
    /* Removed characters take the level of the character before them. */
    uint8_t prev = (uint8_t)para_level;
    size_t m = 0;
    for (size_t i = 0; i < n; i++) {
        if (levels[i] == BIDI_REMOVED) {
            if (skip_removed)
                continue;
            levels[i] = prev;
        }
        prev = levels[i];
        order[m++] = (uint32_t)i;
    }
    /* L2 */
    uint8_t hi = 0, lo = 0xFF;
    for (size_t k = 0; k < m; k++) {
        uint8_t l = levels[order[k]];
        if (l > hi)
            hi = l;
        if ((l & 1) && l < lo)
            lo = l;
    }
    for (int l = hi; l >= (int)lo && lo != 0xFF; l--) {
        for (size_t k = 0; k < m;) {
            if (levels[order[k]] < l) {
                k++;
                continue;
            }
            size_t e = k;
            while (e < m && levels[order[e]] >= l)
                e++;
            for (size_t a = k, b = e - 1; a < b; a++, b--) {
                uint32_t t = order[a];
                order[a] = order[b];
                order[b] = t;
            }
            k = e;
        }
    }
    return m;
}
