#ifndef A7OS_CALC_EVAL_H
#define A7OS_CALC_EVAL_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Format a finite double into a clean human-readable numeric string
 * (strips trailing decimal zeros, e.g. 12.500000 -> "12.5", -0 -> "0").
 */
void a7_calc_format_number(double val, char *out_fmt, size_t fmt_sz);

/*
 * Normalize raw OCR output into an evaluable ASCII math expression.
 * Converts Unicode math symbols (× -> *, ÷ -> /, −/— -> -, （ -> (, ） -> ),
 * π -> pi, √ -> sqrt, ² -> ^2, ³ -> ^3), full-width digits/operators,
 * strips Chinese prose prefixes (e.g. "计算:", "求") and trailing '=' / '?'.
 * Returns true if a non-empty normalized expression was produced.
 */
bool a7_calc_normalize_ocr(const char *ocr_text, char *out_expr, size_t out_sz);

/*
 * Evaluate a scientific mathematical expression with a supplied `ans` constant.
 *
 * Supported:
 *  - Binary operators: +, -, *, /, %, ^ (right-associative)
 *  - Unary operators: +, -
 *  - Parentheses: (...)
 *  - Implicit multiplication: 2pi, 3(4+5), (1+2)(3+4), 2sin(30), etc.
 *  - Constants (case-insensitive): pi, e, ans
 *  - Functions (case-insensitive): sin, cos, tan, asin, acos, atan,
 *    sqrt, abs, ln, log (base-10), exp, floor, ceil
 *
 * Returns true on success and populates out_val / out_fmt (when non-NULL).
 * Returns false on error and populates out_err with a Chinese diagnostic.
 */
bool a7_calc_eval_with_ans(const char *expr,
                           bool deg_mode,
                           double last_ans,
                           double *out_val,
                           char *out_fmt,
                           size_t fmt_sz,
                           char *out_err,
                           size_t err_sz);

/* Convenience wrapper calling a7_calc_eval_with_ans(..., last_ans = 0.0, ...). */
bool a7_calc_eval(const char *expr,
                  bool deg_mode,
                  double *out_val,
                  char *out_fmt,
                  size_t fmt_sz,
                  char *out_err,
                  size_t err_sz);

#ifdef __cplusplus
}
#endif

#endif /* A7OS_CALC_EVAL_H */
