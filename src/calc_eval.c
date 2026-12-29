/*
 * A7-PenOS Scientific Expression Evaluator & OCR Math Normalizer
 *
 * Pure C11 with zero <ctype.h> dependency (avoids uClibc __ctype_b_loc issues).
 * Recursive-descent parser supporting:
 *   +, -, *, /, %, ^ (right-associative), (), unary +/-, implicit multiplication,
 *   constants (pi, e, ans), and scientific functions (sin/cos/tan/asin/acos/atan,
 *   sqrt, abs, ln, log, exp, floor, ceil) in DEG or RAD mode.
 */
#include "a7os/calc_eval.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CALC_PI           3.14159265358979323846
#define CALC_E            2.71828182845904523536
#define CALC_MAX_DEPTH    64
#define CALC_IDENT_MAX    32

/* ---------------- Locale-Free Character Helpers (No <ctype.h>) ---------------- */

static bool is_digit_c(char c) {
    return c >= '0' && c <= '9';
}

static bool is_alpha_c(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static bool is_space_c(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static char to_lower_c(char c) {
    if (c >= 'A' && c <= 'Z') {
        return (char)(c - 'A' + 'a');
    }
    return c;
}

static bool str_eq_ci(const char *a, const char *b) {
    while (*a && *b) {
        if (to_lower_c(*a) != to_lower_c(*b)) return false;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

/* ---------------- UTF-8 Decoding & OCR Normalization ---------------- */

typedef struct {
    char  *buf;
    size_t cap;
    size_t len;
} calc_sb_t;

static void sb_init(calc_sb_t *sb, char *buf, size_t cap) {
    sb->buf = buf;
    sb->cap = cap;
    sb->len = 0;
    if (buf && cap > 0) buf[0] = '\0';
}

static void sb_putc(calc_sb_t *sb, char c) {
    if (sb->buf && sb->len + 1 < sb->cap) {
        sb->buf[sb->len++] = c;
        sb->buf[sb->len] = '\0';
    }
}

static void sb_puts(calc_sb_t *sb, const char *s) {
    if (!s || !sb->buf || sb->cap == 0) return;
    while (*s && sb->len + 1 < sb->cap) {
        sb->buf[sb->len++] = *s++;
    }
    sb->buf[sb->len] = '\0';
}

static size_t utf8_decode(const char *s, unsigned int *out_cp) {
    const unsigned char *u = (const unsigned char *)s;
    if (!u || u[0] == 0) {
        if (out_cp) *out_cp = 0;
        return 0;
    }
    if (u[0] < 0x80u) {
        if (out_cp) *out_cp = u[0];
        return 1;
    }
    if ((u[0] & 0xE0u) == 0xC0u && (u[1] & 0xC0u) == 0x80u) {
        if (out_cp) *out_cp = ((unsigned int)(u[0] & 0x1Fu) << 6) | (u[1] & 0x3Fu);
        return 2;
    }
    if ((u[0] & 0xF0u) == 0xE0u && (u[1] & 0xC0u) == 0x80u && (u[2] & 0xC0u) == 0x80u) {
        if (out_cp) {
            *out_cp = ((unsigned int)(u[0] & 0x0Fu) << 12) |
                      ((unsigned int)(u[1] & 0x3Fu) << 6) |
                      (u[2] & 0x3Fu);
        }
        return 3;
    }
    if ((u[0] & 0xF8u) == 0xF0u && (u[1] & 0xC0u) == 0x80u &&
        (u[2] & 0xC0u) == 0x80u && (u[3] & 0xC0u) == 0x80u) {
        if (out_cp) {
            *out_cp = ((unsigned int)(u[0] & 0x07u) << 18) |
                      ((unsigned int)(u[1] & 0x3Fu) << 12) |
                      ((unsigned int)(u[2] & 0x3Fu) << 6) |
                      (u[3] & 0x3Fu);
        }
        return 4;
    }
    if (out_cp) *out_cp = u[0];
    return 1;
}

static bool is_cjk_or_cn_punct(unsigned int cp) {
    if (cp >= 0x4E00u && cp <= 0x9FFFu) return true; /* CJK Unified Ideographs */
    if (cp >= 0x3400u && cp <= 0x4DBFu) return true; /* CJK Ext A */
    if (cp >= 0x3000u && cp <= 0x303Fu) return true; /* CJK Symbols & Punctuation */
    if (cp == 0xFF1Au || cp == 0xFF0Cu || cp == 0xFF1Bu ||
        cp == 0xFF1Fu || cp == 0xFF01u) {
        return true; /* ：，；？！ */
    }
    return false;
}

static bool is_prefix_sep_cp(unsigned int cp) {
    return cp == ' ' || cp == '\t' || cp == '\r' || cp == '\n' ||
           cp == ':' || cp == ';' || cp == ',' ||
           cp == 0xFF1Au || cp == 0xFF0Cu || cp == 0xFF1Bu ||
           cp == 0x3001u || cp == 0x3002u || cp == 0x3000u;
}

static bool starts_with_str(const char *s, const char *prefix, size_t *out_len) {
    size_t plen = strlen(prefix);
    if (strncmp(s, prefix, plen) == 0) {
        if (out_len) *out_len = plen;
        return true;
    }
    return false;
}

/* Skip optional leading Chinese prose prefixes and question numbering */
static const char *skip_ocr_prefixes(const char *s) {
    static const char *const k_cn_prefixes[] = {
        "\xE8\xAE\xA1\xE7\xAE\x97", /* 计算 */
        "\xE6\xB1\x82\xE5\x80\xBC", /* 求值 */
        "\xE6\xB1\x82\xE8\xA7\xA3", /* 求解 */
        "\xE5\x8C\x96\xE7\xAE\x80", /* 化简 */
        "\xE4\xBC\xB0\xE7\xAE\x97", /* 估算 */
        "\xE5\x8F\xA3\xE7\xAE\x97", /* 口算 */
        "\xE7\xAE\x97\xE5\xBC\x8F", /* 算式 */
        "\xE5\x8E\x9F\xE5\xBC\x8F", /* 原式 */
        "\xE7\xAD\x94\xE6\xA1\x88", /* 答案 */
        "\xE7\xBB\x93\xE6\x9E\x9C", /* 结果 */
        "\xE5\xB7\xB2\xE7\x9F\xA5", /* 已知 */
        "\xE6\xB1\x82",             /* 求 */
        "\xE8\xA7\xA3",             /* 解 */
        "\xE5\x88\x99",             /* 则 */
        "\xE8\x8B\xA5",             /* 若 */
    };

    for (;;) {
        const char *before = s;
        while (*s) {
            unsigned int cp = 0;
            size_t n = utf8_decode(s, &cp);
            if (n == 0) break;
            if (is_prefix_sep_cp(cp)) {
                s += n;
            } else {
                break;
            }
        }

        /* Optional leading item number like "1. " or "2、" (never strip decimals like "1.5") */
        if (is_digit_c(*s)) {
            const char *q = s;
            while (is_digit_c(*q)) q++;
            unsigned int next_cp = 0;
            size_t next_n = utf8_decode(q, &next_cp);
            if (next_cp == 0x3001u) { /* 、 */
                s = q + next_n;
                continue;
            }
            if (next_cp == '.') {
                unsigned int after_dot = 0;
                (void)utf8_decode(q + 1, &after_dot);
                if (after_dot == ' ' || after_dot == '\t' || is_cjk_or_cn_punct(after_dot)) {
                    s = q + 1;
                    continue;
                }
            }
        }

        /* Match known Chinese prompt prefixes */
        bool matched_kw = false;
        for (size_t i = 0; i < sizeof(k_cn_prefixes) / sizeof(k_cn_prefixes[0]); i++) {
            size_t plen = 0;
            if (starts_with_str(s, k_cn_prefixes[i], &plen)) {
                s += plen;
                matched_kw = true;
                break;
            }
        }
        if (matched_kw) continue;

        /* Also skip any generic leading CJK prose characters before the expression */
        unsigned int cp = 0;
        size_t n = utf8_decode(s, &cp);
        if (n > 0 && is_cjk_or_cn_punct(cp)) {
            s += n;
            continue;
        }

        if (s == before) break;
    }
    return s;
}

static bool is_fullwidth_digit(unsigned int cp, char *out_ch) {
    if (cp >= 0xFF10u && cp <= 0xFF19u) {
        *out_ch = (char)('0' + (cp - 0xFF10u));
        return true;
    }
    return false;
}

static bool is_fullwidth_alpha(unsigned int cp, char *out_ch) {
    if (cp >= 0xFF21u && cp <= 0xFF3Au) {
        *out_ch = (char)('A' + (cp - 0xFF21u));
        return true;
    }
    if (cp >= 0xFF41u && cp <= 0xFF5Au) {
        *out_ch = (char)('a' + (cp - 0xFF41u));
        return true;
    }
    return false;
}

static bool is_superscript_digit(unsigned int cp, char *out_digit) {
    switch (cp) {
    case 0x2070u: *out_digit = '0'; return true;
    case 0x00B9u: *out_digit = '1'; return true;
    case 0x00B2u: *out_digit = '2'; return true;
    case 0x00B3u: *out_digit = '3'; return true;
    case 0x2074u: *out_digit = '4'; return true;
    case 0x2075u: *out_digit = '5'; return true;
    case 0x2076u: *out_digit = '6'; return true;
    case 0x2077u: *out_digit = '7'; return true;
    case 0x2078u: *out_digit = '8'; return true;
    case 0x2079u: *out_digit = '9'; return true;
    default: return false;
    }
}

bool a7_calc_normalize_ocr(const char *ocr_text, char *out_expr, size_t out_sz) {
    if (!out_expr || out_sz == 0) return false;
    out_expr[0] = '\0';
    if (!ocr_text || ocr_text[0] == '\0') return false;

    const char *p = skip_ocr_prefixes(ocr_text);
    calc_sb_t sb;
    sb_init(&sb, out_expr, out_sz);

    while (*p) {
        unsigned int cp = 0;
        size_t n = utf8_decode(p, &cp);
        if (n == 0) break;

        char mapped = 0;
        if (cp == ' ' || cp == '\t' || cp == '\r' || cp == '\n' || cp == 0x3000u) {
            /* Collapse whitespace to at most a single space (avoid leading space) */
            if (sb.len > 0 && sb.buf[sb.len - 1] != ' ') {
                sb_putc(&sb, ' ');
            }
            p += n;
            continue;
        }

        /* Stop at '=' / '＝' if remainder has only whitespace, '?', or CJK prose */
        if (cp == '=' || cp == 0xFF1Du) {
            const char *q = p + n;
            bool only_tail = true;
            while (*q) {
                unsigned int qcp = 0;
                size_t qn = utf8_decode(q, &qcp);
                if (qn == 0) break;
                if (qcp == ' ' || qcp == '\t' || qcp == '\r' || qcp == '\n' ||
                    qcp == '?' || qcp == 0xFF1Fu || qcp == '=' || qcp == 0xFF1Du ||
                    qcp == '_' || qcp == '.' || qcp == 0x3002u ||
                    is_cjk_or_cn_punct(qcp)) {
                    q += qn;
                } else {
                    only_tail = false;
                    break;
                }
            }
            if (only_tail) {
                break;
            }
            /* Mid-string '=' (e.g. "x = 2+3"): reset and evaluate RHS */
            sb_init(&sb, out_expr, out_sz);
            p += n;
            continue;
        }

        /* Stop if trailing CJK prose starts after we already collected math content */
        if (is_cjk_or_cn_punct(cp)) {
            if (sb.len > 0) {
                break;
            }
            p += n;
            continue;
        }

        if (cp == '?' || cp == 0xFF1Fu) {
            p += n;
            continue;
        }

        if (is_fullwidth_digit(cp, &mapped) || is_fullwidth_alpha(cp, &mapped)) {
            sb_putc(&sb, mapped);
            p += n;
            continue;
        }

        if (is_superscript_digit(cp, &mapped)) {
            sb_putc(&sb, '^');
            sb_putc(&sb, mapped);
            p += n;
            continue;
        }

        switch (cp) {
        case 0x00D7u: /* × */
        case 0x00B7u: /* · */
        case 0x2022u: /* • */
        case 0x2217u: /* ∗ */
        case 0x2715u: /* ✕ */
        case 0x2716u: /* ✖ */
        case 0xFF0Au: /* ＊ */
            sb_putc(&sb, '*');
            p += n;
            continue;

        case 0x00F7u: /* ÷ */
        case 0xFF0Fu: /* ／ */
        case 0x2236u: /* ∶ */
            sb_putc(&sb, '/');
            p += n;
            continue;

        case 0x2212u: /* − */
        case 0x2014u: /* — */
        case 0x2013u: /* – */
        case 0x2015u: /* ― */
        case 0xFF0Du: /* － */
            sb_putc(&sb, '-');
            p += n;
            continue;

        case 0xFF0Bu: /* ＋ */
            sb_putc(&sb, '+');
            p += n;
            continue;

        case 0xFF08u: /* （ */
        case '[':
        case 0xFF3Bu: /* ［ */
        case '{':
        case 0xFF5Bu: /* ｛ */
            sb_putc(&sb, '(');
            p += n;
            continue;

        case 0xFF09u: /* ） */
        case ']':
        case 0xFF3Du: /* ］ */
        case '}':
        case 0xFF5Du: /* ｝ */
            sb_putc(&sb, ')');
            p += n;
            continue;

        case 0xFF05u: /* ％ */
            sb_putc(&sb, '%');
            p += n;
            continue;

        case 0xFF0Eu: /* ． */
            sb_putc(&sb, '.');
            p += n;
            continue;

        case 0xFF3Eu: /* ＾ */
            sb_putc(&sb, '^');
            p += n;
            continue;

        case 0x03C0u: /* π */
        case 0x03A0u: /* Π */
            sb_puts(&sb, "pi");
            p += n;
            continue;

        case 0x221Au: { /* √ */
            sb_puts(&sb, "sqrt");
            p += n;
            /* Skip optional space immediately after √ */
            const char *q = p;
            while (*q == ' ' || *q == '\t') q++;
            unsigned int ncp = 0;
            size_t nn = utf8_decode(q, &ncp);
            if (ncp == '(' || ncp == 0xFF08u || ncp == '[' || ncp == '{') {
                /* √(expr) -> sqrt(expr) */
                p = q;
            } else if ((ncp < 128u && (is_digit_c((char)ncp) || ncp == '.')) ||
                       (ncp >= 0xFF10u && ncp <= 0xFF19u)) {
                /* √16 or √2.5 -> sqrt(16) or sqrt(2.5) */
                sb_putc(&sb, '(');
                p = q;
                while (*p) {
                    unsigned int dcp = 0;
                    size_t dn = utf8_decode(p, &dcp);
                    char dch = 0;
                    if (dcp < 128u && (is_digit_c((char)dcp) || dcp == '.')) {
                        sb_putc(&sb, (char)dcp);
                        p += dn;
                    } else if (is_fullwidth_digit(dcp, &dch)) {
                        sb_putc(&sb, dch);
                        p += dn;
                    } else if (dcp == 0xFF0Eu) {
                        sb_putc(&sb, '.');
                        p += dn;
                    } else {
                        break;
                    }
                }
                sb_putc(&sb, ')');
            } else if (ncp == 0x03C0u || ncp == 0x03A0u) {
                /* √π -> sqrt(pi) */
                sb_puts(&sb, "(pi)");
                p = q + nn;
            }
            continue;
        }

        default:
            break;
        }

        /* Printable ASCII pass-through */
        if (cp >= 0x20u && cp < 0x7Fu) {
            char ch = (char)cp;
            /* Convert standalone OCR 'x'/'X' between numbers/parens into '*' (never touch 'exp') */
            if ((ch == 'x' || ch == 'X') && sb.len > 0) {
                char prev = sb.buf[sb.len - 1];
                size_t bi = sb.len;
                while (bi > 0 && sb.buf[bi - 1] == ' ') bi--;
                if (bi > 0) prev = sb.buf[bi - 1];
                const char *nxt = p + n;
                while (*nxt == ' ' || *nxt == '\t') nxt++;
                unsigned int ncp = 0;
                (void)utf8_decode(nxt, &ncp);
                bool prev_val = is_digit_c(prev) || prev == ')';
                bool next_val = (ncp < 128u && (is_digit_c((char)ncp) || ncp == '(')) ||
                                ncp == 0xFF08u || ncp == 0x221Au || ncp == 0x03C0u ||
                                (ncp >= 0xFF10u && ncp <= 0xFF19u);
                if (prev_val && next_val) {
                    sb_putc(&sb, '*');
                    p += n;
                    continue;
                }
            }
            sb_putc(&sb, ch);
        }
        p += n;
    }

    /* Trim trailing whitespace and trailing stray punctuation (=, ?, :, ;, ,) */
    while (sb.len > 0) {
        char last = sb.buf[sb.len - 1];
        if (is_space_c(last) || last == '=' || last == '?' ||
            last == ':' || last == ';' || last == ',') {
            sb.buf[--sb.len] = '\0';
        } else {
            break;
        }
    }

    return sb.len > 0;
}

/* ---------------- Number Formatting ---------------- */

void a7_calc_format_number(double val, char *out_fmt, size_t fmt_sz) {
    if (!out_fmt || fmt_sz == 0) return;

    if (isnan(val)) {
        snprintf(out_fmt, fmt_sz, "NaN");
        return;
    }
    if (isinf(val)) {
        snprintf(out_fmt, fmt_sz, val < 0.0 ? "-Inf" : "Inf");
        return;
    }
    if (val == 0.0) {
        snprintf(out_fmt, fmt_sz, "0");
        return;
    }

    double av = fabs(val);
    if (av < 1e12 && av >= 1e-6) {
        double rounded = round(val);
        if (fabs(val - rounded) <= 1e-11 * (av > 1.0 ? av : 1.0)) {
            if (rounded == 0.0) rounded = 0.0;
            snprintf(out_fmt, fmt_sz, "%.0f", rounded);
            if (strcmp(out_fmt, "-0") == 0) {
                snprintf(out_fmt, fmt_sz, "0");
            }
            return;
        }
    }

    char tmp[64];
    snprintf(tmp, sizeof(tmp), "%.12g", val);

    /* Strip any residual trailing zeros in non-exponent decimal strings */
    if (strchr(tmp, '.') != NULL && strchr(tmp, 'e') == NULL && strchr(tmp, 'E') == NULL) {
        size_t tlen = strlen(tmp);
        while (tlen > 0 && tmp[tlen - 1] == '0') {
            tmp[--tlen] = '\0';
        }
        if (tlen > 0 && tmp[tlen - 1] == '.') {
            tmp[--tlen] = '\0';
        }
    }
    if (strcmp(tmp, "-0") == 0) {
        tmp[0] = '0';
        tmp[1] = '\0';
    }
    snprintf(out_fmt, fmt_sz, "%s", tmp);
}

/* ---------------- Lexer & Recursive-Descent Parser ---------------- */

typedef enum {
    TOK_END = 0,
    TOK_NUM,
    TOK_IDENT,
    TOK_PLUS,
    TOK_MINUS,
    TOK_MUL,
    TOK_DIV,
    TOK_MOD,
    TOK_POW,
    TOK_LPAREN,
    TOK_RPAREN,
    TOK_ERR,
} calc_tok_kind_t;

typedef struct {
    calc_tok_kind_t kind;
    double          num_val;
    char            ident[CALC_IDENT_MAX];
} calc_tok_t;

typedef struct {
    const char     *src;
    size_t          pos;
    bool            deg_mode;
    double          last_ans;
    calc_tok_t      cur;
    calc_tok_kind_t prev_kind;
    int             depth;
    bool            has_err;
    char            err[128];
} calc_parser_t;

static void parser_set_err(calc_parser_t *ps, const char *msg) {
    if (!ps->has_err) {
        ps->has_err = true;
        snprintf(ps->err, sizeof(ps->err), "%s", msg ? msg : "计算错误");
    }
}

static void parser_next(calc_parser_t *ps) {
    ps->prev_kind = ps->cur.kind;
    ps->cur.kind = TOK_END;
    ps->cur.num_val = 0.0;
    ps->cur.ident[0] = '\0';

    while (ps->src[ps->pos] != '\0' && is_space_c(ps->src[ps->pos])) {
        ps->pos++;
    }

    char c = ps->src[ps->pos];
    if (c == '\0') {
        ps->cur.kind = TOK_END;
        return;
    }

    /* Number literal: digits / decimal / optional scientific notation (only when followed by digits) */
    if (is_digit_c(c) || (c == '.' && is_digit_c(ps->src[ps->pos + 1]))) {
        size_t start = ps->pos;
        bool has_dot = false;
        while (is_digit_c(ps->src[ps->pos]) || (!has_dot && ps->src[ps->pos] == '.')) {
            if (ps->src[ps->pos] == '.') has_dot = true;
            ps->pos++;
        }

        /* Scientific notation only if e/E is followed by [+-]?digit so "2e" parses as 2 * e */
        if (ps->src[ps->pos] == 'e' || ps->src[ps->pos] == 'E') {
            size_t ep = ps->pos + 1;
            if (ps->src[ep] == '+' || ps->src[ep] == '-') {
                ep++;
            }
            if (is_digit_c(ps->src[ep])) {
                ps->pos = ep;
                while (is_digit_c(ps->src[ps->pos])) {
                    ps->pos++;
                }
            }
        }

        size_t nlen = ps->pos - start;
        char nbuf[64];
        if (nlen >= sizeof(nbuf)) {
            ps->cur.kind = TOK_ERR;
            parser_set_err(ps, "数字过长");
            return;
        }
        memcpy(nbuf, ps->src + start, nlen);
        nbuf[nlen] = '\0';

        char *endp = NULL;
        double v = strtod(nbuf, &endp);
        if (!endp || *endp != '\0') {
            ps->cur.kind = TOK_ERR;
            parser_set_err(ps, "数字格式错误");
            return;
        }
        ps->cur.kind = TOK_NUM;
        ps->cur.num_val = v;
        return;
    }

    /* Identifier (constant or function name) */
    if (is_alpha_c(c)) {
        size_t ilen = 0;
        while (is_alpha_c(ps->src[ps->pos])) {
            if (ilen + 1 < sizeof(ps->cur.ident)) {
                ps->cur.ident[ilen++] = to_lower_c(ps->src[ps->pos]);
            }
            ps->pos++;
        }
        ps->cur.ident[ilen] = '\0';
        ps->cur.kind = TOK_IDENT;
        return;
    }

    ps->pos++;
    switch (c) {
    case '+': ps->cur.kind = TOK_PLUS; break;
    case '-': ps->cur.kind = TOK_MINUS; break;
    case '*': ps->cur.kind = TOK_MUL; break;
    case '/': ps->cur.kind = TOK_DIV; break;
    case '%': ps->cur.kind = TOK_MOD; break;
    case '^': ps->cur.kind = TOK_POW; break;
    case '(': ps->cur.kind = TOK_LPAREN; break;
    case ')': ps->cur.kind = TOK_RPAREN; break;
    default: {
        char msg[64];
        if ((unsigned char)c >= 0x20u && (unsigned char)c < 0x7Fu) {
            snprintf(msg, sizeof(msg), "非法字符: '%c'", c);
        } else {
            snprintf(msg, sizeof(msg), "包含非法字符");
        }
        ps->cur.kind = TOK_ERR;
        parser_set_err(ps, msg);
        break;
    }
    }
}

static double parse_add(calc_parser_t *ps);
static double parse_unary(calc_parser_t *ps);
static double parse_power(calc_parser_t *ps);

static bool is_known_func(const char *name) {
    return str_eq_ci(name, "sin") || str_eq_ci(name, "cos") || str_eq_ci(name, "tan") ||
           str_eq_ci(name, "asin") || str_eq_ci(name, "acos") || str_eq_ci(name, "atan") ||
           str_eq_ci(name, "sqrt") || str_eq_ci(name, "abs") || str_eq_ci(name, "ln") ||
           str_eq_ci(name, "log") || str_eq_ci(name, "exp") || str_eq_ci(name, "floor") ||
           str_eq_ci(name, "ceil");
}

static double eval_func(calc_parser_t *ps, const char *name, double arg) {
    if (ps->has_err) return 0.0;

    if (str_eq_ci(name, "sin")) {
        if (ps->deg_mode) {
            double m = fmod(arg, 180.0);
            if (fabs(m) < 1e-12 || fabs(fabs(m) - 180.0) < 1e-12) return 0.0;
            return sin(arg * CALC_PI / 180.0);
        }
        return sin(arg);
    }
    if (str_eq_ci(name, "cos")) {
        if (ps->deg_mode) {
            double m = fmod(fabs(arg), 180.0);
            if (fabs(m - 90.0) < 1e-12) return 0.0;
            return cos(arg * CALC_PI / 180.0);
        }
        return cos(arg);
    }
    if (str_eq_ci(name, "tan")) {
        if (ps->deg_mode) {
            double m = fmod(fabs(arg), 180.0);
            if (fabs(m - 90.0) < 1e-9) {
                parser_set_err(ps, "定义域错误: tan无定义");
                return 0.0;
            }
            if (fabs(m) < 1e-12 || fabs(m - 180.0) < 1e-12) return 0.0;
            return tan(arg * CALC_PI / 180.0);
        }
        if (fabs(cos(arg)) < 1e-12) {
            parser_set_err(ps, "定义域错误: tan无定义");
            return 0.0;
        }
        return tan(arg);
    }
    if (str_eq_ci(name, "asin")) {
        if (arg < -1.0 || arg > 1.0) {
            parser_set_err(ps, "定义域错误: asin范围[-1,1]");
            return 0.0;
        }
        double r = asin(arg);
        return ps->deg_mode ? (r * 180.0 / CALC_PI) : r;
    }
    if (str_eq_ci(name, "acos")) {
        if (arg < -1.0 || arg > 1.0) {
            parser_set_err(ps, "定义域错误: acos范围[-1,1]");
            return 0.0;
        }
        double r = acos(arg);
        return ps->deg_mode ? (r * 180.0 / CALC_PI) : r;
    }
    if (str_eq_ci(name, "atan")) {
        double r = atan(arg);
        return ps->deg_mode ? (r * 180.0 / CALC_PI) : r;
    }
    if (str_eq_ci(name, "sqrt")) {
        if (arg < 0.0) {
            parser_set_err(ps, "定义域错误: 负数不能开方");
            return 0.0;
        }
        return sqrt(arg);
    }
    if (str_eq_ci(name, "abs")) {
        return fabs(arg);
    }
    if (str_eq_ci(name, "ln")) {
        if (arg <= 0.0) {
            parser_set_err(ps, "定义域错误: 对数真数须>0");
            return 0.0;
        }
        return log(arg);
    }
    if (str_eq_ci(name, "log")) {
        if (arg <= 0.0) {
            parser_set_err(ps, "定义域错误: 对数真数须>0");
            return 0.0;
        }
        return log10(arg);
    }
    if (str_eq_ci(name, "exp")) {
        double r = exp(arg);
        if (isinf(r) || isnan(r)) {
            parser_set_err(ps, "数值溢出");
            return 0.0;
        }
        return r;
    }
    if (str_eq_ci(name, "floor")) {
        return floor(arg);
    }
    if (str_eq_ci(name, "ceil")) {
        return ceil(arg);
    }

    parser_set_err(ps, "未知函数");
    return 0.0;
}

static double parse_primary(calc_parser_t *ps) {
    if (ps->has_err) return 0.0;
    if (ps->depth >= CALC_MAX_DEPTH) {
        parser_set_err(ps, "算式嵌套过深");
        return 0.0;
    }

    if (ps->cur.kind == TOK_NUM) {
        double v = ps->cur.num_val;
        parser_next(ps);
        return v;
    }

    if (ps->cur.kind == TOK_LPAREN) {
        ps->depth++;
        parser_next(ps);
        if (ps->cur.kind == TOK_RPAREN) {
            parser_set_err(ps, "空括号语法错误");
            ps->depth--;
            return 0.0;
        }
        double v = parse_add(ps);
        ps->depth--;
        if (ps->has_err) return 0.0;
        if (ps->cur.kind != TOK_RPAREN) {
            parser_set_err(ps, "括号不匹配");
            return 0.0;
        }
        parser_next(ps);
        return v;
    }

    if (ps->cur.kind == TOK_IDENT) {
        char name[CALC_IDENT_MAX];
        snprintf(name, sizeof(name), "%s", ps->cur.ident);
        parser_next(ps);

        if (str_eq_ci(name, "pi")) return CALC_PI;
        if (str_eq_ci(name, "e"))  return CALC_E;
        if (str_eq_ci(name, "ans")) return ps->last_ans;

        if (is_known_func(name)) {
            double arg = 0.0;
            ps->depth++;
            if (ps->cur.kind == TOK_LPAREN) {
                parser_next(ps);
                if (ps->cur.kind == TOK_RPAREN) {
                    parser_set_err(ps, "函数缺少参数");
                    ps->depth--;
                    return 0.0;
                }
                arg = parse_add(ps);
                if (!ps->has_err) {
                    if (ps->cur.kind != TOK_RPAREN) {
                        parser_set_err(ps, "括号不匹配");
                        ps->depth--;
                        return 0.0;
                    }
                    parser_next(ps);
                }
            } else {
                /* Also support parenthesis-free invocation such as "sqrt 16" or "sin 30" */
                arg = parse_unary(ps);
            }
            ps->depth--;
            return eval_func(ps, name, arg);
        }

        char msg[80];
        snprintf(msg, sizeof(msg), "未知符号: %s", name);
        parser_set_err(ps, msg);
        return 0.0;
    }

    if (ps->cur.kind == TOK_RPAREN) {
        parser_set_err(ps, "括号不匹配");
    } else if (ps->cur.kind == TOK_END) {
        parser_set_err(ps, "算式不完整");
    } else if (ps->cur.kind != TOK_ERR) {
        parser_set_err(ps, "语法错误");
    }
    return 0.0;
}

/* Right-associative exponentiation: primary ( '^' unary_expr )? */
static double parse_power(calc_parser_t *ps) {
    double base = parse_primary(ps);
    if (ps->has_err) return 0.0;

    if (ps->cur.kind == TOK_POW) {
        ps->depth++;
        parser_next(ps);
        double exponent = parse_unary(ps);
        ps->depth--;
        if (ps->has_err) return 0.0;

        if (base == 0.0 && exponent < 0.0) {
            parser_set_err(ps, "除数不能为零");
            return 0.0;
        }
        if (base < 0.0 && floor(exponent) != exponent) {
            parser_set_err(ps, "定义域错误: 负数非整数次幂");
            return 0.0;
        }
        double r = pow(base, exponent);
        if (isnan(r)) {
            parser_set_err(ps, "定义域错误");
            return 0.0;
        }
        if (isinf(r)) {
            parser_set_err(ps, "数值溢出");
            return 0.0;
        }
        return r;
    }
    return base;
}

/* Unary +/- binds looser than ^ so -2^2 == -(2^2) == -4 and 2^-3 == 0.125 */
static double parse_unary(calc_parser_t *ps) {
    if (ps->has_err) return 0.0;
    if (ps->cur.kind == TOK_PLUS) {
        ps->depth++;
        parser_next(ps);
        double v = parse_unary(ps);
        ps->depth--;
        return v;
    }
    if (ps->cur.kind == TOK_MINUS) {
        ps->depth++;
        parser_next(ps);
        double v = parse_unary(ps);
        ps->depth--;
        return -v;
    }
    return parse_power(ps);
}

static bool can_implicit_mul(const calc_parser_t *ps) {
    if (ps->cur.kind == TOK_LPAREN || ps->cur.kind == TOK_IDENT) {
        return true;
    }
    if (ps->cur.kind == TOK_NUM && ps->prev_kind == TOK_RPAREN) {
        return true;
    }
    return false;
}

static double parse_mul(calc_parser_t *ps) {
    double lhs = parse_unary(ps);
    if (ps->has_err) return 0.0;

    for (;;) {
        if (ps->cur.kind == TOK_MUL) {
            parser_next(ps);
            double rhs = parse_unary(ps);
            if (ps->has_err) return 0.0;
            lhs *= rhs;
        } else if (ps->cur.kind == TOK_DIV) {
            parser_next(ps);
            double rhs = parse_unary(ps);
            if (ps->has_err) return 0.0;
            if (rhs == 0.0) {
                parser_set_err(ps, "除数不能为零");
                return 0.0;
            }
            lhs /= rhs;
        } else if (ps->cur.kind == TOK_MOD) {
            parser_next(ps);
            double rhs = parse_unary(ps);
            if (ps->has_err) return 0.0;
            if (rhs == 0.0) {
                parser_set_err(ps, "除数不能为零");
                return 0.0;
            }
            lhs = fmod(lhs, rhs);
        } else if (can_implicit_mul(ps)) {
            double rhs = parse_power(ps);
            if (ps->has_err) return 0.0;
            lhs *= rhs;
        } else {
            break;
        }
    }
    return lhs;
}

static double parse_add(calc_parser_t *ps) {
    double lhs = parse_mul(ps);
    if (ps->has_err) return 0.0;

    while (ps->cur.kind == TOK_PLUS || ps->cur.kind == TOK_MINUS) {
        calc_tok_kind_t op = ps->cur.kind;
        parser_next(ps);
        double rhs = parse_mul(ps);
        if (ps->has_err) return 0.0;
        if (op == TOK_PLUS) {
            lhs += rhs;
        } else {
            lhs -= rhs;
        }
    }
    return lhs;
}

bool a7_calc_eval_with_ans(const char *expr,
                           bool deg_mode,
                           double last_ans,
                           double *out_val,
                           char *out_fmt,
                           size_t fmt_sz,
                           char *out_err,
                           size_t err_sz) {
    if (out_fmt && fmt_sz > 0) out_fmt[0] = '\0';
    if (out_err && err_sz > 0) out_err[0] = '\0';

    if (!expr) {
        if (out_err && err_sz > 0) snprintf(out_err, err_sz, "请输入算式");
        return false;
    }

    calc_parser_t ps;
    memset(&ps, 0, sizeof(ps));
    ps.src = expr;
    ps.deg_mode = deg_mode;
    ps.last_ans = last_ans;

    parser_next(&ps);
    if (ps.cur.kind == TOK_END) {
        if (out_err && err_sz > 0) snprintf(out_err, err_sz, "请输入算式");
        return false;
    }

    double val = parse_add(&ps);

    if (!ps.has_err && ps.cur.kind != TOK_END) {
        if (ps.cur.kind == TOK_RPAREN) {
            parser_set_err(&ps, "括号不匹配");
        } else {
            parser_set_err(&ps, "语法错误");
        }
    }

    if (!ps.has_err) {
        if (isnan(val)) {
            parser_set_err(&ps, "计算结果无效(NaN)");
        } else if (isinf(val)) {
            parser_set_err(&ps, "数值溢出(Inf)");
        }
    }

    if (ps.has_err) {
        if (out_err && err_sz > 0) {
            snprintf(out_err, err_sz, "%s", ps.err);
        }
        return false;
    }

    if (val == 0.0) val = 0.0; /* Normalize -0.0 -> 0.0 */
    if (out_val) *out_val = val;
    if (out_fmt && fmt_sz > 0) {
        a7_calc_format_number(val, out_fmt, fmt_sz);
    }
    return true;
}

bool a7_calc_eval(const char *expr,
                  bool deg_mode,
                  double *out_val,
                  char *out_fmt,
                  size_t fmt_sz,
                  char *out_err,
                  size_t err_sz) {
    return a7_calc_eval_with_ans(expr, deg_mode, 0.0, out_val, out_fmt, fmt_sz, out_err, err_sz);
}
