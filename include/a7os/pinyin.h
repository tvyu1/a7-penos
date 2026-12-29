#ifndef A7OS_PINYIN_H
#define A7OS_PINYIN_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char    text[24];      /* UTF-8 Chinese char or phrase (1..6 chars) */
    uint8_t consumed;      /* number of ASCII pinyin bytes consumed from input */
    bool    is_phrase;     /* true if multi-char phrase */
} a7_pinyin_cand_t;

/* Query candidates for raw lowercase ASCII pinyin input (e.g. "nihao", "zh", "sx", "a").
 * Returns number of candidates written (up to max_out), ranked:
 *   1) exact full-input phrase matches
 *   2) prefix/initials phrase matches (e.g. "nh" -> "你好", "xx" -> "学习")
 *   3) exact full-syllable single characters (frequency-ordered)
 *   4) prefix-syllable characters (e.g. "zh" -> "中/这/知/主/只/真/正...")
 *   5) longest leading valid syllable characters (so "nihao" also yields "你" with consumed=2)
 * Deduplicates identical candidate strings.
 */
size_t a7_pinyin_query(const char *pinyin, a7_pinyin_cand_t *out, size_t max_out);

/* Next-character / associative word prediction after committing a UTF-8 word/char
 * (e.g. "系" -> "统", "设" -> "置", "学" -> "习", "错" -> "题", "你" -> "好").
 */
size_t a7_pinyin_associate(const char *prev_utf8, a7_pinyin_cand_t *out, size_t max_out);

/* Check if a string is a valid single pinyin syllable (for diagnostics/tests). */
bool a7_pinyin_is_syllable(const char *s);

#ifdef __cplusplus
}
#endif
#endif
