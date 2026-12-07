#ifndef AURORA_SYNTAX_H
#define AURORA_SYNTAX_H
/* 2.4: syntax highlighting for the Code editor (syntax.c; host-tested). */
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

enum syntax_lang { LANG_NONE = 0, LANG_C, LANG_PYTHON, LANG_LUA, LANG_SHELL };
enum syntax_class { SY_TEXT = 0, SY_KEYWORD, SY_STRING, SY_COMMENT, SY_NUMBER, SY_PREPROC, SY_TYPE };

int syntax_lang(const char *path);  /* by file name extension */
const char *syntax_lang_name(int lang);
/* One class per byte of buf (out has room for len bytes). */
void syntax_classify(int lang, const char *buf, size_t len, uint8_t *out);
uint32_t syntax_color(int cls, bool dark);

#endif
