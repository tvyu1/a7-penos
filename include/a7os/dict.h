#ifndef A7OS_DICT_H
#define A7OS_DICT_H

/*
 * A7-PenOS Built-in Offline English-Chinese Dictionary Engine (Pure C11)
 *
 * Designed for 0ms offline lookup on RV1106G (90 MiB RAM, 0 Swap):
 *  - Static .rodata sorted core K12/CET/STEM English-Chinese lexicon (~0 heap at rest)
 *  - Binary search + automatic English inflection/irregular stemming (-s/-es/-ed/-ing/-er/-est/-ly)
 *  - Prefix autocomplete search for study/reader/IME apps
 *  - Optional user custom TSV wordlist loader (/userdisk/a7os/dict_custom.tsv)
 */

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define A7OS_DICT_CUSTOM_PATH "/userdisk/a7os/dict_custom.tsv"

typedef struct {
    char word[64];
    char phonetic[48];
    char pos[16];
    char meaning[160];
    char example[160];
    bool from_custom;
} a7_dict_entry_t;

/* Total entries in built-in static dictionary */
size_t a7_dict_builtin_count(void);

/* Inspect a built-in entry by index (0 .. a7_dict_builtin_count()-1) */
bool a7_dict_builtin_get(size_t index, a7_dict_entry_t *out);

/* Clean punctuation/whitespace and return true if `text` is a single English word */
bool a7_dict_is_single_english_word(const char *text, char *out_clean, size_t out_sz);

/* Look up an English word (case-insensitive, trims surrounding punctuation, tries
 * custom TSV first, then built-in exact match, then irregular & regular stemming).
 * If stemmed, writes the matched lemma into `matched_stem` (optional). */
bool a7_dict_lookup(const char *query,
                    a7_dict_entry_t *out,
                    char *matched_stem,
                    size_t stem_sz);

/* Prefix autocomplete search (case-insensitive). Returns match count [0..max_out]. */
size_t a7_dict_search_prefix(const char *prefix,
                             a7_dict_entry_t *out,
                             size_t max_out);

/* Reverse Chinese-to-English lookup against built-in and custom Chinese definitions.
 * Prioritizes exact gloss segment matches before general substring matches,
 * deduplicates by English word, and returns match count [0..max_out]. */
size_t a7_dict_search_cn(const char *cn_query,
                         a7_dict_entry_t *out,
                         size_t max_out);

/* Load optional custom TSV dictionary: word<TAB>phonetic<TAB>pos<TAB>meaning[<TAB>example] */
bool   a7_dict_load_custom(const char *tsv_path);
size_t a7_dict_custom_count(void);
void   a7_dict_unload_custom(void);

#ifdef __cplusplus
}
#endif

#endif /* A7OS_DICT_H */
