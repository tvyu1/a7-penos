/*
 * A7-PenOS AI Math Formula & Streaming Markdown Preprocessor (Pure C11, Zero LVGL)
 *
 * - Thread-safe wrapper around libtexprintf for 2D Unicode block math layout
 * - Streaming incomplete-LaTeX sanitizer (auto-closes braces, trims dangling \)
 * - Compact single-line Unicode math renderer for inline $...$ spans & block fallback
 * - Streaming Markdown preprocessor (auto-closes fences/math/emphasis, normalizes
 *   \[...\] -> $$...$$ and \(...\) -> $...$ outside code spans/blocks)
 *
 * Memory & Portability Discipline:
 * - Zero <ctype.h> calls (uClibc-ng safe), no large stack buffers (< 4 KiB),
 *   strict 64 KiB cap on dynamic output buffers.
 */
#include "a7os/ai_client_core.h"
#include "libtexprintf/texprintf.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MATH_MAX_OUTPUT_BYTES A7_AI_MSG_MAX_BYTES
#define MATH_MAX_RECURSION    24

/* ---------------- Bounded Growable String Buffer ---------------- */

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
    bool   oom;
    size_t max_bytes;
} mbuf_t;

static void mb_init(mbuf_t *b, size_t init_cap, size_t max_bytes) {
    b->len = 0;
    b->max_bytes = max_bytes ? max_bytes : MATH_MAX_OUTPUT_BYTES;
    b->cap = init_cap ? init_cap : 128u;
    if (b->cap > b->max_bytes + 1u) b->cap = b->max_bytes + 1u;
    b->data = (char *)malloc(b->cap);
    b->oom = (b->data == NULL);
    if (b->data) b->data[0] = '\0';
}

static bool mb_reserve(mbuf_t *b, size_t extra) {
    if (b->oom) return false;
    if (b->len + extra > b->max_bytes) return false;
    if (b->len + extra + 1u <= b->cap) return true;
    size_t ncap = b->cap ? b->cap : 128u;
    while (ncap < b->len + extra + 1u) {
        if (ncap > b->max_bytes / 2u) {
            ncap = b->max_bytes + 1u;
            break;
        }
        ncap *= 2u;
    }
    char *nb = (char *)realloc(b->data, ncap);
    if (!nb) {
        b->oom = true;
        return false;
    }
    b->data = nb;
    b->cap = ncap;
    return true;
}

static void mb_append_mem(mbuf_t *b, const char *s, size_t n) {
    if (!s || n == 0) return;
    if (b->len >= b->max_bytes) return;
    if (n > b->max_bytes - b->len) n = b->max_bytes - b->len;
    if (!mb_reserve(b, n)) return;
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static void mb_append_str(mbuf_t *b, const char *s) {
    if (!s) return;
    mb_append_mem(b, s, strlen(s));
}

static void mb_append_char(mbuf_t *b, char c) {
    mb_append_mem(b, &c, 1u);
}

static void mb_free(mbuf_t *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

/* ---------------- Pure-C ASCII Helpers (NO <ctype.h>) ---------------- */

static inline bool is_ascii_alpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static inline bool is_ascii_digit(char c) {
    return c >= '0' && c <= '9';
}

static inline bool is_ascii_ws(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static char *dup_empty(void) {
    char *s = (char *)malloc(1u);
    if (s) s[0] = '\0';
    return s;
}

/* ---------------- Streaming Incomplete LaTeX Sanitizer ---------------- */

static char *sanitize_streaming_latex(const char *raw) {
    if (!raw) return dup_empty();

    size_t len = strlen(raw);
    if (len > 16384u) len = 16384u;

    /* Trim leading/trailing whitespace */
    const char *s = raw;
    while (len > 0 && is_ascii_ws(*s)) { s++; len--; }
    while (len > 0 && is_ascii_ws(s[len - 1u])) { len--; }

    /* Strip optional outer delimiters ($$...$$, \[...\], $...$, \(...\)) */
    if (len >= 4u && s[0] == '$' && s[1] == '$' && s[len - 2u] == '$' && s[len - 1u] == '$') {
        s += 2; len -= 4u;
    } else if (len >= 4u && s[0] == '\\' && s[1] == '[' && s[len - 2u] == '\\' && s[len - 1u] == ']') {
        s += 2; len -= 4u;
    } else if (len >= 4u && s[0] == '\\' && s[1] == '(' && s[len - 2u] == '\\' && s[len - 1u] == ')') {
        s += 2; len -= 4u;
    } else if (len >= 2u && s[0] == '$' && s[len - 1u] == '$') {
        s += 1; len -= 2u;
    }

    while (len > 0 && is_ascii_ws(*s)) { s++; len--; }
    while (len > 0 && is_ascii_ws(s[len - 1u])) { len--; }

    /* Strip trailing dangling single backslash (preserve "\\" line break) */
    while (len > 0 && s[len - 1u] == '\\') {
        size_t bs = 0;
        while (bs < len && s[len - 1u - bs] == '\\') bs++;
        if ((bs & 1u) == 1u) {
            len--;
        } else {
            break;
        }
    }

    /* Strip trailing dangling \left or \right with no delimiter yet */
    if (len >= 5u && memcmp(s + len - 5u, "\\left", 5u) == 0) {
        len -= 5u;
    } else if (len >= 6u && memcmp(s + len - 6u, "\\right", 6u) == 0) {
        len -= 6u;
    }
    while (len > 0 && is_ascii_ws(s[len - 1u])) len--;

    /* Copy and count ONLY unclosed curly braces '{' (NEVER auto-close '[' because
     * mathematical half-open intervals like [0, +\infty) and (2, 4] legitimately have
     * unmatched square brackets!). */
    mbuf_t out;
    mb_init(&out, len + 32u, 24576u);
    int brace_depth = 0;
    for (size_t i = 0; i < len; i++) {
        char c = s[i];
        if (c == '\\' && i + 1u < len) {
            mb_append_char(&out, c);
            mb_append_char(&out, s[++i]);
            continue;
        }
        if (c == '{') {
            brace_depth++;
            mb_append_char(&out, c);
        } else if (c == '}') {
            if (brace_depth > 0) {
                brace_depth--;
                mb_append_char(&out, c);
            }
            /* Drop stray unmatched closing brace */
        } else {
            mb_append_char(&out, c);
        }
    }

    /* If trailing token is an incomplete ^ or _ with nothing after, trim it */
    while (out.len > 0 && (out.data[out.len - 1u] == '^' || out.data[out.len - 1u] == '_')) {
        out.data[--out.len] = '\0';
    }

    /* Auto-close unclosed braces */
    while (brace_depth > 0 && brace_depth <= 32) {
        mb_append_char(&out, '}');
        brace_depth--;
    }

    if (out.oom || !out.data) {
        mb_free(&out);
        return dup_empty();
    }
    return out.data;
}

/* ---------------- Compact Unicode Math Renderer (Inline & Block Fallback) ---------------- */

typedef struct {
    const char *cmd;
    const char *uni;
} math_sym_t;

static const math_sym_t g_math_syms[] = {
    /* Greek lowercase */
    {"alpha",      "α"}, {"beta",       "β"}, {"gamma",      "γ"}, {"delta",      "δ"},
    {"epsilon",    "ε"}, {"varepsilon", "ε"}, {"zeta",       "ζ"}, {"eta",        "η"},
    {"theta",      "θ"}, {"vartheta",   "ϑ"}, {"iota",       "ι"}, {"kappa",      "κ"},
    {"lambda",     "λ"}, {"mu",         "μ"}, {"nu",         "ν"}, {"xi",         "ξ"},
    {"omicron",    "ο"}, {"pi",         "π"}, {"varpi",      "ϖ"}, {"rho",        "ρ"},
    {"varrho",     "ϱ"}, {"sigma",      "σ"}, {"varsigma",   "ς"}, {"tau",        "τ"},
    {"upsilon",    "υ"}, {"phi",        "φ"}, {"varphi",     "φ"}, {"chi",        "χ"},
    {"psi",        "ψ"}, {"omega",      "ω"},
    /* Greek uppercase */
    {"Gamma",      "Γ"}, {"Delta",      "Δ"}, {"Theta",      "Θ"}, {"Lambda",     "Λ"},
    {"Xi",         "Ξ"}, {"Pi",         "Π"}, {"Sigma",      "Σ"}, {"Upsilon",    "Υ"},
    {"Phi",        "Φ"}, {"Psi",        "Ψ"}, {"Omega",      "Ω"},
    /* Binary & arithmetic operators */
    {"pm",         "±"}, {"mp",         "∓"}, {"times",      "×"}, {"div",        "÷"},
    {"cdot",       "·"}, {"cdots",      "⋯"}, {"ldots",      "…"}, {"dots",       "…"},
    {"vdots",      "⋮"}, {"ddots",      "⋱"}, {"ast",        "∗"}, {"star",       "⋆"},
    {"circ",       "∘"}, {"bullet",     "•"}, {"oplus",      "⊕"}, {"otimes",     "⊗"},
    {"ominus",     "⊖"}, {"odot",       "⊙"}, {"setminus",   "∖"}, {"dagger",     "†"},
    /* Relations */
    {"le",         "≤"}, {"leq",        "≤"}, {"leqslant",   "≤"},
    {"ge",         "≥"}, {"geq",        "≥"}, {"geqslant",   "≥"},
    {"ne",         "≠"}, {"neq",        "≠"}, {"approx",     "≈"},
    {"equiv",      "≡"}, {"sim",        "∼"}, {"simeq",      "≃"},
    {"cong",       "≅"}, {"propto",     "∝"}, {"ll",         "≪"}, {"gg",         "≫"},
    {"asymp",      "≍"}, {"doteq",      "≐"}, {"perp",       "⊥"}, {"parallel",   "∥"},
    {"mid",        "∣"}, {"nmid",       "∤"},
    /* Sets & Logic */
    {"in",         "∈"}, {"notin",      "∉"}, {"ni",         "∋"},
    {"subset",     "⊂"}, {"subseteq",   "⊆"}, {"supset",     "⊃"}, {"supseteq",   "⊇"},
    {"nsubseteq",  "⊈"}, {"cup",        "∪"}, {"cap",        "∩"},
    {"bigcup",     "⋃"}, {"bigcap",     "⋂"}, {"emptyset",   "∅"}, {"varnothing", "∅"},
    {"forall",     "∀"}, {"exists",     "∃"}, {"nexists",    "∄"},
    {"neg",        "¬"}, {"lnot",       "¬"}, {"land",       "∧"}, {"wedge",      "∧"},
    {"lor",        "∨"}, {"vee",        "∨"}, {"therefore",  "∴"}, {"because",    "∵"},
    {"top",        "⊤"}, {"bot",        "⊥"}, {"vdash",      "⊢"}, {"models",     "⊨"},
    /* Calculus & Big Operators */
    {"infty",      "∞"}, {"partial",    "∂"}, {"nabla",      "∇"},
    {"sum",        "∑"}, {"prod",       "∏"}, {"coprod",     "∐"},
    {"int",        "∫"}, {"iint",       "∬"}, {"iiint",      "∭"}, {"oint",       "∮"},
    {"prime",      "′"}, {"hbar",       "ℏ"}, {"ell",        "ℓ"},
    {"Re",         "ℜ"}, {"Im",         "ℑ"}, {"aleph",      "ℵ"},
    /* Arrows */
    {"to",             "→"}, {"rightarrow",     "→"}, {"longrightarrow", "⟶"},
    {"leftarrow",      "←"}, {"longleftarrow",  "⟵"}, {"leftrightarrow", "↔"},
    {"Rightarrow",     "⇒"}, {"implies",        "⇒"}, {"Leftarrow",      "⇐"},
    {"Leftrightarrow", "⇔"}, {"iff",            "⇔"}, {"mapsto",         "↦"},
    {"nRightarrow",    "⇏"}, {"nLeftarrow",     "⇍"}, {"nLeftrightarrow","⇎"},
    {"uparrow",        "↑"}, {"downarrow",      "↓"}, {"updownarrow",    "↕"},
    /* Geometry & Misc */
    {"angle",      "∠"}, {"measuredangle", "∡"}, {"triangle", "△"},
    {"square",     "□"}, {"degree",     "°"},
    {"lfloor",     "⌊"}, {"rfloor",     "⌋"}, {"lceil",      "⌈"}, {"rceil",      "⌉"},
    {"langle",     "⟨"}, {"rangle",     "⟩"},
    /* Number sets */
    {"mathbbR",    "ℝ"}, {"mathbbN",    "ℕ"}, {"mathbbZ",    "ℤ"},
    {"mathbbQ",    "ℚ"}, {"mathbbC",    "ℂ"},
    /* Standard named math functions */
    {"sin",  "sin"}, {"cos",  "cos"}, {"tan",  "tan"}, {"cot",  "cot"},
    {"sec",  "sec"}, {"csc",  "csc"}, {"arcsin", "arcsin"}, {"arccos", "arccos"},
    {"arctan", "arctan"}, {"sinh", "sinh"}, {"cosh", "cosh"}, {"tanh", "tanh"},
    {"log",  "log"}, {"ln",   "ln"},  {"lg",   "lg"},  {"exp",  "exp"},
    {"lim",  "lim"}, {"max",  "max"}, {"min",  "min"}, {"sup",  "sup"},
    {"inf",  "inf"}, {"det",  "det"}, {"dim",  "dim"}, {"ker",  "ker"},
    {"gcd",  "gcd"}, {"lcm",  "lcm"}, {"arg",  "arg"}, {"deg",  "deg"},
    {"mod",  " mod "}, {"bmod", " mod "},
    /* Spacing commands */
    {"quad", "  "}, {"qquad", "   "}, {"enspace", " "}, {"thinspace", " "},
    {"hline", ""}, {"displaystyle", ""}, {"textstyle", ""}, {"scriptstyle", ""},
    {"limits", ""}, {"nolimits", ""},
    {NULL, NULL}
};

static const char *lookup_math_sym(const char *cmd, size_t cmd_len) {
    for (size_t i = 0; g_math_syms[i].cmd != NULL; i++) {
        if (strlen(g_math_syms[i].cmd) == cmd_len &&
            memcmp(g_math_syms[i].cmd, cmd, cmd_len) == 0) {
            return g_math_syms[i].uni;
        }
    }
    return NULL;
}

static const char *map_sup_char(char c) {
    switch (c) {
    case '0': return "⁰"; case '1': return "¹"; case '2': return "²"; case '3': return "³";
    case '4': return "⁴"; case '5': return "⁵"; case '6': return "⁶"; case '7': return "⁷";
    case '8': return "⁸"; case '9': return "⁹"; case '+': return "⁺"; case '-': return "⁻";
    case '=': return "⁼"; case '(': return "⁽"; case ')': return "⁾"; case 'n': return "ⁿ";
    case 'i': return "ⁱ"; case 'a': return "ᵃ"; case 'b': return "ᵇ"; case 'c': return "ᶜ";
    case 'd': return "ᵈ"; case 'e': return "ᵉ"; case 'f': return "ᶠ"; case 'g': return "ᵍ";
    case 'h': return "ʰ"; case 'j': return "ʲ"; case 'k': return "ᵏ"; case 'l': return "ˡ";
    case 'm': return "ᵐ"; case 'o': return "ᵒ"; case 'p': return "ᵖ"; case 'r': return "ʳ";
    case 's': return "ˢ"; case 't': return "ᵗ"; case 'u': return "ᵘ"; case 'v': return "ᵛ";
    case 'w': return "ʷ"; case 'x': return "ˣ"; case 'y': return "ʸ"; case 'z': return "ᶻ";
    case '*': return "∗"; case '\'': return "′";
    default: return NULL;
    }
}

static const char *map_sub_char(char c) {
    switch (c) {
    case '0': return "₀"; case '1': return "₁"; case '2': return "₂"; case '3': return "₃";
    case '4': return "₄"; case '5': return "₅"; case '6': return "₆"; case '7': return "₇";
    case '8': return "₈"; case '9': return "₉"; case '+': return "₊"; case '-': return "₋";
    case '=': return "₌"; case '(': return "₍"; case ')': return "₎";
    case 'a': return "ₐ"; case 'e': return "ₑ"; case 'h': return "ₕ"; case 'i': return "ᵢ";
    case 'j': return "ⱼ"; case 'k': return "ₖ"; case 'l': return "ₗ"; case 'm': return "ₘ";
    case 'n': return "ₙ"; case 'o': return "ₒ"; case 'p': return "ₚ"; case 'r': return "ᵣ";
    case 's': return "ₛ"; case 't': return "ₜ"; case 'u': return "ᵤ"; case 'v': return "ᵥ";
    case 'x': return "ₓ";
    default: return NULL;
    }
}

static bool try_map_script(const char *txt, bool is_sup, mbuf_t *out) {
    if (!txt || txt[0] == '\0') return false;
    mbuf_t tmp;
    mb_init(&tmp, strlen(txt) * 3u + 8u, 1024u);
    for (const char *p = txt; *p; p++) {
        if (*p == ' ') continue;
        /* Handle UTF-8 minus sign U+2212 (E2 88 92) */
        if ((unsigned char)p[0] == 0xE2 && (unsigned char)p[1] == 0x88 && (unsigned char)p[2] == 0x92) {
            mb_append_str(&tmp, is_sup ? "⁻" : "₋");
            p += 2;
            continue;
        }
        /* Handle UTF-8 prime U+2032 (E2 80 B2) */
        if (is_sup && (unsigned char)p[0] == 0xE2 && (unsigned char)p[1] == 0x80 && (unsigned char)p[2] == 0xB2) {
            mb_append_str(&tmp, "′");
            p += 2;
            continue;
        }
        const char *m = is_sup ? map_sup_char(*p) : map_sub_char(*p);
        if (!m) {
            mb_free(&tmp);
            return false;
        }
        mb_append_str(&tmp, m);
    }
    if (tmp.len == 0 || tmp.oom) {
        mb_free(&tmp);
        return false;
    }
    mb_append_mem(out, tmp.data, tmp.len);
    mb_free(&tmp);
    return true;
}

static bool is_script_utf8(const unsigned char *p, size_t *clen) {
    /* Superscript ¹²³ (C2 B2/B3/B9), ⁰⁴..⁹⁺⁻⁼⁽⁾ⁿⁱ (E2 81 ..), ᵃ..ᶻ (E1 B5/B6, CB ..)
     * Subscript ₀..₉₊₋₌₍₎ₐ..ₓ (E2 82 ..), ᵢᵣᵤᵥ (E1 B5 ..) */
    if (p[0] == 0xC2u && (p[1] == 0xB2u || p[1] == 0xB3u || p[1] == 0xB9u)) {
        *clen = 2u; return true;
    }
    if (p[0] == 0xE2u && (p[1] == 0x81u || p[1] == 0x82u) && p[2]) {
        *clen = 3u; return true;
    }
    if (p[0] == 0xE1u && (p[1] == 0xB5u || p[1] == 0xB6u || p[1] == 0xB4u) && p[2]) {
        *clen = 3u; return true;
    }
    if (p[0] == 0xCBu && p[1] >= 0x80u) {
        *clen = 2u; return true;
    }
    return false;
}

/* Simple fraction atom that does NOT need parentheses when written inline as a/b:
 * - Pure unsigned/signed number: 3, 10, 3.14, -5
 * - Single letter/Greek symbol + optional super/subscripts: x, θ, π, x², 2⁶⁰, 10¹⁷, a₁
 * Products like 2a, 3m, or compound expressions like a+b MUST be parenthesized -> (2a), (a+b). */
static bool is_simple_atom(const char *s) {
    if (!s || s[0] == '\0') return true;
    const unsigned char *p = (const unsigned char *)s;

    /* Check pure number (digits & optional decimal point) */
    bool all_num = true;
    size_t digits = 0;
    for (const unsigned char *q = p; *q; q++) {
        if (*q >= '0' && *q <= '9') { digits++; continue; }
        if (*q == '.' && digits > 0) continue;
        all_num = false;
        break;
    }
    if (all_num && digits > 0) return true;

    /* Check single base (number OR single ASCII/Greek char) followed ONLY by script chars */
    const unsigned char *q = p;
    if (*q >= '0' && *q <= '9') {
        while (*q >= '0' && *q <= '9') q++;
    } else if ((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z')) {
        q++;
    } else if ((*q & 0xE0u) == 0xC0u && q[1]) {
        /* 2-byte Greek letter like π, θ, α */
        q += 2;
    } else {
        return false;
    }
    if (*q == '\0') return true;

    while (*q) {
        size_t sl = 0;
        if (is_script_utf8(q, &sl)) {
            q += sl;
        } else {
            return false;
        }
    }
    return true;
}

/* Extract next TeX group `{...}` or single token (command or char). */
static void skip_spaces(const char *s, size_t len, size_t *pos) {
    while (*pos < len && is_ascii_ws(s[*pos])) (*pos)++;
}

static bool extract_tex_arg(const char *s, size_t len, size_t *pos,
                            const char **arg_start, size_t *arg_len) {
    skip_spaces(s, len, pos);
    if (*pos >= len) {
        *arg_start = "";
        *arg_len = 0;
        return false;
    }
    if (s[*pos] == '{') {
        (*pos)++;
        size_t start = *pos;
        int depth = 1;
        while (*pos < len && depth > 0) {
            if (s[*pos] == '\\' && *pos + 1u < len) {
                *pos += 2u;
                continue;
            }
            if (s[*pos] == '{') depth++;
            else if (s[*pos] == '}') depth--;
            if (depth > 0) (*pos)++;
        }
        *arg_start = s + start;
        *arg_len = *pos - start;
        if (*pos < len && s[*pos] == '}') (*pos)++;
        return true;
    }
    if (s[*pos] == '\\') {
        size_t start = *pos;
        (*pos)++;
        if (*pos < len && is_ascii_alpha(s[*pos])) {
            while (*pos < len && is_ascii_alpha(s[*pos])) (*pos)++;
        } else if (*pos < len) {
            (*pos)++;
        }
        *arg_start = s + start;
        *arg_len = *pos - start;
        return true;
    }
    /* Single UTF-8 character */
    size_t start = *pos;
    unsigned char b0 = (unsigned char)s[*pos];
    size_t clen = 1u;
    if ((b0 & 0xE0u) == 0xC0u) clen = 2u;
    else if ((b0 & 0xF0u) == 0xE0u) clen = 3u;
    else if ((b0 & 0xF8u) == 0xF0u) clen = 4u;
    if (*pos + clen > len) clen = len - *pos;
    *pos += clen;
    *arg_start = s + start;
    *arg_len = clen;
    return true;
}

static bool extract_opt_bracket(const char *s, size_t len, size_t *pos,
                                const char **arg_start, size_t *arg_len) {
    size_t save = *pos;
    skip_spaces(s, len, pos);
    if (*pos >= len || s[*pos] != '[') {
        *pos = save;
        return false;
    }
    (*pos)++;
    size_t start = *pos;
    int depth = 1;
    while (*pos < len && depth > 0) {
        if (s[*pos] == '\\' && *pos + 1u < len) { *pos += 2u; continue; }
        if (s[*pos] == '[') depth++;
        else if (s[*pos] == ']') depth--;
        if (depth > 0) (*pos)++;
    }
    *arg_start = s + start;
    *arg_len = *pos - start;
    if (*pos < len && s[*pos] == ']') (*pos)++;
    return true;
}

static void render_tex_unicode_rec(const char *s, size_t len, bool single_line,
                                   int depth, mbuf_t *out) {
    if (!s || len == 0 || depth > MATH_MAX_RECURSION) return;

    size_t pos = 0;
    while (pos < len) {
        char c = s[pos];

        if (is_ascii_ws(c)) {
            if (out->len > 0 && out->data[out->len - 1u] != ' ' && out->data[out->len - 1u] != '\n') {
                mb_append_char(out, ' ');
            }
            pos++;
            continue;
        }

        if (c == '{') {
            const char *inner = NULL;
            size_t ilen = 0;
            if (extract_tex_arg(s, len, &pos, &inner, &ilen)) {
                render_tex_unicode_rec(inner, ilen, single_line, depth + 1, out);
            }
            continue;
        }
        if (c == '}') {
            pos++;
            continue;
        }
        if (c == '~') {
            mb_append_char(out, ' ');
            pos++;
            continue;
        }
        if (c == '&') {
            mb_append_str(out, single_line ? " " : "  ");
            pos++;
            continue;
        }

        if (c == '^' || c == '_') {
            bool is_sup = (c == '^');
            pos++;
            const char *arg = NULL;
            size_t alen = 0;
            if (extract_tex_arg(s, len, &pos, &arg, &alen) && alen > 0) {
                /* Special-case ^\circ / ^{\circ} -> degree symbol ° */
                if (is_sup && ((alen == 5u && memcmp(arg, "\\circ", 5u) == 0) ||
                               (alen == 7u && memcmp(arg, " \\circ ", 7u) == 0))) {
                    mb_append_str(out, "°");
                    continue;
                }
                mbuf_t sub;
                mb_init(&sub, alen * 2u + 16u, 2048u);
                render_tex_unicode_rec(arg, alen, true, depth + 1, &sub);
                /* Trim trailing space inside script */
                while (sub.len > 0 && sub.data[sub.len - 1u] == ' ') sub.data[--sub.len] = '\0';
                if (!try_map_script(sub.data, is_sup, out)) {
                    mb_append_char(out, is_sup ? '^' : '_');
                    if (is_simple_atom(sub.data)) {
                        mb_append_str(out, sub.data);
                    } else {
                        mb_append_char(out, '(');
                        mb_append_str(out, sub.data);
                        mb_append_char(out, ')');
                    }
                }
                mb_free(&sub);
            }
            continue;
        }

        if (c == '\\') {
            pos++;
            if (pos >= len) break;

            /* Escaped punctuation / line break */
            if (!is_ascii_alpha(s[pos])) {
                char e = s[pos++];
                if (e == '\\') {
                    mb_append_str(out, single_line ? "; " : "\n");
                } else if (e == ',' || e == ';' || e == ':' || e == ' ') {
                    mb_append_char(out, ' ');
                } else if (e == '!') {
                    /* Negative thin space: ignore */
                } else if (e == '|') {
                    mb_append_str(out, "‖");
                } else if (e == '{' || e == '}' || e == '%' || e == '_' ||
                           e == '&' || e == '#' || e == '$') {
                    mb_append_char(out, e);
                } else {
                    mb_append_char(out, e);
                }
                continue;
            }

            size_t cmd_start = pos;
            while (pos < len && is_ascii_alpha(s[pos])) pos++;
            size_t cmd_len = pos - cmd_start;
            const char *cmd = s + cmd_start;

            /* \not combinator: \not\Rightarrow -> ⇏, \not\in -> ∉, \not= -> ≠, etc. */
            if (cmd_len == 3u && memcmp(cmd, "not", 3u) == 0) {
                skip_spaces(s, len, &pos);
                if (pos < len) {
                    if (s[pos] == '=') { mb_append_str(out, "≠"); pos++; continue; }
                    if (s[pos] == '<') { mb_append_str(out, "≮"); pos++; continue; }
                    if (s[pos] == '>') { mb_append_str(out, "≯"); pos++; continue; }
                    if (s[pos] == '\\') {
                        size_t save = pos;
                        pos++;
                        size_t ns = pos;
                        while (pos < len && is_ascii_alpha(s[pos])) pos++;
                        size_t nl = pos - ns;
                        const char *nc = s + ns;
                        if ((nl == 10u && memcmp(nc, "Rightarrow", 10u) == 0) ||
                            (nl == 7u && memcmp(nc, "implies", 7u) == 0)) {
                            mb_append_str(out, "⇏"); continue;
                        } else if (nl == 9u && memcmp(nc, "Leftarrow", 9u) == 0) {
                            mb_append_str(out, "⇍"); continue;
                        } else if ((nl == 14u && memcmp(nc, "Leftrightarrow", 14u) == 0) ||
                                   (nl == 3u && memcmp(nc, "iff", 3u) == 0)) {
                            mb_append_str(out, "⇎"); continue;
                        } else if (nl == 2u && memcmp(nc, "in", 2u) == 0) {
                            mb_append_str(out, "∉"); continue;
                        } else if (nl == 5u && memcmp(nc, "equiv", 5u) == 0) {
                            mb_append_str(out, "≢"); continue;
                        } else if (nl == 6u && memcmp(nc, "subset", 6u) == 0) {
                            mb_append_str(out, "⊄"); continue;
                        } else if (nl == 8u && memcmp(nc, "subseteq", 8u) == 0) {
                            mb_append_str(out, "⊈"); continue;
                        } else if (nl == 6u && memcmp(nc, "approx", 6u) == 0) {
                            mb_append_str(out, "≉"); continue;
                        } else if (nl == 3u && memcmp(nc, "sim", 3u) == 0) {
                            mb_append_str(out, "≁"); continue;
                        } else if ((nl == 2u && memcmp(nc, "le", 2u) == 0) ||
                                   (nl == 3u && memcmp(nc, "leq", 3u) == 0)) {
                            mb_append_str(out, "≰"); continue;
                        } else if ((nl == 2u && memcmp(nc, "ge", 2u) == 0) ||
                                   (nl == 3u && memcmp(nc, "geq", 3u) == 0)) {
                            mb_append_str(out, "≱"); continue;
                        } else if (nl == 8u && memcmp(nc, "parallel", 8u) == 0) {
                            mb_append_str(out, "∦"); continue;
                        } else if (nl == 3u && memcmp(nc, "mid", 3u) == 0) {
                            mb_append_str(out, "∤"); continue;
                        }
                        pos = save;
                    }
                }
                mb_append_str(out, "¬");
                continue;
            }

            /* \frac / \dfrac / \tfrac / \cfrac */
            if ((cmd_len == 4u && memcmp(cmd, "frac", 4u) == 0) ||
                (cmd_len == 5u && (memcmp(cmd, "dfrac", 5u) == 0 ||
                                   memcmp(cmd, "tfrac", 5u) == 0 ||
                                   memcmp(cmd, "cfrac", 5u) == 0))) {
                const char *num = NULL, *den = NULL;
                size_t nlen = 0, dlen = 0;
                (void)extract_tex_arg(s, len, &pos, &num, &nlen);
                (void)extract_tex_arg(s, len, &pos, &den, &dlen);
                mbuf_t nb, db;
                mb_init(&nb, nlen * 2u + 16u, 4096u);
                mb_init(&db, dlen * 2u + 16u, 4096u);
                render_tex_unicode_rec(num, nlen, true, depth + 1, &nb);
                render_tex_unicode_rec(den, dlen, true, depth + 1, &db);
                while (nb.len > 0 && nb.data[nb.len - 1u] == ' ') nb.data[--nb.len] = '\0';
                while (db.len > 0 && db.data[db.len - 1u] == ' ') db.data[--db.len] = '\0';
                bool n_simple = is_simple_atom(nb.data);
                bool d_simple = is_simple_atom(db.data);
                if (!n_simple) mb_append_char(out, '(');
                mb_append_str(out, nb.data ? nb.data : "");
                if (!n_simple) mb_append_char(out, ')');
                mb_append_str(out, single_line ? "/" : " / ");
                if (!d_simple) mb_append_char(out, '(');
                mb_append_str(out, db.data ? db.data : "");
                if (!d_simple) mb_append_char(out, ')');
                mb_free(&nb);
                mb_free(&db);
                continue;
            }

            /* \sqrt[n]{x} or \sqrt{x} */
            if (cmd_len == 4u && memcmp(cmd, "sqrt", 4u) == 0) {
                const char *opt = NULL, *arg = NULL;
                size_t olen = 0, alen = 0;
                if (extract_opt_bracket(s, len, &pos, &opt, &olen) && olen > 0) {
                    mbuf_t ob;
                    mb_init(&ob, olen * 2u + 8u, 256u);
                    render_tex_unicode_rec(opt, olen, true, depth + 1, &ob);
                    while (ob.len > 0 && ob.data[ob.len - 1u] == ' ') ob.data[--ob.len] = '\0';
                    if (!try_map_script(ob.data, true, out)) {
                        mb_append_str(out, ob.data);
                    }
                    mb_free(&ob);
                }
                (void)extract_tex_arg(s, len, &pos, &arg, &alen);
                mbuf_t ab;
                mb_init(&ab, alen * 2u + 16u, 4096u);
                render_tex_unicode_rec(arg, alen, true, depth + 1, &ab);
                while (ab.len > 0 && ab.data[ab.len - 1u] == ' ') ab.data[--ab.len] = '\0';
                mb_append_str(out, "√");
                if (ab.len > 0 && is_simple_atom(ab.data) && strlen(ab.data) <= 2u) {
                    mb_append_str(out, ab.data);
                } else {
                    mb_append_char(out, '(');
                    mb_append_str(out, ab.data ? ab.data : "");
                    mb_append_char(out, ')');
                }
                mb_free(&ab);
                continue;
            }

            /* \binom{n}{k} */
            if (cmd_len == 5u && memcmp(cmd, "binom", 5u) == 0) {
                const char *a1 = NULL, *a2 = NULL;
                size_t l1 = 0, l2 = 0;
                (void)extract_tex_arg(s, len, &pos, &a1, &l1);
                (void)extract_tex_arg(s, len, &pos, &a2, &l2);
                mb_append_str(out, "C(");
                render_tex_unicode_rec(a1, l1, true, depth + 1, out);
                mb_append_str(out, ", ");
                render_tex_unicode_rec(a2, l2, true, depth + 1, out);
                mb_append_char(out, ')');
                continue;
            }

            /* \mathbb{R/N/Z/Q/C} */
            if (cmd_len == 6u && memcmp(cmd, "mathbb", 6u) == 0) {
                const char *arg = NULL;
                size_t alen = 0;
                if (extract_tex_arg(s, len, &pos, &arg, &alen)) {
                    if (alen == 1u) {
                        switch (arg[0]) {
                        case 'R': mb_append_str(out, "ℝ"); continue;
                        case 'N': mb_append_str(out, "ℕ"); continue;
                        case 'Z': mb_append_str(out, "ℤ"); continue;
                        case 'Q': mb_append_str(out, "ℚ"); continue;
                        case 'C': mb_append_str(out, "ℂ"); continue;
                        case 'P': mb_append_str(out, "ℙ"); continue;
                        case 'E': mb_append_str(out, "𝔼"); continue;
                        default: break;
                        }
                    }
                    render_tex_unicode_rec(arg, alen, single_line, depth + 1, out);
                }
                continue;
            }

            /* Wrapper commands: unwrap single argument */
            if ((cmd_len == 4u && (memcmp(cmd, "text", 4u) == 0 ||
                                   memcmp(cmd, "mbox", 4u) == 0 ||
                                   memcmp(cmd, "hbox", 4u) == 0)) ||
                (cmd_len == 5u && memcmp(cmd, "boxed", 5u) == 0) ||
                (cmd_len == 6u && (memcmp(cmd, "mathrm", 6u) == 0 ||
                                   memcmp(cmd, "mathbf", 6u) == 0 ||
                                   memcmp(cmd, "mathit", 6u) == 0 ||
                                   memcmp(cmd, "mathsf", 6u) == 0 ||
                                   memcmp(cmd, "mathtt", 6u) == 0 ||
                                   memcmp(cmd, "textrm", 6u) == 0 ||
                                   memcmp(cmd, "textbf", 6u) == 0)) ||
                (cmd_len == 7u && (memcmp(cmd, "mathcal", 7u) == 0 ||
                                   memcmp(cmd, "mathscr", 7u) == 0 ||
                                   memcmp(cmd, "mathfrak", 7u) == 0)) ||
                (cmd_len == 12u && memcmp(cmd, "operatorname", 12u) == 0)) {
                const char *arg = NULL;
                size_t alen = 0;
                if (extract_tex_arg(s, len, &pos, &arg, &alen)) {
                    if (cmd_len == 5u && memcmp(cmd, "boxed", 5u) == 0) {
                        mb_append_char(out, '[');
                        render_tex_unicode_rec(arg, alen, single_line, depth + 1, out);
                        mb_append_char(out, ']');
                    } else {
                        render_tex_unicode_rec(arg, alen, single_line, depth + 1, out);
                    }
                }
                continue;
            }

            /* Accent commands (avoid combining diacritics that misalign in bitmap fonts) */
            if ((cmd_len == 3u && (memcmp(cmd, "vec", 3u) == 0 ||
                                   memcmp(cmd, "hat", 3u) == 0 ||
                                   memcmp(cmd, "bar", 3u) == 0 ||
                                   memcmp(cmd, "dot", 3u) == 0)) ||
                (cmd_len == 5u && memcmp(cmd, "tilde", 5u) == 0) ||
                (cmd_len == 7u && (memcmp(cmd, "widehat", 7u) == 0 ||
                                   memcmp(cmd, "widetilde", 9u) == 0)) ||
                (cmd_len == 8u && (memcmp(cmd, "overline", 8u) == 0 ||
                                   memcmp(cmd, "underline", 8u) == 0)) ||
                (cmd_len == 9u && memcmp(cmd, "widetilde", 9u) == 0) ||
                (cmd_len == 14u && memcmp(cmd, "overrightarrow", 14u) == 0)) {
                const char *arg = NULL;
                size_t alen = 0;
                if (extract_tex_arg(s, len, &pos, &arg, &alen)) {
                    if ((cmd_len == 3u && memcmp(cmd, "vec", 3u) == 0) ||
                        (cmd_len == 14u && memcmp(cmd, "overrightarrow", 14u) == 0)) {
                        mb_append_str(out, "→");
                    }
                    render_tex_unicode_rec(arg, alen, single_line, depth + 1, out);
                    if (cmd_len == 3u && memcmp(cmd, "dot", 3u) == 0) {
                        mb_append_str(out, "′");
                    }
                }
                continue;
            }

            /* Delimiter sizing modifiers: \left, \right, \big, \Big, \bigg, \Bigg */
            if ((cmd_len == 4u && memcmp(cmd, "left", 4u) == 0) ||
                (cmd_len == 5u && memcmp(cmd, "right", 5u) == 0) ||
                (cmd_len == 3u && (memcmp(cmd, "big", 3u) == 0 || memcmp(cmd, "Big", 3u) == 0)) ||
                (cmd_len == 4u && (memcmp(cmd, "bigg", 4u) == 0 || memcmp(cmd, "Bigg", 4u) == 0)) ||
                (cmd_len == 4u && (memcmp(cmd, "bigl", 4u) == 0 || memcmp(cmd, "bigr", 4u) == 0))) {
                skip_spaces(s, len, &pos);
                if (pos < len && s[pos] == '.') pos++; /* invisible delimiter */
                continue;
            }

            /* \begin{env} / \end{env} */
            if ((cmd_len == 5u && memcmp(cmd, "begin", 5u) == 0) ||
                (cmd_len == 3u && memcmp(cmd, "end", 3u) == 0)) {
                const char *env = NULL;
                size_t elen = 0;
                (void)extract_tex_arg(s, len, &pos, &env, &elen);
                if (env && elen > 0) {
                    bool is_begin = (cmd_len == 5u);
                    if (elen == 7u && memcmp(env, "pmatrix", 7u) == 0) {
                        mb_append_char(out, is_begin ? '(' : ')');
                    } else if (elen == 7u && memcmp(env, "bmatrix", 7u) == 0) {
                        mb_append_char(out, is_begin ? '[' : ']');
                    } else if (elen == 7u && memcmp(env, "vmatrix", 7u) == 0) {
                        mb_append_char(out, '|');
                    } else if (elen == 5u && memcmp(env, "cases", 5u) == 0 && is_begin) {
                        mb_append_str(out, "{ ");
                    }
                }
                continue;
            }

            /* \pmod{m} */
            if (cmd_len == 4u && memcmp(cmd, "pmod", 4u) == 0) {
                const char *arg = NULL;
                size_t alen = 0;
                mb_append_str(out, " (mod ");
                if (extract_tex_arg(s, len, &pos, &arg, &alen)) {
                    render_tex_unicode_rec(arg, alen, true, depth + 1, out);
                }
                mb_append_char(out, ')');
                continue;
            }

            /* Symbol lookup table */
            const char *uni = lookup_math_sym(cmd, cmd_len);
            if (uni) {
                mb_append_str(out, uni);
                /* Consume delimiter spaces after non-word math symbols (e.g. \times 10 -> ×10) */
                if (!is_ascii_alpha(uni[0])) {
                    skip_spaces(s, len, &pos);
                }
                continue;
            }

            /* Unknown command: emit bare command name cleanly without backslash */
            mb_append_mem(out, cmd, cmd_len);
            continue;
        }

        /* Regular character (including multi-byte UTF-8) */
        mb_append_char(out, c);
        pos++;
    }
}

static char *render_unicode_fallback(const char *clean_latex, bool single_line) {
    mbuf_t out;
    mb_init(&out, 128u, MATH_MAX_OUTPUT_BYTES);
    if (!clean_latex || clean_latex[0] == '\0') return out.data ? out.data : dup_empty();

    render_tex_unicode_rec(clean_latex, strlen(clean_latex), single_line, 0, &out);

    /* Trim leading/trailing spaces & newlines */
    if (out.data) {
        size_t start = 0;
        while (start < out.len && is_ascii_ws(out.data[start])) start++;
        size_t end = out.len;
        while (end > start && is_ascii_ws(out.data[end - 1u])) end--;
        if (start > 0) memmove(out.data, out.data + start, end - start);
        out.len = end - start;
        out.data[out.len] = '\0';
    }
    return out.data ? out.data : dup_empty();
}

/* ---------------- LaTeX Pre-Normalizer for libtexprintf ---------------- */

/* Recursively normalize LaTeX idioms that libtexprintf either rejects or misparses:
 *  - \dfrac / \tfrac / \cfrac -> \frac
 *  - Braceless \frac35 / \frac m2 / \frac1{2^x} -> \frac{3}{5} / \frac{m}{2} / \frac{1}{2^x}
 *  - \not\Rightarrow -> ⇏, \not\in -> \notin, \not= -> \neq, etc.
 *  - \lg -> \text{lg}, \implies -> \Rightarrow, \iff -> \Leftrightarrow, \leqslant -> \le,
 *    \geqslant -> \ge, \ne -> \neq, \to -> \rightarrow, \varnothing -> \emptyset, ^\circ -> °
 *  - \mathbb R (braceless) -> ℝ (and N/Z/Q/C -> ℕ/ℤ/ℚ/ℂ)
 *  - \operatorname{X} -> \text{X}, \overrightarrow{X} -> \vec{X}
 *  - Outer \boxed{...} is unwrapped and signalled via *out_boxed = true for crisp 2D boxing */
static void normalize_for_texprintf_rec(const char *s, size_t len, int depth, mbuf_t *out) {
    if (!s || len == 0 || depth > MATH_MAX_RECURSION) return;

    size_t pos = 0;
    while (pos < len) {
        char c = s[pos];

        /* Convert ^\circ / ^{\circ} -> ° */
        if (c == '^') {
            size_t save = pos;
            pos++;
            const char *arg = NULL;
            size_t alen = 0;
            if (extract_tex_arg(s, len, &pos, &arg, &alen)) {
                size_t a0 = 0, a1 = alen;
                while (a0 < a1 && is_ascii_ws(arg[a0])) a0++;
                while (a1 > a0 && is_ascii_ws(arg[a1 - 1u])) a1--;
                if (a1 - a0 == 5u && memcmp(arg + a0, "\\circ", 5u) == 0) {
                    mb_append_str(out, "°");
                    continue;
                }
            }
            pos = save;
            mb_append_char(out, c);
            pos++;
            continue;
        }

        if (c != '\\') {
            mb_append_char(out, c);
            pos++;
            continue;
        }

        if (pos + 1u >= len) {
            pos++;
            continue;
        }
        if (!is_ascii_alpha(s[pos + 1u])) {
            char e = s[pos + 1u];
            if (e == ' ') {
                mb_append_str(out, "\\,");
            } else {
                mb_append_mem(out, s + pos, 2u);
            }
            pos += 2u;
            continue;
        }

        size_t cmd_start = pos + 1u;
        size_t cmd_end = cmd_start;
        while (cmd_end < len && is_ascii_alpha(s[cmd_end])) cmd_end++;
        size_t cmd_len = cmd_end - cmd_start;
        const char *cmd = s + cmd_start;
        pos = cmd_end;

        /* \frac / \dfrac / \tfrac / \cfrac: ALWAYS normalize to braced \frac{...}{...} */
        if ((cmd_len == 4u && memcmp(cmd, "frac", 4u) == 0) ||
            (cmd_len == 5u && (memcmp(cmd, "dfrac", 5u) == 0 ||
                               memcmp(cmd, "tfrac", 5u) == 0 ||
                               memcmp(cmd, "cfrac", 5u) == 0))) {
            const char *num = NULL, *den = NULL;
            size_t nlen = 0, dlen = 0;
            bool has_n = extract_tex_arg(s, len, &pos, &num, &nlen);
            bool has_d = extract_tex_arg(s, len, &pos, &den, &dlen);
            mb_append_str(out, "\\frac{");
            if (has_n && nlen > 0) normalize_for_texprintf_rec(num, nlen, depth + 1, out);
            else mb_append_char(out, '?');
            mb_append_str(out, "}{");
            if (has_d && dlen > 0) normalize_for_texprintf_rec(den, dlen, depth + 1, out);
            else mb_append_char(out, '?');
            mb_append_char(out, '}');
            continue;
        }

        /* \not combinator */
        if (cmd_len == 3u && memcmp(cmd, "not", 3u) == 0) {
            skip_spaces(s, len, &pos);
            if (pos < len) {
                if (s[pos] == '=') { mb_append_str(out, "\\neq "); pos++; continue; }
                if (s[pos] == '<') { mb_append_str(out, "≮"); pos++; continue; }
                if (s[pos] == '>') { mb_append_str(out, "≯"); pos++; continue; }
                if (s[pos] == '\\') {
                    size_t save = pos;
                    pos++;
                    size_t ns = pos;
                    while (pos < len && is_ascii_alpha(s[pos])) pos++;
                    size_t nl = pos - ns;
                    const char *nc = s + ns;
                    if ((nl == 10u && memcmp(nc, "Rightarrow", 10u) == 0) ||
                        (nl == 7u && memcmp(nc, "implies", 7u) == 0)) {
                        mb_append_str(out, "⇏"); continue;
                    } else if (nl == 9u && memcmp(nc, "Leftarrow", 9u) == 0) {
                        mb_append_str(out, "⇍"); continue;
                    } else if ((nl == 14u && memcmp(nc, "Leftrightarrow", 14u) == 0) ||
                               (nl == 3u && memcmp(nc, "iff", 3u) == 0)) {
                        mb_append_str(out, "⇎"); continue;
                    } else if (nl == 2u && memcmp(nc, "in", 2u) == 0) {
                        mb_append_str(out, "\\notin "); continue;
                    } else if (nl == 5u && memcmp(nc, "equiv", 5u) == 0) {
                        mb_append_str(out, "≢"); continue;
                    } else if (nl == 6u && memcmp(nc, "subset", 6u) == 0) {
                        mb_append_str(out, "⊄"); continue;
                    } else if (nl == 8u && memcmp(nc, "subseteq", 8u) == 0) {
                        mb_append_str(out, "⊈"); continue;
                    } else if (nl == 6u && memcmp(nc, "approx", 6u) == 0) {
                        mb_append_str(out, "≉"); continue;
                    } else if ((nl == 2u && memcmp(nc, "le", 2u) == 0) ||
                               (nl == 3u && memcmp(nc, "leq", 3u) == 0)) {
                        mb_append_str(out, "≰"); continue;
                    } else if ((nl == 2u && memcmp(nc, "ge", 2u) == 0) ||
                               (nl == 3u && memcmp(nc, "geq", 3u) == 0)) {
                        mb_append_str(out, "≱"); continue;
                    } else if (nl == 8u && memcmp(nc, "parallel", 8u) == 0) {
                        mb_append_str(out, "∦"); continue;
                    } else if (nl == 3u && memcmp(nc, "mid", 3u) == 0) {
                        mb_append_str(out, "∤"); continue;
                    }
                    pos = save;
                }
            }
            mb_append_str(out, "¬");
            continue;
        }

        /* \boxed{inner} inside expression -> unwrap cleanly */
        if (cmd_len == 5u && memcmp(cmd, "boxed", 5u) == 0) {
            const char *arg = NULL;
            size_t alen = 0;
            if (extract_tex_arg(s, len, &pos, &arg, &alen)) {
                mb_append_char(out, '[');
                normalize_for_texprintf_rec(arg, alen, depth + 1, out);
                mb_append_char(out, ']');
            }
            continue;
        }

        /* \mathbb R / \mathbb{R} -> direct Unicode blackboard bold */
        if (cmd_len == 6u && memcmp(cmd, "mathbb", 6u) == 0) {
            const char *arg = NULL;
            size_t alen = 0;
            if (extract_tex_arg(s, len, &pos, &arg, &alen)) {
                if (alen == 1u) {
                    switch (arg[0]) {
                    case 'R': mb_append_str(out, "ℝ"); continue;
                    case 'N': mb_append_str(out, "ℕ"); continue;
                    case 'Z': mb_append_str(out, "ℤ"); continue;
                    case 'Q': mb_append_str(out, "ℚ"); continue;
                    case 'C': mb_append_str(out, "ℂ"); continue;
                    case 'P': mb_append_str(out, "ℙ"); continue;
                    case 'E': mb_append_str(out, "𝔼"); continue;
                    default: break;
                    }
                }
                mb_append_str(out, "\\mathbb{");
                normalize_for_texprintf_rec(arg, alen, depth + 1, out);
                mb_append_char(out, '}');
            }
            continue;
        }

        /* \operatorname{X} / \textrm{X} / \textbf{X} -> \text{X} */
        if ((cmd_len == 12u && memcmp(cmd, "operatorname", 12u) == 0) ||
            (cmd_len == 6u && (memcmp(cmd, "textrm", 6u) == 0 ||
                               memcmp(cmd, "textbf", 6u) == 0 ||
                               memcmp(cmd, "mathsf", 6u) == 0))) {
            const char *arg = NULL;
            size_t alen = 0;
            if (extract_tex_arg(s, len, &pos, &arg, &alen)) {
                mb_append_str(out, "\\text{");
                mb_append_mem(out, arg, alen);
                mb_append_char(out, '}');
            }
            continue;
        }

        /* \overrightarrow{X} -> \vec{X} */
        if (cmd_len == 14u && memcmp(cmd, "overrightarrow", 14u) == 0) {
            const char *arg = NULL;
            size_t alen = 0;
            if (extract_tex_arg(s, len, &pos, &arg, &alen)) {
                mb_append_str(out, "→");
                normalize_for_texprintf_rec(arg, alen, depth + 1, out);
            }
            continue;
        }

        /* Common LaTeX aliases missing from libtexprintf */
        if (cmd_len == 2u && memcmp(cmd, "lg", 2u) == 0) {
            mb_append_str(out, "\\text{lg}");
            continue;
        }
        if (cmd_len == 7u && memcmp(cmd, "implies", 7u) == 0) {
            mb_append_str(out, "\\Rightarrow ");
            continue;
        }
        if (cmd_len == 3u && memcmp(cmd, "iff", 3u) == 0) {
            mb_append_str(out, "\\Leftrightarrow ");
            continue;
        }
        if (cmd_len == 8u && memcmp(cmd, "leqslant", 8u) == 0) {
            mb_append_str(out, "\\le ");
            continue;
        }
        if (cmd_len == 8u && memcmp(cmd, "geqslant", 8u) == 0) {
            mb_append_str(out, "\\ge ");
            continue;
        }
        if (cmd_len == 2u && memcmp(cmd, "ne", 2u) == 0) {
            mb_append_str(out, "\\neq ");
            continue;
        }
        if (cmd_len == 2u && memcmp(cmd, "to", 2u) == 0) {
            mb_append_str(out, "\\rightarrow ");
            continue;
        }
        if (cmd_len == 10u && memcmp(cmd, "varnothing", 10u) == 0) {
            mb_append_str(out, "\\emptyset ");
            continue;
        }
        if (cmd_len == 6u && memcmp(cmd, "degree", 6u) == 0) {
            mb_append_str(out, "°");
            continue;
        }
        if (cmd_len == 12u && memcmp(cmd, "displaystyle", 12u) == 0) {
            continue;
        }
        if (cmd_len == 9u && memcmp(cmd, "textstyle", 9u) == 0) {
            continue;
        }

        /* Preserve all other commands verbatim */
        mb_append_char(out, '\\');
        mb_append_mem(out, cmd, cmd_len);
    }
}

static char *prepare_latex_for_texprintf(const char *clean, bool *out_boxed) {
    if (out_boxed) *out_boxed = false;
    if (!clean || clean[0] == '\0') return dup_empty();

    const char *s = clean;
    size_t len = strlen(clean);
    while (len > 0 && is_ascii_ws(*s)) { s++; len--; }
    while (len > 0 && is_ascii_ws(s[len - 1u])) len--;

    /* Detect outer \boxed{...} wrapping the entire display equation */
    if (len >= 8u && memcmp(s, "\\boxed", 6u) == 0) {
        size_t pos = 6u;
        const char *inner = NULL;
        size_t ilen = 0;
        if (extract_tex_arg(s, len, &pos, &inner, &ilen)) {
            skip_spaces(s, len, &pos);
            if (pos == len && ilen > 0) {
                if (out_boxed) *out_boxed = true;
                s = inner;
                len = ilen;
            }
        }
    }

    mbuf_t out;
    mb_init(&out, len + 64u, 24576u);
    normalize_for_texprintf_rec(s, len, 0, &out);
    if (out.oom || !out.data) {
        mb_free(&out);
        return dup_empty();
    }
    return out.data;
}

/* Visual column width matching libtexprintf (1 cell for ASCII/symbols, 2 cells for CJK/Fullwidth) */
static bool is_wide_cp_math(uint32_t cp) {
    return (cp >= 0x1100u && cp <= 0x115Fu) ||
           (cp >= 0x2E80u && cp <= 0x303Eu) ||
           (cp >= 0x3040u && cp <= 0xA4CFu) ||
           (cp >= 0xAC00u && cp <= 0xD7A3u) ||
           (cp >= 0xF900u && cp <= 0xFAFFu) ||
           (cp >= 0xFE10u && cp <= 0xFE19u) ||
           (cp >= 0xFE30u && cp <= 0xFE6Bu) ||
           (cp >= 0xFF01u && cp <= 0xFF60u) ||
           (cp >= 0xFFE0u && cp <= 0xFFE6u) ||
           (cp >= 0x20000u && cp <= 0x2FFFFu);
}

static size_t visual_line_cols(const char *s, size_t len) {
    size_t cols = 0;
    size_t i = 0;
    while (i < len) {
        unsigned char b0 = (unsigned char)s[i];
        uint32_t cp = b0;
        size_t clen = 1u;
        if ((b0 & 0x80u) == 0u) {
            clen = 1u;
        } else if ((b0 & 0xE0u) == 0xC0u && i + 1u < len) {
            cp = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(s[i + 1u] & 0x3Fu);
            clen = 2u;
        } else if ((b0 & 0xF0u) == 0xE0u && i + 2u < len) {
            cp = ((uint32_t)(b0 & 0x0Fu) << 12) |
                 ((uint32_t)(s[i + 1u] & 0x3Fu) << 6) |
                 (uint32_t)(s[i + 2u] & 0x3Fu);
            clen = 3u;
        } else if ((b0 & 0xF8u) == 0xF0u && i + 3u < len) {
            cp = ((uint32_t)(b0 & 0x07u) << 18) |
                 ((uint32_t)(s[i + 1u] & 0x3Fu) << 12) |
                 ((uint32_t)(s[i + 2u] & 0x3Fu) << 6) |
                 (uint32_t)(s[i + 3u] & 0x3Fu);
            clen = 4u;
        }
        cols += is_wide_cp_math(cp) ? 2u : 1u;
        i += clen;
    }
    return cols;
}

static char *wrap_unicode_box(const char *grid) {
    if (!grid || grid[0] == '\0') return dup_empty();

    size_t max_w = 0;
    const char *p = grid;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t llen = nl ? (size_t)(nl - p) : strlen(p);
        size_t w = visual_line_cols(p, llen);
        if (w > max_w) max_w = w;
        if (!nl) break;
        p = nl + 1;
    }
    if (max_w == 0) {
        size_t gl = strlen(grid);
        char *cp = (char *)malloc(gl + 1u);
        if (cp) memcpy(cp, grid, gl + 1u);
        return cp ? cp : dup_empty();
    }

    mbuf_t out;
    mb_init(&out, strlen(grid) + max_w * 8u + 64u, MATH_MAX_OUTPUT_BYTES);
    /* Top border: ┌──...──┐ */
    mb_append_str(&out, "┌");
    for (size_t i = 0; i < max_w + 2u; i++) mb_append_str(&out, "─");
    mb_append_str(&out, "┐\n");

    p = grid;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t llen = nl ? (size_t)(nl - p) : strlen(p);
        size_t w = visual_line_cols(p, llen);
        mb_append_str(&out, "│ ");
        mb_append_mem(&out, p, llen);
        for (size_t sp = w; sp < max_w; sp++) mb_append_char(&out, ' ');
        mb_append_str(&out, " │\n");
        if (!nl) break;
        p = nl + 1;
    }

    /* Bottom border: └──...──┘ */
    mb_append_str(&out, "└");
    for (size_t i = 0; i < max_w + 2u; i++) mb_append_str(&out, "─");
    mb_append_str(&out, "┘");

    return out.data ? out.data : dup_empty();
}

/* ---------------- Thread-Safe 64-Entry LRU Math Render Cache ---------------- */

#define MATH_CACHE_SLOTS      64u
#define MATH_CACHE_MAX_BYTES  (64u * 1024u)

typedef struct {
    bool     used;
    bool     is_inline;
    int      cols;
    uint64_t hash;
    uint32_t stamp;
    size_t   key_len;
    size_t   val_len;
    char    *key;
    char    *val;
} math_cache_slot_t;

static pthread_mutex_t   g_texprintf_mu = PTHREAD_MUTEX_INITIALIZER;
static bool              g_texprintf_inited = false;
static math_cache_slot_t g_math_cache[MATH_CACHE_SLOTS];
static size_t            g_math_cache_bytes = 0;
static uint32_t          g_math_cache_stamp = 0;
static size_t            g_math_cache_hits = 0;
static size_t            g_math_cache_misses = 0;

static uint64_t math_fnv1a64(const char *s, size_t n) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < n; i++) {
        h ^= (uint64_t)(unsigned char)s[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static void math_cache_evict_slot_locked(size_t idx) {
    if (!g_math_cache[idx].used) return;
    size_t sz = g_math_cache[idx].key_len + g_math_cache[idx].val_len + 2u;
    if (g_math_cache_bytes >= sz) g_math_cache_bytes -= sz;
    else g_math_cache_bytes = 0;
    free(g_math_cache[idx].key);
    free(g_math_cache[idx].val);
    memset(&g_math_cache[idx], 0, sizeof(g_math_cache[idx]));
}

static char *math_cache_lookup_locked(const char *key, size_t key_len, uint64_t h,
                                      bool is_inline, int cols) {
    for (size_t i = 0; i < MATH_CACHE_SLOTS; i++) {
        math_cache_slot_t *e = &g_math_cache[i];
        if (e->used && e->is_inline == is_inline && e->cols == cols &&
            e->hash == h && e->key_len == key_len &&
            memcmp(e->key, key, key_len) == 0) {
            e->stamp = ++g_math_cache_stamp;
            g_math_cache_hits++;
            char *dup = (char *)malloc(e->val_len + 1u);
            if (dup) memcpy(dup, e->val, e->val_len + 1u);
            return dup;
        }
    }
    g_math_cache_misses++;
    return NULL;
}

static void math_cache_insert_locked(const char *key, size_t key_len, uint64_t h,
                                     bool is_inline, int cols, const char *val) {
    if (!key || !val) return;
    size_t vlen = strlen(val);
    size_t entry_bytes = key_len + vlen + 2u;
    if (entry_bytes > MATH_CACHE_MAX_BYTES / 2u) return;

    while (g_math_cache_bytes + entry_bytes > MATH_CACHE_MAX_BYTES && g_math_cache_bytes > 0) {
        size_t victim = MATH_CACHE_SLOTS;
        uint32_t min_st = 0xFFFFFFFFu;
        for (size_t i = 0; i < MATH_CACHE_SLOTS; i++) {
            if (g_math_cache[i].used && g_math_cache[i].stamp < min_st) {
                min_st = g_math_cache[i].stamp;
                victim = i;
            }
        }
        if (victim >= MATH_CACHE_SLOTS) break;
        math_cache_evict_slot_locked(victim);
    }

    size_t slot = MATH_CACHE_SLOTS;
    uint32_t min_st = 0xFFFFFFFFu;
    for (size_t i = 0; i < MATH_CACHE_SLOTS; i++) {
        if (!g_math_cache[i].used) {
            slot = i;
            break;
        }
        if (g_math_cache[i].stamp < min_st) {
            min_st = g_math_cache[i].stamp;
            slot = i;
        }
    }
    if (slot >= MATH_CACHE_SLOTS) return;
    if (g_math_cache[slot].used) math_cache_evict_slot_locked(slot);

    char *kd = (char *)malloc(key_len + 1u);
    char *vd = (char *)malloc(vlen + 1u);
    if (!kd || !vd) {
        free(kd);
        free(vd);
        return;
    }
    memcpy(kd, key, key_len);
    kd[key_len] = '\0';
    memcpy(vd, val, vlen + 1u);

    g_math_cache[slot].used = true;
    g_math_cache[slot].is_inline = is_inline;
    g_math_cache[slot].cols = cols;
    g_math_cache[slot].hash = h;
    g_math_cache[slot].stamp = ++g_math_cache_stamp;
    g_math_cache[slot].key_len = key_len;
    g_math_cache[slot].val_len = vlen;
    g_math_cache[slot].key = kd;
    g_math_cache[slot].val = vd;
    g_math_cache_bytes += entry_bytes;
}

void a7_ai_math_cache_stats(size_t *out_hits, size_t *out_misses, size_t *out_entries) {
    pthread_mutex_lock(&g_texprintf_mu);
    if (out_hits) *out_hits = g_math_cache_hits;
    if (out_misses) *out_misses = g_math_cache_misses;
    if (out_entries) {
        size_t n = 0;
        for (size_t i = 0; i < MATH_CACHE_SLOTS; i++) {
            if (g_math_cache[i].used) n++;
        }
        *out_entries = n;
    }
    pthread_mutex_unlock(&g_texprintf_mu);
}

void a7_ai_math_cache_clear(void) {
    pthread_mutex_lock(&g_texprintf_mu);
    for (size_t i = 0; i < MATH_CACHE_SLOTS; i++) {
        math_cache_evict_slot_locked(i);
    }
    g_math_cache_bytes = 0;
    g_math_cache_stamp = 0;
    g_math_cache_hits = 0;
    g_math_cache_misses = 0;
    pthread_mutex_unlock(&g_texprintf_mu);
}

static bool is_texprintf_output_clean(const char *s) {
    if (!s || s[0] == '\0') return false;
    bool has_visible = false;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        if (c < 0x20u) {
            if (c != '\n' && c != '\r' && c != '\t') return false;
        } else if (c == 0x7Fu) {
            return false;
        } else if (c == 0xEF && p[1] == 0xBF && p[2] == 0xBD) {
            /* U+FFFD replacement character */
            return false;
        } else if (c != ' ') {
            has_visible = true;
        }
    }
    return has_visible;
}

/* Trim empty leading/trailing lines, strip trailing spaces on each line, and
 * remove any common leading indentation shared by all non-empty lines. */
static char *clean_block_layout(const char *raw) {
    if (!raw || raw[0] == '\0') return dup_empty();

    /* Pass 1: find minimal common leading spaces across non-empty lines */
    size_t min_indent = 10000u;
    const char *p = raw;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t llen = nl ? (size_t)(nl - p) : strlen(p);
        while (llen > 0 && (p[llen - 1u] == ' ' || p[llen - 1u] == '\r')) llen--;
        if (llen > 0) {
            size_t sp = 0;
            while (sp < llen && p[sp] == ' ') sp++;
            if (sp < min_indent) min_indent = sp;
        }
        if (!nl) break;
        p = nl + 1;
    }
    if (min_indent == 10000u) min_indent = 0;

    /* Pass 2: build normalized output */
    mbuf_t out;
    mb_init(&out, strlen(raw) + 16u, MATH_MAX_OUTPUT_BYTES);
    bool seen_nonempty = false;
    size_t pending_empty = 0;

    p = raw;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t llen = nl ? (size_t)(nl - p) : strlen(p);
        while (llen > 0 && (p[llen - 1u] == ' ' || p[llen - 1u] == '\r')) llen--;
        if (llen == 0) {
            if (seen_nonempty) pending_empty++;
        } else {
            if (seen_nonempty) {
                for (size_t k = 0; k <= pending_empty; k++) mb_append_char(&out, '\n');
            }
            pending_empty = 0;
            seen_nonempty = true;
            size_t skip = (min_indent < llen) ? min_indent : 0;
            mb_append_mem(&out, p + skip, llen - skip);
        }
        if (!nl) break;
        p = nl + 1;
    }

    return out.data ? out.data : dup_empty();
}

char *a7_ai_math_render_block(const char *latex, int max_cols) {
    if (!latex || latex[0] == '\0') return dup_empty();
    int cols = (max_cols > 8 && max_cols <= 120) ? max_cols : A7_AI_MATH_DEFAULT_COLS;
    size_t raw_len = strlen(latex);
    uint64_t raw_h = math_fnv1a64(latex, raw_len);

    pthread_mutex_lock(&g_texprintf_mu);
    char *cached = math_cache_lookup_locked(latex, raw_len, raw_h, false, cols);
    if (cached) {
        pthread_mutex_unlock(&g_texprintf_mu);
        return cached;
    }
    pthread_mutex_unlock(&g_texprintf_mu);

    char *clean = sanitize_streaming_latex(latex);
    if (!clean || clean[0] == '\0') {
        free(clean);
        return dup_empty();
    }

    bool is_boxed = false;
    char *norm = prepare_latex_for_texprintf(clean, &is_boxed);
    char *tex_out = NULL;
    int tex_err = 0;

    pthread_mutex_lock(&g_texprintf_mu);
    if (!g_texprintf_inited) {
        SetStyleUNICODE();
        TEXPRINTF_LW = A7_AI_MATH_DEFAULT_COLS;
        /* STYLE_UNI defaults to mapsupersub=1, avoidcombining=0; toggle once to enable avoidcombining */
        ToggleAvoidCombining();
        g_texprintf_inited = true;
    }
    TEXPRINTF_LW = is_boxed ? (cols > 12 ? cols - 4 : cols) : cols;
    tex_out = texstring(norm ? norm : clean);
    tex_err = texerror_state();
    pthread_mutex_unlock(&g_texprintf_mu);

    char *result = NULL;
    if (tex_out && tex_err == 0 && is_texprintf_output_clean(tex_out)) {
        result = clean_block_layout(tex_out);
    }
    if (tex_out) texfree(tex_out);

    if (!result || result[0] == '\0') {
        free(result);
        result = render_unicode_fallback(norm ? norm : clean, false);
    }

    if (is_boxed && result && result[0] != '\0') {
        char *boxed = wrap_unicode_box(result);
        if (boxed && boxed[0] != '\0') {
            free(result);
            result = boxed;
        } else {
            free(boxed);
        }
    }

    free(norm);
    free(clean);

    if (result) {
        pthread_mutex_lock(&g_texprintf_mu);
        math_cache_insert_locked(latex, raw_len, raw_h, false, cols, result);
        pthread_mutex_unlock(&g_texprintf_mu);
        return result;
    }
    return dup_empty();
}

char *a7_ai_math_render_inline(const char *latex) {
    if (!latex || latex[0] == '\0') return dup_empty();
    size_t raw_len = strlen(latex);
    uint64_t raw_h = math_fnv1a64(latex, raw_len);

    pthread_mutex_lock(&g_texprintf_mu);
    char *cached = math_cache_lookup_locked(latex, raw_len, raw_h, true, 0);
    if (cached) {
        pthread_mutex_unlock(&g_texprintf_mu);
        return cached;
    }
    pthread_mutex_unlock(&g_texprintf_mu);

    char *clean = sanitize_streaming_latex(latex);
    if (!clean || clean[0] == '\0') {
        free(clean);
        return dup_empty();
    }
    char *res = render_unicode_fallback(clean, true);
    free(clean);
    if (res) {
        pthread_mutex_lock(&g_texprintf_mu);
        math_cache_insert_locked(latex, raw_len, raw_h, true, 0, res);
        pthread_mutex_unlock(&g_texprintf_mu);
        return res;
    }
    return dup_empty();
}

/* ---------------- Streaming Markdown Preprocessor ---------------- */

/* Heuristic: check if a single '$' at raw_md[pos] opens real inline math rather than
 * currency like "$100" or "$5.99 per month". */
static bool looks_like_inline_math_open(const char *raw_md, size_t len, size_t pos) {
    if (pos + 1u >= len) return false;
    char nxt = raw_md[pos + 1u];
    if (nxt == ' ' || nxt == '\t' || nxt == '\n' || nxt == '\r' || nxt == '$') return false;

    /* Look ahead to see if there is a closing '$' before a blank line (or within 200 chars) */
    bool saw_math_hint = (nxt == '\\' || nxt == '{' || is_ascii_alpha(nxt));
    size_t scan_limit = (pos + 256u < len) ? (pos + 256u) : len;
    for (size_t k = pos + 1u; k < scan_limit; k++) {
        char ch = raw_md[k];
        if (ch == '\\' && k + 1u < len) {
            saw_math_hint = true;
            k++;
            continue;
        }
        if (ch == '^' || ch == '_' || ch == '=' || ch == '<' || ch == '>' || ch == '+' || ch == '-') {
            saw_math_hint = true;
        }
        if (ch == '\n' && k + 1u < len && raw_md[k + 1u] == '\n') {
            break; /* Blank line without closing '$' */
        }
        if (ch == '$') {
            if (k + 1u < len && raw_md[k + 1u] == '$') break;
            /* Closing '$' cannot be immediately preceded by whitespace */
            if (raw_md[k - 1u] != ' ' && raw_md[k - 1u] != '\t' && raw_md[k - 1u] != '\n') {
                /* Guard "$100 and $200" where digits + space + prose sit between two currency '$' */
                if (is_ascii_digit(nxt) && !saw_math_hint && (k - pos) > 8u) {
                    return false;
                }
                return true;
            }
            break;
        }
    }

    /* Streaming tail: if unclosed near EOF and has LaTeX/math syntax, allow auto-close */
    if (len - pos <= 96u && saw_math_hint) return true;
    return false;
}

char *a7_ai_md_prepare_streaming(const char *raw_md) {
    if (!raw_md || raw_md[0] == '\0') return dup_empty();

    size_t len = strlen(raw_md);
    if (len > MATH_MAX_OUTPUT_BYTES - 128u) {
        len = MATH_MAX_OUTPUT_BYTES - 128u;
        /* Avoid slicing inside a multi-byte UTF-8 character */
        while (len > 0 && ((unsigned char)raw_md[len] & 0xC0u) == 0x80u) len--;
    }

    mbuf_t out;
    mb_init(&out, len + 64u, MATH_MAX_OUTPUT_BYTES);
    if (out.oom) return dup_empty();

    bool at_line_start = true;
    bool in_fence = false;
    char fence_char = 0;
    size_t fence_len = 0;

    bool in_inline_code = false;
    size_t code_ticks = 0;

    bool in_block_math = false;
    bool in_inline_math = false;
    bool in_bold = false;

    size_t i = 0;
    while (i < len) {
        char c = raw_md[i];

        /* Check fenced code block open/close at line start (up to 3 leading spaces) */
        if (at_line_start && !in_inline_code && !in_block_math && !in_inline_math) {
            size_t j = i;
            size_t lead_sp = 0;
            while (j < len && raw_md[j] == ' ' && lead_sp < 3u) { j++; lead_sp++; }
            if (j < len && (raw_md[j] == '`' || raw_md[j] == '~')) {
                char fc = raw_md[j];
                size_t cnt = 0;
                while (j + cnt < len && raw_md[j + cnt] == fc) cnt++;
                if (cnt >= 3u) {
                    if (!in_fence) {
                        in_fence = true;
                        fence_char = fc;
                        fence_len = cnt;
                        in_bold = false;
                    } else if (fc == fence_char && cnt >= fence_len) {
                        /* Verify rest of line is whitespace */
                        size_t k = j + cnt;
                        while (k < len && (raw_md[k] == ' ' || raw_md[k] == '\t' || raw_md[k] == '\r')) k++;
                        if (k == len || raw_md[k] == '\n') {
                            in_fence = false;
                            fence_char = 0;
                            fence_len = 0;
                        }
                    }
                    /* Copy fence line verbatim up to newline */
                    size_t eol = i;
                    while (eol < len && raw_md[eol] != '\n') eol++;
                    if (eol < len && raw_md[eol] == '\n') eol++;
                    mb_append_mem(&out, raw_md + i, eol - i);
                    i = eol;
                    at_line_start = true;
                    continue;
                }
            }
        }

        /* Inside fenced code block: emit verbatim */
        if (in_fence) {
            mb_append_char(&out, c);
            at_line_start = (c == '\n');
            i++;
            continue;
        }

        /* Inline code spans (`...`) */
        if (!in_block_math && !in_inline_math && c == '`') {
            size_t cnt = 0;
            while (i + cnt < len && raw_md[i + cnt] == '`') cnt++;
            mb_append_mem(&out, raw_md + i, cnt);
            if (!in_inline_code) {
                in_inline_code = true;
                code_ticks = cnt;
            } else if (cnt == code_ticks) {
                in_inline_code = false;
                code_ticks = 0;
            }
            at_line_start = false;
            i += cnt;
            continue;
        }

        if (in_inline_code) {
            mb_append_char(&out, c);
            if (c == '\n') {
                at_line_start = true;
            } else {
                at_line_start = false;
            }
            i++;
            continue;
        }

        /* Normalize \[...\] -> $$...$$ and \(...\) -> $...$ outside code */
        if (c == '\\' && i + 1u < len) {
            char nxt = raw_md[i + 1u];
            if (nxt == '[' && !in_block_math && !in_inline_math) {
                if (out.len > 0 && out.data[out.len - 1u] != '\n') mb_append_char(&out, '\n');
                mb_append_str(&out, "$$");
                in_block_math = true;
                at_line_start = false;
                i += 2u;
                continue;
            }
            if (nxt == ']' && in_block_math) {
                mb_append_str(&out, "$$");
                if (i + 2u < len && raw_md[i + 2u] != '\n') mb_append_char(&out, '\n');
                in_block_math = false;
                at_line_start = false;
                i += 2u;
                continue;
            }
            if (nxt == '(' && !in_block_math && !in_inline_math) {
                mb_append_char(&out, '$');
                in_inline_math = true;
                at_line_start = false;
                i += 2u;
                continue;
            }
            if (nxt == ')' && in_inline_math) {
                mb_append_char(&out, '$');
                in_inline_math = false;
                at_line_start = false;
                i += 2u;
                continue;
            }
            /* Escaped literal \$ or \* */
            if (nxt == '$' || nxt == '*' || nxt == '`') {
                mb_append_mem(&out, raw_md + i, 2u);
                at_line_start = false;
                i += 2u;
                continue;
            }
        }

        /* Track $$ and $ math spans */
        if (c == '$') {
            if (i + 1u < len && raw_md[i + 1u] == '$') {
                if (!in_inline_math) {
                    in_block_math = !in_block_math;
                }
                mb_append_str(&out, "$$");
                at_line_start = false;
                i += 2u;
                continue;
            } else if (!in_block_math) {
                bool is_closing = in_inline_math;
                bool valid_open = (!is_closing) && looks_like_inline_math_open(raw_md, len, i);
                if (is_closing || valid_open) {
                    in_inline_math = !in_inline_math;
                    mb_append_char(&out, '$');
                } else {
                    /* Literal currency '$': escape so md4c doesn't misparse as math */
                    mb_append_str(&out, "\\$");
                }
                at_line_start = false;
                i++;
                continue;
            }
        }

        /* Track ** bold emphasis outside math & code */
        if (!in_block_math && !in_inline_math && c == '*' && i + 1u < len && raw_md[i + 1u] == '*') {
            /* Ignore horizontal rule "***" at line start */
            if (i + 2u < len && raw_md[i + 2u] == '*') {
                mb_append_mem(&out, raw_md + i, 3u);
                at_line_start = false;
                i += 3u;
                continue;
            }
            in_bold = !in_bold;
            mb_append_str(&out, "**");
            at_line_start = false;
            i += 2u;
            continue;
        }

        /* Blank line resets unclosed paragraph-level bold / inline math state */
        if (c == '\n') {
            if (at_line_start) {
                in_bold = false;
                in_inline_math = false;
            }
            at_line_start = true;
            mb_append_char(&out, c);
            i++;
            continue;
        }

        if (c != ' ' && c != '\t' && c != '\r') {
            at_line_start = false;
        }
        mb_append_char(&out, c);
        i++;
    }

    /* Auto-close any trailing unclosed streaming constructs */
    if (in_fence) {
        if (out.len > 0 && out.data[out.len - 1u] != '\n') mb_append_char(&out, '\n');
        char fc = fence_char ? fence_char : '`';
        size_t fl = fence_len >= 3u ? fence_len : 3u;
        for (size_t k = 0; k < fl; k++) mb_append_char(&out, fc);
        mb_append_char(&out, '\n');
    } else if (in_inline_code) {
        size_t ct = code_ticks ? code_ticks : 1u;
        for (size_t k = 0; k < ct; k++) mb_append_char(&out, '`');
    } else if (in_block_math) {
        /* Trim trailing dangling backslash inside half-typed formula */
        if (out.len > 0 && out.data[out.len - 1u] == '\\') out.data[--out.len] = '\0';
        mb_append_str(&out, "\n$$");
    } else {
        if (in_inline_math) {
            if (out.len > 0 && out.data[out.len - 1u] == '\\') out.data[--out.len] = '\0';
            mb_append_char(&out, '$');
        }
        if (in_bold) {
            mb_append_str(&out, "**");
        }
    }

    return out.data ? out.data : dup_empty();
}
