/* 2.4: a small lexer per language for the Code editor: comments, strings
 * (with escapes), numbers, keywords, type names and (C) preprocessor
 * lines. Unterminated strings and comments run to the end of the line
 * (strings) or of the buffer (block comments), so a half-typed token
 * never colours more than it should. */
#include "syntax.h"
#include <string.h>
#include <strings.h>

#define RGB_(r, g, b) (((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b))

static const char *const kw_c[] = { "auto", "break", "case", "const", "continue", "default", "do", "else", "enum",
    "extern", "for", "goto", "if", "inline", "register", "restrict", "return", "sizeof", "static", "struct",
    "switch", "typedef", "union", "volatile", "while", "true", "false", "NULL", NULL };
static const char *const ty_c[] = { "void", "char", "short", "int", "long", "float", "double", "signed", "unsigned",
    "bool", "size_t", "ssize_t", "uint8_t", "uint16_t", "uint32_t", "uint64_t", "int8_t", "int16_t", "int32_t",
    "int64_t", "uintptr_t", NULL };
static const char *const kw_py[] = { "and", "as", "assert", "async", "await", "break", "class", "continue", "def",
    "del", "elif", "else", "except", "finally", "for", "from", "global", "if", "import", "in", "is", "lambda",
    "nonlocal", "not", "or", "pass", "raise", "return", "try", "while", "with", "yield", "True", "False", "None",
    NULL };
static const char *const kw_lua[] = { "and", "break", "do", "else", "elseif", "end", "false", "for", "function",
    "goto", "if", "in", "local", "nil", "not", "or", "repeat", "return", "then", "true", "until", "while", NULL };
static const char *const kw_sh[] = { "if", "then", "else", "elif", "fi", "for", "while", "until", "do", "done",
    "case", "esac", "in", "function", "return", "export", "local", "echo", "exit", NULL };

int syntax_lang(const char *path)
{
    const char *dot = path ? strrchr(path, '.') : NULL;
    if (!dot || strchr(dot, '/'))
        return LANG_NONE;
    if (!strcasecmp(dot, ".c") || !strcasecmp(dot, ".h"))
        return LANG_C;
    if (!strcasecmp(dot, ".py"))
        return LANG_PYTHON;
    if (!strcasecmp(dot, ".lua"))
        return LANG_LUA;
    if (!strcasecmp(dot, ".sh"))
        return LANG_SHELL;
    return LANG_NONE;
}

const char *syntax_lang_name(int lang)
{
    static const char *const n[] = { "Plain text", "C", "Python", "Lua", "Shell" };
    return lang >= 0 && lang <= LANG_SHELL ? n[lang] : n[0];
}

static bool ident_start(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool ident_char(char c) { return ident_start(c) || (c >= '0' && c <= '9'); }

static bool in_list(const char *const *l, const char *s, size_t n)
{
    for (; l && *l; l++)
        if (strlen(*l) == n && !memcmp(*l, s, n))
            return true;
    return false;
}

void syntax_classify(int lang, const char *b, size_t len, uint8_t *out)
{
    memset(out, SY_TEXT, len);
    if (lang == LANG_NONE)
        return;
    const char *const *kw = lang == LANG_C ? kw_c : lang == LANG_PYTHON ? kw_py : lang == LANG_LUA ? kw_lua : kw_sh;
    const char *const *ty = lang == LANG_C ? ty_c : NULL;
    bool line_start = true;
    for (size_t i = 0; i < len;) {
        char c = b[i];
        size_t start = i;
        int cls = -1;
        if (c == '\n') {
            line_start = true;
            i++;
            continue;
        }
        if (c == ' ' || c == '\t') {
            i++;
            continue;
        }
        /* comments */
        bool line_comment = (lang == LANG_C && c == '/' && i + 1 < len && b[i + 1] == '/') ||
                            ((lang == LANG_PYTHON || lang == LANG_SHELL) && c == '#') ||
                            (lang == LANG_LUA && c == '-' && i + 1 < len && b[i + 1] == '-');
        if (line_comment) {
            while (i < len && b[i] != '\n')
                i++;
            cls = SY_COMMENT;
        } else if (lang == LANG_C && c == '/' && i + 1 < len && b[i + 1] == '*') {
            i += 2;
            while (i < len && !(b[i] == '*' && i + 1 < len && b[i + 1] == '/'))
                i++;
            i = i < len ? i + 2 : len;
            cls = SY_COMMENT;
        } else if (lang == LANG_C && c == '#' && line_start) {
            while (i < len && b[i] != '\n')
                i++;
            cls = SY_PREPROC;
        } else if (c == '"' || c == '\'') {
            i++;
            while (i < len && b[i] != c && b[i] != '\n') {
                if (b[i] == '\\' && i + 1 < len && b[i + 1] != '\n')
                    i++;
                i++;
            }
            if (i < len && b[i] == c)
                i++;
            cls = SY_STRING;
        } else if (c >= '0' && c <= '9') {
            while (i < len && (ident_char(b[i]) || b[i] == '.'))
                i++;
            cls = SY_NUMBER;
        } else if (ident_start(c)) {
            while (i < len && ident_char(b[i]))
                i++;
            cls = in_list(kw, b + start, i - start) ? SY_KEYWORD : in_list(ty, b + start, i - start) ? SY_TYPE : SY_TEXT;
        } else {
            i++;
        }
        line_start = false;
        if (cls > 0)
            memset(out + start, cls, i - start);
    }
}

uint32_t syntax_color(int cls, bool dark)
{
    switch (cls) {
    case SY_KEYWORD: return dark ? RGB_(0xFF, 0x7A, 0xB2) : RGB_(0xAD, 0x1F, 0x6B);
    case SY_STRING: return dark ? RGB_(0xF0, 0xA0, 0x6A) : RGB_(0xB0, 0x40, 0x10);
    case SY_COMMENT: return dark ? RGB_(0x84, 0x90, 0x9C) : RGB_(0x5F, 0x6B, 0x76);
    case SY_NUMBER: return dark ? RGB_(0xD0, 0xBF, 0x69) : RGB_(0x27, 0x2A, 0xD8);
    case SY_PREPROC: return dark ? RGB_(0xFD, 0x8F, 0x3F) : RGB_(0x64, 0x38, 0x20);
    case SY_TYPE: return dark ? RGB_(0x5D, 0xD8, 0xFF) : RGB_(0x0B, 0x4F, 0x79);
    default: return dark ? RGB_(0xE6, 0xE6, 0xEA) : RGB_(0x1C, 0x1C, 0x22);
    }
}
