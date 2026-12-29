/*
 * A7-PenOS Math OCR Normalization, Detection & Formatting Engine
 *
 * Pure C11, zero external/locale dependencies, fully host-testable.
 * Supports:
 *  - Math content detection (operators, Unicode math, Greek, exponents, geometry)
 *  - OCR math error normalization (context-aware, preserves variable letters)
 *  - Hybrid prose + LaTeX conversion (wraps only math spans in mixed CN/EN text,
 *    handles fractions a/b -> \frac{a}{b}, roots, superscripts/subscripts,
 *    Greek letters, geometry symbols, trig/log functions)
 *  - Plain / LaTeX / Markdown output formats
 */
#include "a7os/scan_session.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char  *buf;
    size_t cap;
    size_t len;
} strbuf_t;

static void sb_init(strbuf_t *sb, char *buf, size_t cap) {
    sb->buf = buf;
    sb->cap = cap;
    sb->len = 0;
    if (buf && cap > 0) buf[0] = '\0';
}

static void sb_putc(strbuf_t *sb, char c) {
    if (sb->buf && sb->len + 1 < sb->cap) {
        sb->buf[sb->len++] = c;
        sb->buf[sb->len] = '\0';
    }
}

static void sb_puts(strbuf_t *sb, const char *s) {
    if (!s || !sb->buf || sb->cap == 0) return;
    while (*s && sb->len + 1 < sb->cap) {
        sb->buf[sb->len++] = *s++;
    }
    sb->buf[sb->len] = '\0';
}

static void sb_putn(strbuf_t *sb, const char *s, size_t n) {
    if (!s || !sb->buf || sb->cap == 0) return;
    for (size_t i = 0; i < n && sb->len + 1 < sb->cap; i++) {
        sb->buf[sb->len++] = s[i];
    }
    sb->buf[sb->len] = '\0';
}

static bool is_ascii_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_ascii_alpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
static bool is_ascii_alnum(char c) { return is_ascii_digit(c) || is_ascii_alpha(c); }
static bool is_ascii_ws(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

/* Decode one UTF-8 codepoint, returning byte length (>=1, or 0 at NUL). */
static size_t utf8_next(const char *s, uint32_t *out_cp) {
    const unsigned char *u = (const unsigned char *)s;
    if (!u || u[0] == 0) {
        if (out_cp) *out_cp = 0;
        return 0;
    }
    if (u[0] < 0x80u) {
        if (out_cp) *out_cp = u[0];
        return 1;
    }
    if (u[0] >= 0xC2u && u[0] <= 0xDFu && (u[1] & 0xC0u) == 0x80u) {
        if (out_cp) *out_cp = ((uint32_t)(u[0] & 0x1Fu) << 6) | (u[1] & 0x3Fu);
        return 2;
    }
    if ((u[0] & 0xF0u) == 0xE0u && (u[1] & 0xC0u) == 0x80u && (u[2] & 0xC0u) == 0x80u) {
        uint32_t cp = ((uint32_t)(u[0] & 0x0Fu) << 12) |
                      ((uint32_t)(u[1] & 0x3Fu) << 6) |
                      (u[2] & 0x3Fu);
        if (cp >= 0x800u && !(cp >= 0xD800u && cp <= 0xDFFFu)) {
            if (out_cp) *out_cp = cp;
            return 3;
        }
    }
    if (u[0] >= 0xF0u && u[0] <= 0xF4u && (u[1] & 0xC0u) == 0x80u &&
        (u[2] & 0xC0u) == 0x80u && (u[3] & 0xC0u) == 0x80u) {
        uint32_t cp = ((uint32_t)(u[0] & 0x07u) << 18) |
                      ((uint32_t)(u[1] & 0x3Fu) << 12) |
                      ((uint32_t)(u[2] & 0x3Fu) << 6) |
                      (u[3] & 0x3Fu);
        if (cp >= 0x10000u && cp <= 0x10FFFFu) {
            if (out_cp) *out_cp = cp;
            return 4;
        }
    }
    if (out_cp) *out_cp = 0xFFFDu;
    return 1;
}

static bool is_cjk_cp(uint32_t cp) {
    return (cp >= 0x4E00u && cp <= 0x9FFFu) ||
           (cp >= 0x3400u && cp <= 0x4DBFu) ||
           (cp >= 0x3000u && cp <= 0x303Fu) ||
           (cp >= 0xFF01u && cp <= 0xFF0Fu) ||
           (cp >= 0xFF1Au && cp <= 0xFF20u);
}

static bool is_math_unicode_cp(uint32_t cp) {
    switch (cp) {
    case 0x00B0u: /* ° */
    case 0x00B1u: /* ± */
    case 0x00B2u: /* ² */
    case 0x00B3u: /* ³ */
    case 0x00B9u: /* ¹ */
    case 0x00BCu: /* ¼ */
    case 0x00BDu: /* ½ */
    case 0x00BEu: /* ¾ */
    case 0x00D7u: /* × */
    case 0x00F7u: /* ÷ */
    case 0x2070u: /* ⁰ */
    case 0x2074u: case 0x2075u: case 0x2076u: case 0x2077u: case 0x2078u: case 0x2079u:
    case 0x2080u: case 0x2081u: case 0x2082u: case 0x2083u: case 0x2084u:
    case 0x2085u: case 0x2086u: case 0x2087u: case 0x2088u: case 0x2089u:
    case 0x2200u: /* ∀ */
    case 0x2202u: /* ∂ */
    case 0x2203u: /* ∃ */
    case 0x2207u: /* ∇ */
    case 0x2208u: /* ∈ */
    case 0x2209u: /* ∉ */
    case 0x2211u: /* ∑ */
    case 0x2212u: /* − */
    case 0x2213u: /* ∓ */
    case 0x221Au: /* √ */
    case 0x221Du: /* ∝ */
    case 0x221Eu: /* ∞ */
    case 0x2220u: /* ∠ */
    case 0x2225u: /* ∥ */
    case 0x2227u: /* ∧ */
    case 0x2228u: /* ∨ */
    case 0x2229u: /* ∩ */
    case 0x222Au: /* ∪ */
    case 0x222Bu: /* ∫ */
    case 0x2234u: /* ∴ */
    case 0x2235u: /* ∵ */
    case 0x2248u: /* ≈ */
    case 0x2260u: /* ≠ */
    case 0x2261u: /* ≡ */
    case 0x2264u: /* ≤ */
    case 0x2265u: /* ≥ */
    case 0x2282u: /* ⊂ */
    case 0x2283u: /* ⊃ */
    case 0x2286u: /* ⊆ */
    case 0x2287u: /* ⊇ */
    case 0x22A5u: /* ⊥ */
    case 0x25B3u: /* △ */
        return true;
    default:
        break;
    }
    /* Greek letters frequently used in math/physics */
    if ((cp >= 0x0391u && cp <= 0x03A9u) || (cp >= 0x03B1u && cp <= 0x03C9u)) {
        return true;
    }
    return false;
}

static bool is_math_func_word(const char *s, size_t len) {
    static const char *const k_funcs[] = {
        "sin", "cos", "tan", "cot", "sec", "csc",
        "arcsin", "arccos", "arctan", "sinh", "cosh", "tanh",
        "log", "ln", "lg", "lim", "exp", "max", "min", "mod", "det"
    };
    for (size_t i = 0; i < sizeof(k_funcs) / sizeof(k_funcs[0]); i++) {
        if (strlen(k_funcs[i]) == len && memcmp(s, k_funcs[i], len) == 0) {
            return true;
        }
    }
    return false;
}

bool a7_scan_text_has_math(const char *utf8) {
    if (!utf8 || utf8[0] == '\0') return false;

    int op_hits = 0;
    int strong_hits = 0;
    bool has_digit = false;
    bool has_eq = false;

    const char *p = utf8;
    while (*p) {
        uint32_t cp = 0;
        size_t n = utf8_next(p, &cp);
        if (n == 0) break;

        if (is_math_unicode_cp(cp)) {
            strong_hits++;
        } else if (cp == '=' || cp == '<' || cp == '>') {
            has_eq = true;
            op_hits++;
        } else if (cp == '+' || cp == '*' || cp == '^' || cp == '_') {
            op_hits++;
            if (cp == '^' || cp == '_') strong_hits++;
            if (cp == '+' && p > utf8 && is_ascii_alnum(p[-1]) && is_ascii_alnum(p[n])) {
                strong_hits++;
            }
        } else if (cp == '/' || cp == '-') {
            /* Count '/' or '-' as math when flanked by digits/vars/parens */
            bool prev_math = (p > utf8) &&
                             (is_ascii_alnum(p[-1]) || p[-1] == ')' || p[-1] == ' ');
            bool next_math = is_ascii_alnum(p[n]) || p[n] == '(' || p[n] == ' ';
            if (prev_math && next_math) {
                op_hits++;
                /* Fraction like 1/2, 1/2x, a/b (exclude http:// or path) */
                if (cp == '/' && p > utf8 && is_ascii_alnum(p[-1]) && is_ascii_alnum(p[n]) &&
                    p[n] != '/') {
                    strong_hits++;
                }
            }
        } else if (cp >= '0' && cp <= '9') {
            has_digit = true;
        } else if (n == 1u && cp < 0x80u && is_ascii_alpha((char)cp)) {
            const char *wstart = p;
            while (is_ascii_alpha(*p)) p++;
            size_t wlen = (size_t)(p - wstart);
            if (is_math_func_word(wstart, wlen)) {
                strong_hits++;
            }
            if (p == wstart) p += n;
            continue;
        }
        p += n;
    }

    if (strong_hits >= 1) return true;
    if (has_eq && (has_digit || op_hits >= 2)) return true;
    if (has_digit && op_hits >= 2) return true;
    return false;
}

/* Normalize OCR math typos & fullwidth symbols */
bool a7_scan_math_normalize(const char *src, char *dst, size_t dst_sz) {
    if (!dst || dst_sz == 0) return false;
    dst[0] = '\0';
    if (!src) return false;

    strbuf_t sb;
    sb_init(&sb, dst, dst_sz);

    const char *p = src;
    while (*p) {
        uint32_t cp = 0;
        size_t n = utf8_next(p, &cp);
        if (n == 0) break;

        /* Normalize fullwidth math operators / brackets / minus variants */
        if (cp == 0xFF1Du) { sb_putc(&sb, '='); p += n; continue; }      /* ＝ */
        if (cp == 0xFF0Bu) { sb_putc(&sb, '+'); p += n; continue; }      /* ＋ */
        if (cp == 0xFF0Du || cp == 0x2212u) { sb_putc(&sb, '-'); p += n; continue; } /* － − */
        if (cp == 0xFF1Cu) { sb_putc(&sb, '<'); p += n; continue; }      /* ＜ */
        if (cp == 0xFF1Eu) { sb_putc(&sb, '>'); p += n; continue; }      /* ＞ */
        if (cp == 0xFF0Fu) { sb_putc(&sb, '/'); p += n; continue; }      /* ／ */
        if (cp == 0xFF0Au) { sb_putc(&sb, '*'); p += n; continue; }      /* ＊ */
        if (cp == 0xFF3Eu) { sb_putc(&sb, '^'); p += n; continue; }      /* ＾ */

        /* Fullwidth parens when adjacent to math operand */
        if (cp == 0xFF08u || cp == 0xFF09u) {
            bool near_math = false;
            if (p > src && (is_ascii_alnum(p[-1]) || p[-1] == '+' || p[-1] == '-' || p[-1] == '=')) {
                near_math = true;
            }
            if (p[n] && (is_ascii_alnum(p[n]) || p[n] == '+' || p[n] == '-' || p[n] == '=')) {
                near_math = true;
            }
            if (near_math) {
                sb_putc(&sb, cp == 0xFF08u ? '(' : ')');
                p += n;
                continue;
            }
        }

        /* OCR often confuses '-' between digits with em-dash '—' or Chinese '一' */
        if (cp == 0x2014u || cp == 0x2013u || cp == 0x4E00u) {
            const char *prev = (sb.len > 0) ? &sb.buf[sb.len - 1] : NULL;
            while (prev && prev > sb.buf && *prev == ' ') prev--;
            const char *nxt = p + n;
            while (*nxt == ' ') nxt++;
            if (prev && is_ascii_digit(*prev) && is_ascii_digit(*nxt)) {
                sb_putc(&sb, '-');
                p += n;
                continue;
            }
        }

        /* ASCII multi-char operators -> Unicode standard forms */
        if (cp == '<' && p[1] == '=') { sb_puts(&sb, "≤"); p += 2; continue; }
        if (cp == '>' && p[1] == '=') { sb_puts(&sb, "≥"); p += 2; continue; }
        if (cp == '!' && p[1] == '=') { sb_puts(&sb, "≠"); p += 2; continue; }
        if (cp == '+' && p[1] == '-') { sb_puts(&sb, "±"); p += 2; continue; }
        if (cp == '-' && p[1] == '+') { sb_puts(&sb, "∓"); p += 2; continue; }
        if (cp == '~' && p[1] == '=') { sb_puts(&sb, "≈"); p += 2; continue; }

        /* "3 x 4" or "3 X 4" with spaces around x/X between digits -> multiplication sign */
        if ((cp == 'x' || cp == 'X') && sb.len >= 2 && sb.buf[sb.len - 1] == ' ' &&
            is_ascii_digit(sb.buf[sb.len - 2]) && p[1] == ' ' && is_ascii_digit(p[2])) {
            sb_puts(&sb, "×");
            p += 1;
            continue;
        }

        sb_putn(&sb, p, n);
        p += n;
    }

    /* Trim leading/trailing spaces */
    size_t s = 0;
    while (sb.buf[s] && is_ascii_ws(sb.buf[s])) s++;
    size_t e = sb.len;
    while (e > s && is_ascii_ws(sb.buf[e - 1])) e--;
    if (s > 0 && e > s) {
        memmove(sb.buf, sb.buf + s, e - s);
    }
    sb.buf[e - s] = '\0';
    return true;
}

static const char *unicode_to_latex_cmd(uint32_t cp) {
    switch (cp) {
    case 0x00B0u: return "^{\\circ}";
    case 0x00B1u: return "\\pm ";
    case 0x00B2u: return "^{2}";
    case 0x00B3u: return "^{3}";
    case 0x00B9u: return "^{1}";
    case 0x00BCu: return "\\frac{1}{4}";
    case 0x00BDu: return "\\frac{1}{2}";
    case 0x00BEu: return "\\frac{3}{4}";
    case 0x00D7u: return "\\times ";
    case 0x00F7u: return "\\div ";
    case 0x2070u: return "^{0}";
    case 0x2074u: return "^{4}";
    case 0x2075u: return "^{5}";
    case 0x2076u: return "^{6}";
    case 0x2077u: return "^{7}";
    case 0x2078u: return "^{8}";
    case 0x2079u: return "^{9}";
    case 0x2080u: return "_{0}";
    case 0x2081u: return "_{1}";
    case 0x2082u: return "_{2}";
    case 0x2083u: return "_{3}";
    case 0x2084u: return "_{4}";
    case 0x2085u: return "_{5}";
    case 0x2086u: return "_{6}";
    case 0x2087u: return "_{7}";
    case 0x2088u: return "_{8}";
    case 0x2089u: return "_{9}";
    case 0x2200u: return "\\forall ";
    case 0x2202u: return "\\partial ";
    case 0x2203u: return "\\exists ";
    case 0x2207u: return "\\nabla ";
    case 0x2208u: return "\\in ";
    case 0x2209u: return "\\notin ";
    case 0x2211u: return "\\sum ";
    case 0x2212u: return "-";
    case 0x2213u: return "\\mp ";
    case 0x221Du: return "\\propto ";
    case 0x221Eu: return "\\infty ";
    case 0x2220u: return "\\angle ";
    case 0x2225u: return "\\parallel ";
    case 0x2227u: return "\\wedge ";
    case 0x2228u: return "\\vee ";
    case 0x2229u: return "\\cap ";
    case 0x222Au: return "\\cup ";
    case 0x222Bu: return "\\int ";
    case 0x2234u: return "\\therefore ";
    case 0x2235u: return "\\because ";
    case 0x2248u: return "\\approx ";
    case 0x2260u: return "\\ne ";
    case 0x2261u: return "\\equiv ";
    case 0x2264u: return "\\le ";
    case 0x2265u: return "\\ge ";
    case 0x2282u: return "\\subset ";
    case 0x2283u: return "\\supset ";
    case 0x2286u: return "\\subseteq ";
    case 0x2287u: return "\\supseteq ";
    case 0x22A5u: return "\\perp ";
    case 0x25B3u: return "\\triangle ";
    case 0x0394u: return "\\Delta ";
    case 0x03A9u: return "\\Omega ";
    case 0x03B1u: return "\\alpha ";
    case 0x03B2u: return "\\beta ";
    case 0x03B3u: return "\\gamma ";
    case 0x03B4u: return "\\delta ";
    case 0x03B5u: return "\\varepsilon ";
    case 0x03B8u: return "\\theta ";
    case 0x03BBu: return "\\lambda ";
    case 0x03BCu: return "\\mu ";
    case 0x03C0u: return "\\pi ";
    case 0x03C1u: return "\\rho ";
    case 0x03C3u: return "\\sigma ";
    case 0x03C4u: return "\\tau ";
    case 0x03C6u: return "\\phi ";
    case 0x03C9u: return "\\omega ";
    default:      return NULL;
    }
}

#define A7_MATH_MAX_DEPTH 16

/* Convert a pure-math segment (no CJK prose) into clean LaTeX body (no $ wrappers). */
static void convert_math_span_to_latex(const char *span, size_t span_len, strbuf_t *out, int rec_depth) {
    if (rec_depth > A7_MATH_MAX_DEPTH) {
        sb_putn(out, span, span_len);
        return;
    }
    /* Heap-allocate copy so 16-level recursion consumes ~1 KiB instead of ~18 KiB stack */
    if (span_len > 4095u) span_len = 4095u;
    char *tmp = (char *)malloc(span_len + 1u);
    if (!tmp) {
        sb_putn(out, span, span_len);
        return;
    }
    memcpy(tmp, span, span_len);
    tmp[span_len] = '\0';

    const char *p = tmp;
    while (*p) {
        uint32_t cp = 0;
        size_t n = utf8_next(p, &cp);
        if (n == 0) break;

        /* Radical: √(expr) or √123 or √x -> \sqrt{...} */
        if (cp == 0x221Au) {
            p += n;
            while (*p == ' ') p++;
            sb_puts(out, "\\sqrt{");
            if (*p == '(') {
                int depth = 1;
                p++;
                const char *inner = p;
                while (*p && depth > 0) {
                    if (*p == '(') depth++;
                    else if (*p == ')') depth--;
                    if (depth > 0) p++;
                }
                convert_math_span_to_latex(inner, (size_t)(p - inner), out, rec_depth + 1);
                if (*p == ')') p++;
            } else {
                const char *inner = p;
                while (is_ascii_alnum(*p) || *p == '.') p++;
                if (p > inner) {
                    sb_putn(out, inner, (size_t)(p - inner));
                }
            }
            sb_putc(out, '}');
            continue;
        }

        /* Simple parenthesized or atomic fraction: (a+b)/(c+d) or 1/2 or x/3 -> \frac{...}{...} */
        if (*p == '(') {
            const char *q = p + 1;
            int depth = 1;
            while (*q && depth > 0) {
                if (*q == '(') depth++;
                else if (*q == ')') depth--;
                q++;
            }
            if (depth == 0) {
                const char *slash = q;
                while (*slash == ' ') slash++;
                if (*slash == '/') {
                    const char *den = slash + 1;
                    while (*den == ' ') den++;
                    const char *den_start = den;
                    const char *den_end = den;
                    bool den_paren = false;
                    if (*den == '(') {
                        int d2 = 1;
                        den++;
                        den_start = den;
                        while (*den && d2 > 0) {
                            if (*den == '(') d2++;
                            else if (*den == ')') d2--;
                            if (d2 > 0) den++;
                        }
                        if (d2 == 0) {
                            den_end = den;
                            den_paren = true;
                        }
                    } else {
                        while (is_ascii_alnum(*den) || *den == '.') den++;
                        den_end = den;
                    }
                    if (den_end > den_start) {
                        sb_puts(out, "\\frac{");
                        convert_math_span_to_latex(p + 1, (size_t)((q - 1) - (p + 1)), out, rec_depth + 1);
                        sb_puts(out, "}{");
                        convert_math_span_to_latex(den_start, (size_t)(den_end - den_start), out, rec_depth + 1);
                        sb_putc(out, '}');
                        p = den_paren ? (den_end + 1) : den_end;
                        continue;
                    }
                }
            }
        }

        /* Atomic token fraction: e.g. 1/2, 3x/4, a/b (only when not preceded by '/') */
        if (is_ascii_alnum(*p)) {
            const char *num_start = p;
            const char *q = p;
            while (is_ascii_alnum(*q) || *q == '.') q++;
            if (*q == '/' && q > num_start && q[1] != '\0') {
                const char *den = q + 1;
                const char *den_start = den;
                const char *den_end = den;
                bool den_paren = false;
                if (*den == '(') {
                    int d2 = 1;
                    den++;
                    den_start = den;
                    while (*den && d2 > 0) {
                        if (*den == '(') d2++;
                        else if (*den == ')') d2--;
                        if (d2 > 0) den++;
                    }
                    if (d2 == 0) {
                        den_end = den;
                        den_paren = true;
                    }
                } else {
                    while (is_ascii_alnum(*den) || *den == '.') den++;
                    den_end = den;
                }
                if (den_end > den_start) {
                    sb_puts(out, "\\frac{");
                    sb_putn(out, num_start, (size_t)(q - num_start));
                    sb_puts(out, "}{");
                    convert_math_span_to_latex(den_start, (size_t)(den_end - den_start), out, rec_depth + 1);
                    sb_putc(out, '}');
                    p = den_paren ? (den_end + 1) : den_end;
                    continue;
                }
            }
        }

        /* Superscript / subscript: x^2 -> x^{2}, x^(n+1) -> x^{n+1}, a_12 -> a_{12} */
        if (*p == '^' || *p == '_') {
            char op = *p++;
            sb_putc(out, op);
            if (*p == '{') {
                sb_putc(out, *p++);
            } else if (*p == '(') {
                int depth = 1;
                p++;
                const char *inner = p;
                while (*p && depth > 0) {
                    if (*p == '(') depth++;
                    else if (*p == ')') depth--;
                    if (depth > 0) p++;
                }
                sb_putc(out, '{');
                convert_math_span_to_latex(inner, (size_t)(p - inner), out, rec_depth + 1);
                sb_putc(out, '}');
                if (*p == ')') p++;
            } else if (*p != '\0') {
                const char *tok = p;
                if (*p == '-' && is_ascii_alnum(p[1])) p++;
                while (is_ascii_alnum(*p)) p++;
                if (p > tok) {
                    sb_putc(out, '{');
                    sb_putn(out, tok, (size_t)(p - tok));
                    sb_putc(out, '}');
                }
            }
            continue;
        }

        /* Trig / log function names */
        if (is_ascii_alpha(*p)) {
            const char *w = p;
            while (is_ascii_alpha(*p)) p++;
            size_t wlen = (size_t)(p - w);
            if (is_math_func_word(w, wlen)) {
                sb_putc(out, '\\');
                sb_putn(out, w, wlen);
                if (*p != ' ' && *p != '(' && *p != '^' && *p != '_' && *p != '\0') {
                    sb_putc(out, ' ');
                }
            } else {
                sb_putn(out, w, wlen);
            }
            continue;
        }

        /* Unicode math/Greek/geometry mapping */
        const char *cmd = unicode_to_latex_cmd(cp);
        if (cmd) {
            sb_puts(out, cmd);
            p += n;
            continue;
        }

        if (*p == '*') {
            sb_puts(out, "\\cdot ");
            p++;
            continue;
        }

        sb_putn(out, p, n);
        p += n;
    }

    /* Collapse trailing space inside span */
    while (out->len > 0 && out->buf[out->len - 1] == ' ') {
        out->buf[--out->len] = '\0';
    }
    free(tmp);
}

bool a7_scan_math_to_latex(const char *src, char *dst, size_t dst_sz, bool wrap_delimiters) {
    if (!dst || dst_sz == 0) return false;
    dst[0] = '\0';
    if (!src || src[0] == '\0') return false;

    size_t norm_sz = 2048u;
    char *norm = (char *)malloc(norm_sz);
    if (!norm) return false;
    a7_scan_math_normalize(src, norm, norm_sz);

    /* Check if string contains CJK characters (mixed Chinese question + math formula) */
    bool has_cjk = false;
    for (const char *p = norm; *p;) {
        uint32_t cp = 0;
        size_t n = utf8_next(p, &cp);
        if (n == 0) break;
        if (is_cjk_cp(cp)) {
            has_cjk = true;
            break;
        }
        p += n;
    }

    strbuf_t sb;
    sb_init(&sb, dst, dst_sz);

    if (!has_cjk) {
        if (!a7_scan_text_has_math(norm)) {
            sb_puts(&sb, norm);
            free(norm);
            return true;
        }
        if (wrap_delimiters) sb_putc(&sb, '$');
        convert_math_span_to_latex(norm, strlen(norm), &sb, 0);
        if (wrap_delimiters) sb_putc(&sb, '$');
        free(norm);
        return true;
    }

    /* Hybrid prose + math segmentation:
     * Split on CJK characters/punctuation and convert non-CJK math segments inline. */
    const char *p = norm;
    while (*p) {
        uint32_t cp = 0;
        size_t n = utf8_next(p, &cp);
        if (n == 0) break;

        if (is_cjk_cp(cp)) {
            sb_putn(&sb, p, n);
            p += n;
            continue;
        }

        /* Collect maximal non-CJK segment */
        const char *seg_start = p;
        while (*p) {
            uint32_t c2 = 0;
            size_t n2 = utf8_next(p, &c2);
            if (n2 == 0 || is_cjk_cp(c2)) break;
            p += n2;
        }
        const char *seg_end = p;

        /* Preserve leading/trailing whitespace outside $...$ */
        const char *t0 = seg_start;
        while (t0 < seg_end && is_ascii_ws(*t0)) t0++;
        const char *t1 = seg_end;
        while (t1 > t0 && is_ascii_ws(t1[-1])) t1--;

        sb_putn(&sb, seg_start, (size_t)(t0 - seg_start));
        if (t1 > t0) {
            char sub[1024];
            size_t slen = (size_t)(t1 - t0);
            if (slen >= sizeof(sub)) slen = sizeof(sub) - 1;
            memcpy(sub, t0, slen);
            sub[slen] = '\0';

            /* Single variable letter flanked by CJK (e.g. "求 x 的值") or real math expression */
            bool single_var = (slen == 1 && is_ascii_alpha(sub[0]));
            bool seg_math = a7_scan_text_has_math(sub) ||
                            (single_var && a7_scan_text_has_math(norm));

            if (seg_math) {
                if (wrap_delimiters) sb_putc(&sb, '$');
                convert_math_span_to_latex(sub, slen, &sb, 0);
                if (wrap_delimiters) sb_putc(&sb, '$');
            } else {
                sb_putn(&sb, t0, slen);
            }
        }
        sb_putn(&sb, t1, (size_t)(seg_end - t1));
    }

    free(norm);
    return true;
}

bool a7_scan_format_line(const char *raw_text,
                         bool math_mode,
                         a7_ocr_format_t format,
                         char *out_text,
                         size_t out_sz,
                         bool *out_has_math) {
    if (!out_text || out_sz == 0) return false;
    out_text[0] = '\0';
    if (out_has_math) *out_has_math = false;
    if (!raw_text || raw_text[0] == '\0') return false;

    bool has_math = a7_scan_text_has_math(raw_text);
    if (out_has_math) *out_has_math = has_math;

    if (!math_mode) {
        snprintf(out_text, out_sz, "%s", raw_text);
        return true;
    }

    if (format == A7_OCR_FORMAT_PLAIN) {
        return a7_scan_math_normalize(raw_text, out_text, out_sz);
    }

    /* LATEX or MARKDOWN */
    size_t latex_sz = 2048u;
    char *latex = (char *)malloc(latex_sz);
    if (!latex || !a7_scan_math_to_latex(raw_text, latex, latex_sz, true)) {
        free(latex);
        snprintf(out_text, out_sz, "%s", raw_text);
        return true;
    }

    /* In Markdown mode, promote pure formula lines (wrapped in single $...$) to block $$...$$
     * if they contain equations/fractions/radicals. */
    size_t l = strlen(latex);
    if (format == A7_OCR_FORMAT_MARKDOWN && l >= 3 && latex[0] == '$' && latex[l - 1] == '$' &&
        strchr(latex + 1, '$') == &latex[l - 1] &&
        (strstr(latex, "\\frac") || strstr(latex, "\\sqrt") || strchr(latex, '='))) {
        snprintf(out_text, out_sz, "$%s$", latex);
    } else {
        snprintf(out_text, out_sz, "%s", latex);
    }
    free(latex);
    return true;
}

const char *a7_strip_kind_name(a7_strip_kind_t kind) {
    switch (kind) {
    case A7_STRIP_KIND_TEXT:   return "text";
    case A7_STRIP_KIND_MATH:   return "math";
    case A7_STRIP_KIND_FIGURE: return "figure";
    case A7_STRIP_KIND_AUTO:
    default:                   return "auto";
    }
}
