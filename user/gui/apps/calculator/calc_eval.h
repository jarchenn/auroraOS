#ifndef AURORA_CALC_EVAL_H
#define AURORA_CALC_EVAL_H
#include <stdbool.h>

enum { CALC_OK = 0, CALC_EEMPTY, CALC_ESYNTAX, CALC_EDIV0, CALC_ERANGE };

/* Evaluates an arithmetic expression (+ - * / % ^, parentheses, unary
 * signs); returns CALC_OK and the value, or an error. */
int calc_eval(const char *text, double *out);
const char *calc_strerror(int err);

#endif
