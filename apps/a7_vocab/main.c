/*
 * A7-PenOS Native App: 单词记忆 (a7-vocab)
 *
 * MIUIX Dark 640x172 (UI_CONTENT_H=144) LVGL 9.2.2 Vocabulary Trainer:
 *  - Pure-C11 SuperMemo SM-2 spaced-repetition engine (a7os/srs.h)
 *  - Offline English-Chinese dictionary lookup & prefix search (a7os/dict.h)
 *  - Auto-sync of "生词" notes from Notes & Mistake Book (a7os/notes.h)
 *  - Shared LVGL soft keyboard modal for live prefix search (a7os/ime.h)
 *  - Strictly zero <ctype.h> usage (uClibc-ng safe).
 */

#include "a7os/app.h"
#include "a7os/clipboard.h"
#include "a7os/dict.h"
#include "a7os/ime.h"
#include "a7os/notes.h"
#include "a7os/srs.h"
#include "ui/ui_anim.h"
#include "ui/ui_theme.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VOCAB_INIT_SEED_COUNT   15u
#define VOCAB_BATCH_SEED_COUNT  10u
#define VOCAB_SEARCH_MAX        32u
#define VOCAB_STARTER_COUNT     20u
#define VOCAB_NOTES_SYNC_MAX    64u
#define VOCAB_CUSTOM_CACHE_MAX  64u

typedef enum {
    TAB_STUDY  = 0,
    TAB_SEARCH = 1,
    TAB_STATS  = 2,
} vocab_tab_t;

typedef struct {
    char word[64];
    char meaning[160];
} note_meaning_t;

typedef struct {
    a7_app_t      *app;
    vocab_tab_t    active_tab;

    /* SRS deck & due queue */
    a7_srs_deck_t  deck;
    uint64_t       today_day;
    size_t         due_indices[A7_SRS_MAX_CARDS];
    size_t         due_count;
    size_t         due_pos;
    bool           revealed;

    /* Cached fallback meanings from "生词" notes for non-dict words */
    note_meaning_t note_cache[VOCAB_CUSTOM_CACHE_MAX];
    size_t         note_cache_count;

    /* Search state */
    char            search_query[64];
    a7_dict_entry_t search_results[VOCAB_SEARCH_MAX];
    size_t          search_count;
    int             search_sel;
    bool            search_custom_fallback;
    a7_dict_entry_t search_detail_entry;
    lv_obj_t       *ime_modal;

    /* Topbar tabs */
    lv_obj_t      *tab_btns[3];
    lv_obj_t      *pages[3];

    /* Tab 0 (背词) widgets */
    lv_obj_t      *study_card;
    lv_obj_t      *study_prog_lbl;
    lv_obj_t      *study_front_box;
    lv_obj_t      *study_front_word;
    lv_obj_t      *study_front_sub;
    lv_obj_t      *study_front_hint;
    lv_obj_t      *study_back_box;
    lv_obj_t      *study_back_word;
    lv_obj_t      *study_back_pos_pill;
    lv_obj_t      *study_back_pos_lbl;
    lv_obj_t      *study_back_phon;
    lv_obj_t      *study_back_meaning;
    lv_obj_t      *study_back_example;
    lv_obj_t      *study_done_box;
    lv_obj_t      *study_done_sub;

    lv_obj_t      *row_pre_reveal;
    lv_obj_t      *row_ratings;
    lv_obj_t      *row_done_actions;
    lv_obj_t      *lbl_grade_again;
    lv_obj_t      *lbl_grade_hard;
    lv_obj_t      *lbl_grade_good;
    lv_obj_t      *lbl_grade_easy;

    /* Tab 1 (查词) widgets */
    lv_obj_t      *search_query_lbl;
    lv_obj_t      *search_list;
    lv_obj_t      *detail_word_lbl;
    lv_obj_t      *detail_pos_pill;
    lv_obj_t      *detail_pos_lbl;
    lv_obj_t      *detail_phon_lbl;
    lv_obj_t      *detail_copy_btn;
    lv_obj_t      *detail_add_btn;
    lv_obj_t      *detail_add_lbl;
    lv_obj_t      *detail_meaning_lbl;
    lv_obj_t      *detail_example_lbl;

    /* Tab 2 (统计) widgets */
    lv_obj_t      *stat_val_total;
    lv_obj_t      *stat_val_due;
    lv_obj_t      *stat_val_mastered;
    lv_obj_t      *stat_val_streak;
    lv_obj_t      *stat_bar;
    lv_obj_t      *stat_prog_lbl;
} vocab_ctx_t;

static vocab_ctx_t g_vocab;

/* ---------------- Pure-C ASCII Helpers (NO <ctype.h>) ---------------- */

static inline bool v_is_alpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static inline bool v_is_ws(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static inline char v_to_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static bool v_has_non_ascii(const char *s) {
    if (!s) return false;
    for (const unsigned char *p = (const unsigned char *)s; *p != 0u; p++) {
        if (*p >= 0x80u) return true;
    }
    return false;
}

static int v_ascii_casecmp(const char *a, const char *b) {
    if (!a || !b) return (a == b) ? 0 : (a ? 1 : -1);
    while (*a && *b) {
        unsigned char ca = (unsigned char)v_to_lower(*a);
        unsigned char cb = (unsigned char)v_to_lower(*b);
        if (ca != cb) return (int)ca - (int)cb;
        a++;
        b++;
    }
    return (int)(unsigned char)v_to_lower(*a) - (int)(unsigned char)v_to_lower(*b);
}

static void v_copy_str(char *dst, size_t dst_sz, const char *src) {
    if (!dst || dst_sz == 0u) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= dst_sz) n = dst_sz - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static bool v_extract_note_word(const a7_note_t *note, char *out_word, size_t out_sz) {
    if (!note || !out_word || out_sz < 2u) return false;
    if (a7_dict_is_single_english_word(note->front, out_word, out_sz)) {
        return true;
    }
    if (a7_dict_is_single_english_word(note->title, out_word, out_sz)) {
        return true;
    }

    /* Fallback: extract leading English word token from note->front */
    const char *p = note->front;
    while (*p && !v_is_alpha(*p)) {
        if ((unsigned char)*p >= 0x80u) return false;
        p++;
    }
    if (!*p) return false;

    size_t w = 0u;
    while (*p && (v_is_alpha(*p) || *p == '-' || *p == '\'') && w + 1u < out_sz) {
        out_word[w++] = v_to_lower(*p);
        p++;
    }
    while (w > 0u && (out_word[w - 1u] == '-' || out_word[w - 1u] == '\'')) {
        w--;
    }
    out_word[w] = '\0';
    return w >= 2u;
}

static void v_cache_note_meaning(vocab_ctx_t *v, const char *word, const char *back) {
    if (!word || word[0] == '\0' || !back || back[0] == '\0') return;

    char clean[160];
    size_t w = 0u;
    for (const char *p = back; *p && w + 1u < sizeof(clean); p++) {
        if (*p == '\r' || *p == '\n' || *p == '\t') {
            if (w > 0u && clean[w - 1u] != ' ') clean[w++] = ' ';
        } else {
            clean[w++] = *p;
        }
    }
    clean[w] = '\0';
    /* Avoid splitting a trailing multi-byte UTF-8 sequence */
    if (w > 0u && ((unsigned char)clean[w - 1u] & 0x80u) != 0u) {
        size_t pos = w;
        while (pos > 0u && ((unsigned char)clean[pos - 1u] & 0xC0u) == 0x80u) pos--;
        if (pos > 0u) {
            unsigned char lead = (unsigned char)clean[pos - 1u];
            size_t need = (lead >= 0xF0u) ? 4u : (lead >= 0xE0u) ? 3u : (lead >= 0xC0u) ? 2u : 1u;
            if ((w - (pos - 1u)) < need) {
                w = pos - 1u;
                clean[w] = '\0';
            }
        }
    }
    if (w == 0u) return;

    for (size_t i = 0; i < v->note_cache_count; i++) {
        if (v_ascii_casecmp(v->note_cache[i].word, word) == 0) {
            v_copy_str(v->note_cache[i].meaning, sizeof(v->note_cache[i].meaning), clean);
            return;
        }
    }
    if (v->note_cache_count < VOCAB_CUSTOM_CACHE_MAX) {
        note_meaning_t *slot = &v->note_cache[v->note_cache_count++];
        v_copy_str(slot->word, sizeof(slot->word), word);
        v_copy_str(slot->meaning, sizeof(slot->meaning), clean);
    }
}

static const char *v_find_note_meaning(const vocab_ctx_t *v, const char *word) {
    if (!word || word[0] == '\0') return NULL;
    for (size_t i = 0; i < v->note_cache_count; i++) {
        if (v_ascii_casecmp(v->note_cache[i].word, word) == 0) {
            return v->note_cache[i].meaning;
        }
    }
    return NULL;
}

static bool v_deck_contains(const a7_srs_deck_t *deck, const char *word) {
    if (!deck || !word || word[0] == '\0') return false;
    for (size_t i = 0; i < deck->count && i < A7_SRS_MAX_CARDS; i++) {
        if (v_ascii_casecmp(deck->cards[i].word, word) == 0) {
            return true;
        }
    }
    return false;
}

static int v_preview_interval(const a7_srs_card_t *card,
                              a7_srs_grade_t grade,
                              uint64_t today_day) {
    if (!card) return 1;
    a7_srs_card_t sim = *card;
    a7_srs_review(NULL, &sim, grade, today_day);
    return (sim.interval_days > 0) ? sim.interval_days : 1;
}

static void v_format_interval(int days, char *buf, size_t buf_sz) {
    if (days >= 365) {
        snprintf(buf, buf_sz, "%.1f年", (double)days / 365.0);
    } else if (days >= 60) {
        snprintf(buf, buf_sz, "%d月", (days + 15) / 30);
    } else {
        snprintf(buf, buf_sz, "%d天", (days > 0) ? days : 1);
    }
}

/* ---------------- Data Sync & Refresh Declarations ---------------- */

static void refresh_all_views(vocab_ctx_t *v);
static void rebuild_search_list(vocab_ctx_t *v);
static void update_search_detail(vocab_ctx_t *v);
static void switch_tab(vocab_ctx_t *v, vocab_tab_t tab);

static size_t sync_vocab_from_notes(vocab_ctx_t *v) {
    a7_note_t *notes = (a7_note_t *)calloc(VOCAB_NOTES_SYNC_MAX, sizeof(a7_note_t));
    if (!notes) return 0u;

    size_t n = a7_notes_list(NULL, "生词", notes, VOCAB_NOTES_SYNC_MAX);
    size_t added = 0u;
    for (size_t i = 0; i < n && v->deck.count < A7_SRS_MAX_CARDS; i++) {
        char w[64];
        if (!v_extract_note_word(&notes[i], w, sizeof(w))) continue;
        v_cache_note_meaning(v, w, notes[i].back);

        size_t before = v->deck.count;
        if (a7_srs_find_or_add(&v->deck, w, v->today_day) != NULL &&
            v->deck.count > before) {
            added++;
        }
    }
    free(notes);
    return added;
}

static void reload_due_queue(vocab_ctx_t *v) {
    v->today_day = a7_srs_today_day();
    v->due_count = a7_srs_get_due_indices(&v->deck, v->today_day,
                                          v->due_indices, A7_SRS_MAX_CARDS);
    if (v->due_pos >= v->due_count) {
        v->due_pos = 0u;
    }
    v->revealed = false;
}

static a7_srs_card_t *current_due_card(vocab_ctx_t *v) {
    if (v->due_count == 0u || v->due_pos >= v->due_count) return NULL;
    size_t idx = v->due_indices[v->due_pos];
    if (idx >= v->deck.count) return NULL;
    return &v->deck.cards[idx];
}

/* ---------------- Topbar & Status Pill ---------------- */

static void update_topbar_status(vocab_ctx_t *v) {
    size_t total = 0u, due = 0u, mastered = 0u;
    a7_srs_stats(&v->deck, v->today_day, &total, &due, &mastered);
    if (due > 0u) {
        char st[32];
        snprintf(st, sizeof(st), "待复习 %u 词", (unsigned)due);
        a7_app_set_status(v->app, st, UI_COL_PURPLE);
    } else {
        a7_app_set_status(v->app, "今日已完成", UI_COL_GREEN);
    }
}

/* ---------------- Tab 0: 背词 View Refresh ---------------- */

static void refresh_study_view(vocab_ctx_t *v) {
    a7_srs_card_t *card = current_due_card(v);

    if (!card) {
        lv_obj_add_flag(v->study_prog_lbl, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(v->study_front_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(v->study_back_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(v->study_done_box, LV_OBJ_FLAG_HIDDEN);

        char sub[128];
        snprintf(sub, sizeof(sub),
                 "词库 %u 词 · 累计复习 %u 次 · 连续打卡 %u 天",
                 (unsigned)v->deck.count,
                 (unsigned)v->deck.total_reviews,
                 (unsigned)v->deck.streak_days);
        lv_label_set_text(v->study_done_sub, sub);

        lv_obj_add_flag(v->row_pre_reveal, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(v->row_ratings, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(v->row_done_actions, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    lv_obj_add_flag(v->study_done_box, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(v->study_prog_lbl, LV_OBJ_FLAG_HIDDEN);

    char prog[40];
    if (card->reps == 0) {
        snprintf(prog, sizeof(prog), "新词 · %u/%u",
                 (unsigned)(v->due_pos + 1u), (unsigned)v->due_count);
    } else {
        snprintf(prog, sizeof(prog), "复习×%d · %u/%u",
                 card->reps, (unsigned)(v->due_pos + 1u), (unsigned)v->due_count);
    }
    lv_label_set_text(v->study_prog_lbl, prog);

    a7_dict_entry_t entry;
    memset(&entry, 0, sizeof(entry));
    char stem[64];
    stem[0] = '\0';
    bool in_dict = a7_dict_lookup(card->word, &entry, stem, sizeof(stem));

    if (!v->revealed) {
        lv_obj_remove_flag(v->study_front_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(v->study_back_box, LV_OBJ_FLAG_HIDDEN);

        lv_label_set_text(v->study_front_word, card->word);

        char sub[128];
        if (in_dict && entry.phonetic[0] != '\0' && entry.pos[0] != '\0') {
            snprintf(sub, sizeof(sub), "%s   %s", entry.phonetic, entry.pos);
        } else if (in_dict && entry.phonetic[0] != '\0') {
            snprintf(sub, sizeof(sub), "%s", entry.phonetic);
        } else if (in_dict && entry.pos[0] != '\0') {
            snprintf(sub, sizeof(sub), "%s", entry.pos);
        } else {
            snprintf(sub, sizeof(sub), "生词本自定义词汇");
        }
        lv_label_set_text(v->study_front_sub, sub);

        lv_obj_remove_flag(v->row_pre_reveal, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(v->row_ratings, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(v->row_done_actions, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(v->study_front_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(v->study_back_box, LV_OBJ_FLAG_HIDDEN);

        lv_label_set_text(v->study_back_word, card->word);

        if (in_dict && entry.pos[0] != '\0') {
            lv_label_set_text(v->study_back_pos_lbl, entry.pos);
            lv_obj_remove_flag(v->study_back_pos_pill, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(v->study_back_pos_pill, LV_OBJ_FLAG_HIDDEN);
        }

        if (in_dict && entry.phonetic[0] != '\0') {
            lv_label_set_text(v->study_back_phon, entry.phonetic);
        } else {
            lv_label_set_text(v->study_back_phon, "");
        }

        if (in_dict && entry.meaning[0] != '\0') {
            lv_label_set_text(v->study_back_meaning, entry.meaning);
        } else {
            const char *nm = v_find_note_meaning(v, card->word);
            lv_label_set_text(v->study_back_meaning,
                              (nm && nm[0]) ? nm : "离线词典暂无释义（来自生词本）");
        }

        if (in_dict && entry.example[0] != '\0') {
            lv_label_set_text(v->study_back_example, entry.example);
        } else {
            char meta[96];
            snprintf(meta, sizeof(meta), "熟练度 EF %.2f · 已记忆 %d 次 · 遗忘 %d 次",
                     (double)card->ease, card->reps, card->lapses);
            lv_label_set_text(v->study_back_example, meta);
        }

        /* Update dynamic SM-2 interval hints on the 4 rating buttons */
        char iv_s[16], btn_txt[32];
        int d_again = v_preview_interval(card, A7_SRS_AGAIN, v->today_day);
        int d_hard  = v_preview_interval(card, A7_SRS_HARD,  v->today_day);
        int d_good  = v_preview_interval(card, A7_SRS_GOOD,  v->today_day);
        int d_easy  = v_preview_interval(card, A7_SRS_EASY,  v->today_day);

        v_format_interval(d_again, iv_s, sizeof(iv_s));
        snprintf(btn_txt, sizeof(btn_txt), "忘记 (%s)", iv_s);
        lv_label_set_text(v->lbl_grade_again, btn_txt);

        v_format_interval(d_hard, iv_s, sizeof(iv_s));
        snprintf(btn_txt, sizeof(btn_txt), "模糊 (%s)", iv_s);
        lv_label_set_text(v->lbl_grade_hard, btn_txt);

        v_format_interval(d_good, iv_s, sizeof(iv_s));
        snprintf(btn_txt, sizeof(btn_txt), "记得 (%s)", iv_s);
        lv_label_set_text(v->lbl_grade_good, btn_txt);

        v_format_interval(d_easy, iv_s, sizeof(iv_s));
        snprintf(btn_txt, sizeof(btn_txt), "秒懂 (%s)", iv_s);
        lv_label_set_text(v->lbl_grade_easy, btn_txt);

        lv_obj_add_flag(v->row_pre_reveal, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(v->row_ratings, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(v->row_done_actions, LV_OBJ_FLAG_HIDDEN);
    }
}

/* ---------------- Tab 2: 统计 View Refresh ---------------- */

static void refresh_stats_view(vocab_ctx_t *v) {
    size_t total = 0u, due = 0u, mastered = 0u;
    a7_srs_stats(&v->deck, v->today_day, &total, &due, &mastered);

    char buf[48];
    snprintf(buf, sizeof(buf), "%u", (unsigned)total);
    lv_label_set_text(v->stat_val_total, buf);

    snprintf(buf, sizeof(buf), "%u", (unsigned)due);
    lv_label_set_text(v->stat_val_due, buf);
    lv_obj_set_style_text_color(v->stat_val_due,
                                UI_COLOR(due > 0u ? UI_COL_ORANGE : UI_COL_GREEN), 0);

    snprintf(buf, sizeof(buf), "%u", (unsigned)mastered);
    lv_label_set_text(v->stat_val_mastered, buf);

    uint32_t streak = v->deck.streak_days;
    snprintf(buf, sizeof(buf), "%u", (unsigned)streak);
    lv_label_set_text(v->stat_val_streak, buf);

    int pct = (total > 0u) ? (int)((mastered * 100u) / total) : 0;
    if (pct > 100) pct = 100;
    lv_bar_set_value(v->stat_bar, pct, LV_ANIM_OFF);

    uint32_t today_rev = (v->deck.last_study_day == v->today_day) ? v->deck.today_reviews : 0u;
    char prog[80];
    snprintf(prog, sizeof(prog), "%u/%u (%d%%) · 今日 %u 次",
             (unsigned)mastered, (unsigned)total, pct, (unsigned)today_rev);
    lv_label_set_text(v->stat_prog_lbl, prog);
}

static void refresh_all_views(vocab_ctx_t *v) {
    update_topbar_status(v);
    refresh_study_view(v);
    refresh_stats_view(v);
    update_search_detail(v);
}

/* ---------------- Tab 1: 查词 Logic & Callbacks ---------------- */

static void load_search_results(vocab_ctx_t *v) {
    v->search_count = 0u;
    v->search_sel = -1;
    v->search_custom_fallback = false;
    memset(&v->search_detail_entry, 0, sizeof(v->search_detail_entry));

    if (v->search_query[0] == '\0') {
        /* Default curated starter words spread evenly across built-in dictionary */
        size_t dn = a7_dict_builtin_count();
        if (dn > 0u) {
            size_t step = dn / VOCAB_STARTER_COUNT;
            if (step < 1u) step = 1u;
            for (size_t i = 0; i < VOCAB_STARTER_COUNT && v->search_count < VOCAB_SEARCH_MAX; i++) {
                size_t idx = (i * step) % dn;
                if (a7_dict_builtin_get(idx, &v->search_results[v->search_count])) {
                    v->search_count++;
                }
            }
        }
    } else if (v_has_non_ascii(v->search_query)) {
        /* Offline Chinese -> English reverse lookup */
        v->search_count = a7_dict_search_cn(v->search_query,
                                            v->search_results,
                                            VOCAB_SEARCH_MAX);
    } else {
        v->search_count = a7_dict_search_prefix(v->search_query,
                                                v->search_results,
                                                VOCAB_SEARCH_MAX);
        /* Fallback to stemmed lookup (e.g. "running" -> "run") */
        if (v->search_count == 0u) {
            a7_dict_entry_t hit;
            if (a7_dict_lookup(v->search_query, &hit, NULL, 0u)) {
                v->search_results[0] = hit;
                v->search_count = 1u;
            } else {
                v->search_custom_fallback = true;
                v_copy_str(v->search_detail_entry.word,
                           sizeof(v->search_detail_entry.word),
                           v->search_query);
            }
        }
    }

    if (v->search_count > 0u) {
        v->search_sel = 0;
        v->search_detail_entry = v->search_results[0];
    }

    if (v->search_query[0] != '\0') {
        lv_label_set_text(v->search_query_lbl, v->search_query);
        lv_obj_set_style_text_color(v->search_query_lbl, UI_COLOR(UI_COL_TEXT), 0);
    } else {
        lv_label_set_text(v->search_query_lbl, "中/英文查词 (支持拼音/词形还原)");
        lv_obj_set_style_text_color(v->search_query_lbl, UI_COLOR(UI_COL_MUTED), 0);
    }

    rebuild_search_list(v);
    update_search_detail(v);
}

static void on_search_row_clicked(lv_event_t *e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    vocab_ctx_t *v = &g_vocab;
    if (idx < 0 || (size_t)idx >= v->search_count) return;
    v->search_sel = idx;
    v->search_custom_fallback = false;
    v->search_detail_entry = v->search_results[idx];
    rebuild_search_list(v);
    update_search_detail(v);
}

static void rebuild_search_list(vocab_ctx_t *v) {
    lv_obj_clean(v->search_list);

    if (v->search_count == 0u) {
        lv_obj_t *empty = lv_label_create(v->search_list);
        lv_label_set_text(empty, "未匹配到离线词条\n右侧可直接加入背诵");
        lv_obj_set_style_text_font(empty, UI_FONT_14, 0);
        lv_obj_set_style_text_color(empty, UI_COLOR(UI_COL_MUTED), 0);
        lv_obj_set_style_text_align(empty, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_width(empty, 224);
        return;
    }

    for (size_t i = 0; i < v->search_count; i++) {
        const a7_dict_entry_t *ent = &v->search_results[i];
        bool selected = ((int)i == v->search_sel);
        bool in_deck = v_deck_contains(&v->deck, ent->word);

        lv_obj_t *row = lv_button_create(v->search_list);
        lv_obj_set_size(row, 228, 28);
        ui_style_button(row,
                        selected ? UI_COL_PURPLE : UI_COL_SURFACE_ROW,
                        UI_COL_TEXT, 8);
        lv_obj_set_style_pad_hor(row, 8, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_add_event_cb(row, on_search_row_clicked, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);

        lv_obj_t *wlbl = lv_label_create(row);
        lv_label_set_text(wlbl, ent->word);
        lv_obj_set_style_text_font(wlbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(wlbl, UI_COLOR(UI_COL_TEXT), 0);
        lv_label_set_long_mode(wlbl, LV_LABEL_LONG_DOT);
        lv_obj_set_flex_grow(wlbl, 1);

        lv_obj_t *rt = lv_label_create(row);
        if (in_deck) {
            lv_label_set_text(rt, "已收");
            lv_obj_set_style_text_color(rt,
                                        UI_COLOR(selected ? UI_COL_TEXT : UI_COL_GREEN), 0);
        } else {
            lv_label_set_text(rt, ent->pos[0] ? ent->pos : "");
            lv_obj_set_style_text_color(rt,
                                        UI_COLOR(selected ? UI_COL_TEXT : UI_COL_MUTED), 0);
        }
        lv_obj_set_style_text_font(rt, UI_FONT_14, 0);
    }
}

static void update_search_detail(vocab_ctx_t *v) {
    if (v->search_count == 0u && !v->search_custom_fallback) {
        lv_label_set_text(v->detail_word_lbl, "离线词典");
        lv_obj_add_flag(v->detail_pos_pill, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(v->detail_phon_lbl, "");
        lv_label_set_text(v->detail_meaning_lbl, "点选左侧单词查看释义");
        lv_label_set_text(v->detail_example_lbl, "内置离线词库支持即时前缀检索");
        if (v->detail_copy_btn) lv_obj_add_flag(v->detail_copy_btn, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(v->detail_add_btn, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    const a7_dict_entry_t *ent = &v->search_detail_entry;
    lv_label_set_text(v->detail_word_lbl, ent->word);

    if (!v->search_custom_fallback && ent->pos[0] != '\0') {
        lv_label_set_text(v->detail_pos_lbl, ent->pos);
        lv_obj_remove_flag(v->detail_pos_pill, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(v->detail_pos_pill, LV_OBJ_FLAG_HIDDEN);
    }

    lv_label_set_text(v->detail_phon_lbl,
                      (!v->search_custom_fallback && ent->phonetic[0]) ? ent->phonetic : "");

    if (!v->search_custom_fallback) {
        lv_label_set_text(v->detail_meaning_lbl,
                          ent->meaning[0] ? ent->meaning : "暂无中文释义");
        lv_label_set_text(v->detail_example_lbl,
                          ent->example[0] ? ent->example : "点击右上角按钮加入 SM-2 记忆计划");
    } else {
        lv_label_set_text(v->detail_meaning_lbl, "离线词典未收录该词");
        lv_label_set_text(v->detail_example_lbl, "仍可点击「加入背诵」将其加入记忆卡片");
    }

    bool in_deck = v_deck_contains(&v->deck, ent->word);
    if (v->detail_copy_btn) lv_obj_remove_flag(v->detail_copy_btn, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(v->detail_add_btn, LV_OBJ_FLAG_HIDDEN);
    if (in_deck) {
        lv_obj_set_style_bg_color(v->detail_add_btn, UI_COLOR(UI_COL_SURFACE_HI), 0);
        lv_label_set_text(v->detail_add_lbl, "已在词库");
    } else {
        lv_obj_set_style_bg_color(v->detail_add_btn, UI_COLOR(UI_COL_GREEN), 0);
        lv_label_set_text(v->detail_add_lbl, "加入背诵");
    }
}

static void on_ime_search_done(bool confirmed, const char *text, void *ud) {
    vocab_ctx_t *v = (vocab_ctx_t *)ud;
    v->ime_modal = NULL;
    if (!confirmed) return;

    if (!text) {
        v->search_query[0] = '\0';
    } else {
        /* Trim surrounding whitespace without <ctype.h> */
        size_t len = strlen(text);
        size_t s = 0u;
        while (s < len && v_is_ws(text[s])) s++;
        size_t e = len;
        while (e > s && v_is_ws(text[e - 1u])) e--;
        size_t out_n = e - s;
        if (out_n >= sizeof(v->search_query)) out_n = sizeof(v->search_query) - 1u;
        if (out_n > 0u) memcpy(v->search_query, text + s, out_n);
        v->search_query[out_n] = '\0';
    }
    load_search_results(v);
}

static void on_open_search_ime(lv_event_t *e) {
    (void)e;
    vocab_ctx_t *v = &g_vocab;
    if (v->ime_modal) return;
    a7_ime_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    opts.title = "查词搜索";
    opts.initial_text = v->search_query;
    opts.placeholder = "中/英文查词 (支持拼音/词形还原)";
    opts.max_len = 48u;
    opts.password_mode = false;
    opts.on_done = on_ime_search_done;
    opts.user_data = v;
    v->ime_modal = a7_ime_open(lv_layer_top(), &opts);
}

static void on_clear_search_clicked(lv_event_t *e) {
    (void)e;
    vocab_ctx_t *v = &g_vocab;
    v->search_query[0] = '\0';
    load_search_results(v);
}

static void v_utf8_trim_tail(char *s) {
    if (!s) return;
    size_t len = strlen(s);
    if (len == 0u || ((unsigned char)s[len - 1u] & 0x80u) == 0u) return;
    size_t pos = len;
    while (pos > 0u && ((unsigned char)s[pos - 1u] & 0xC0u) == 0x80u) {
        pos--;
    }
    if (pos == 0u) {
        s[0] = '\0';
        return;
    }
    unsigned char lead = (unsigned char)s[pos - 1u];
    size_t need = (lead >= 0xF0u) ? 4u : (lead >= 0xE0u) ? 3u : (lead >= 0xC0u) ? 2u : 1u;
    if ((len - (pos - 1u)) < need) {
        s[pos - 1u] = '\0';
    }
}

static void copy_vocab_entry(vocab_ctx_t *v, const char *word, const char *meaning) {
    if (!v || !word || word[0] == '\0') return;
    char buf[A7_CLIP_MAX_TEXT];
    if (meaning && meaning[0] != '\0') {
        snprintf(buf, sizeof(buf), "%s  %s", word, meaning);
    } else {
        snprintf(buf, sizeof(buf), "%s", word);
    }
    v_utf8_trim_tail(buf);
    (void)a7_clip_set(buf, "vocab");
    a7_app_toast(v->app, "已复制词条", 1400);
}

static void on_study_word_copy_clicked(lv_event_t *e) {
    (void)e;
    vocab_ctx_t *v = &g_vocab;
    a7_srs_card_t *card = current_due_card(v);
    if (!card) return;

    a7_dict_entry_t entry;
    memset(&entry, 0, sizeof(entry));
    const char *meaning = NULL;
    if (a7_dict_lookup(card->word, &entry, NULL, 0u) && entry.meaning[0] != '\0') {
        meaning = entry.meaning;
    } else {
        meaning = v_find_note_meaning(v, card->word);
    }
    copy_vocab_entry(v, card->word, meaning);
}

static void on_detail_copy_clicked(lv_event_t *e) {
    (void)e;
    vocab_ctx_t *v = &g_vocab;
    if (v->search_count == 0u && !v->search_custom_fallback) return;
    const char *meaning = (!v->search_custom_fallback && v->search_detail_entry.meaning[0] != '\0')
                              ? v->search_detail_entry.meaning
                              : NULL;
    copy_vocab_entry(v, v->search_detail_entry.word, meaning);
}

static void on_add_to_srs_clicked(lv_event_t *e) {
    (void)e;
    vocab_ctx_t *v = &g_vocab;
    const char *word = v->search_detail_entry.word;
    if (!word || word[0] == '\0') return;

    v->today_day = a7_srs_today_day();
    size_t before = v->deck.count;
    a7_srs_card_t *c = a7_srs_find_or_add(&v->deck, word, v->today_day);
    if (!c) {
        a7_app_toast(v->app, "词库已满 (512词)", 1800);
        return;
    }

    if (v->deck.count == before) {
        /* Make existing card due today if user explicitly wants to review it */
        if (c->due_day > v->today_day) {
            c->due_day = v->today_day;
            (void)a7_srs_save(NULL, &v->deck);
            reload_due_queue(v);
            refresh_all_views(v);
            a7_app_toast(v->app, "已提前至今日复习", 1500);
        } else {
            a7_app_toast(v->app, "该词已在今日队列中", 1400);
        }
        return;
    }

    (void)a7_srs_save(NULL, &v->deck);
    reload_due_queue(v);
    rebuild_search_list(v);
    refresh_all_views(v);
    a7_app_toast(v->app, "已加入背诵并保存", 1500);
}

/* ---------------- Tab 0 & Tab 2 Action Callbacks ---------------- */

static void on_flashcard_tapped(lv_event_t *e) {
    (void)e;
    vocab_ctx_t *v = &g_vocab;
    if (!current_due_card(v)) return;
    v->revealed = !v->revealed;
    refresh_study_view(v);
}

static void on_reveal_clicked(lv_event_t *e) {
    (void)e;
    vocab_ctx_t *v = &g_vocab;
    if (!current_due_card(v)) return;
    v->revealed = true;
    refresh_study_view(v);
}

static void on_grade_clicked(lv_event_t *e) {
    a7_srs_grade_t grade = (a7_srs_grade_t)(intptr_t)lv_event_get_user_data(e);
    vocab_ctx_t *v = &g_vocab;
    a7_srs_card_t *card = current_due_card(v);
    if (!card) return;

    v->today_day = a7_srs_today_day();
    a7_srs_review(&v->deck, card, grade, v->today_day);
    (void)a7_srs_save(NULL, &v->deck);

    reload_due_queue(v);
    refresh_all_views(v);

    if (v->due_count == 0u) {
        a7_app_toast(v->app, "太棒了！今日待复习已清空", 1800);
    }
}

static void on_seed_more_clicked(lv_event_t *e) {
    (void)e;
    vocab_ctx_t *v = &g_vocab;
    v->today_day = a7_srs_today_day();
    size_t added = a7_srs_seed_from_dict(&v->deck, VOCAB_BATCH_SEED_COUNT, v->today_day);
    if (added > 0u) {
        (void)a7_srs_save(NULL, &v->deck);
        reload_due_queue(v);
        rebuild_search_list(v);
        refresh_all_views(v);
        char msg[48];
        snprintf(msg, sizeof(msg), "已补充 %u 个新词", (unsigned)added);
        a7_app_toast(v->app, msg, 1500);
    } else {
        a7_app_toast(v->app, "词库已满或无更多新词", 1600);
    }
}

static void on_sync_notes_clicked(lv_event_t *e) {
    (void)e;
    vocab_ctx_t *v = &g_vocab;
    v->today_day = a7_srs_today_day();
    size_t added = sync_vocab_from_notes(v);
    if (added > 0u) {
        (void)a7_srs_save(NULL, &v->deck);
        reload_due_queue(v);
        rebuild_search_list(v);
        refresh_all_views(v);
        char msg[56];
        snprintf(msg, sizeof(msg), "已从生词本同步 %u 个单词", (unsigned)added);
        a7_app_toast(v->app, msg, 1600);
    } else {
        a7_app_toast(v->app, "生词本暂无新词需要同步", 1500);
    }
}

static void on_goto_stats_clicked(lv_event_t *e) {
    (void)e;
    switch_tab(&g_vocab, TAB_STATS);
}

static void on_tab_clicked(lv_event_t *e) {
    vocab_tab_t tab = (vocab_tab_t)(intptr_t)lv_event_get_user_data(e);
    switch_tab(&g_vocab, tab);
}

static void switch_tab(vocab_ctx_t *v, vocab_tab_t tab) {
    v->active_tab = tab;
    for (int i = 0; i < 3; i++) {
        bool active = ((int)tab == i);
        lv_obj_set_style_bg_color(v->tab_btns[i],
                                  UI_COLOR(active ? UI_COL_PURPLE : UI_COL_SURFACE), 0);
        if (active) {
            lv_obj_remove_flag(v->pages[i], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(v->pages[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (tab == TAB_STUDY) {
        refresh_study_view(v);
    } else if (tab == TAB_SEARCH) {
        rebuild_search_list(v);
        update_search_detail(v);
    } else {
        refresh_stats_view(v);
    }
}

/* ---------------- UI Builder Helpers ---------------- */

static lv_obj_t *make_pill_btn(lv_obj_t *parent, const char *txt,
                               uint32_t bg_hex, int32_t h, int32_t radius,
                               lv_event_cb_t cb, void *ud, lv_obj_t **out_lbl) {
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_height(btn, h);
    ui_style_button(btn, bg_hex, UI_COL_TEXT, radius);
    ui_anim_bind_press_feedback(btn);
    if (cb) lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, ud);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, txt);
    lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
    lv_obj_center(lbl);
    if (out_lbl) *out_lbl = lbl;
    return btn;
}

static void build_topbar_tabs(vocab_ctx_t *v) {
    lv_obj_t *tc = a7_app_topbar_center(v->app);
    lv_obj_set_width(tc, 210);

    static const char *const k_names[3] = { "背词", "查词", "统计" };
    for (int i = 0; i < 3; i++) {
        lv_obj_t *btn = lv_button_create(tc);
        lv_obj_set_size(btn, 62, 22);
        ui_style_button(btn, (i == 0) ? UI_COL_PURPLE : UI_COL_SURFACE, UI_COL_TEXT, 11);
        ui_anim_bind_press_feedback(btn);
        lv_obj_add_event_cb(btn, on_tab_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        lv_obj_t *lbl = lv_label_create(btn);
        lv_label_set_text(lbl, k_names[i]);
        lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
        lv_obj_center(lbl);
        v->tab_btns[i] = btn;
    }
}

static void build_tab_study(vocab_ctx_t *v, lv_obj_t *body) {
    lv_obj_t *page = lv_obj_create(body);
    ui_style_clear_container(page);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_set_size(page, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_hor(page, 8, 0);
    lv_obj_set_style_pad_ver(page, 5, 0);
    lv_obj_set_style_pad_row(page, 6, 0);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    v->pages[TAB_STUDY] = page;

    /* Main Flashcard: 624x92 centered */
    v->study_card = lv_obj_create(page);
    ui_style_card(v->study_card, 16);
    lv_obj_set_size(v->study_card, 624, 92);
    lv_obj_set_style_pad_hor(v->study_card, 14, 0);
    lv_obj_set_style_pad_ver(v->study_card, 6, 0);
    lv_obj_remove_flag(v->study_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(v->study_card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(v->study_card, on_flashcard_tapped, LV_EVENT_CLICKED, NULL);

    /* Top-right floating progress badge inside card */
    v->study_prog_lbl = lv_label_create(v->study_card);
    lv_obj_add_flag(v->study_prog_lbl, LV_OBJ_FLAG_FLOATING);
    lv_obj_align(v->study_prog_lbl, LV_ALIGN_TOP_RIGHT, -2, 0);
    lv_obj_set_style_text_font(v->study_prog_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(v->study_prog_lbl, UI_COLOR(UI_COL_DIM), 0);
    lv_label_set_text(v->study_prog_lbl, "");

    /* Front State Container */
    v->study_front_box = lv_obj_create(v->study_card);
    ui_style_clear_container(v->study_front_box);
    lv_obj_set_size(v->study_front_box, 596, 80);
    lv_obj_center(v->study_front_box);
    lv_obj_set_flex_flow(v->study_front_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(v->study_front_box, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(v->study_front_box, 3, 0);
    lv_obj_add_flag(v->study_front_box, LV_OBJ_FLAG_EVENT_BUBBLE);

    v->study_front_word = lv_label_create(v->study_front_box);
    lv_obj_set_style_text_font(v->study_front_word, &lv_font_montserrat_22, 0);
    lv_obj_set_style_text_color(v->study_front_word, UI_COLOR(UI_COL_TEXT), 0);
    lv_label_set_text(v->study_front_word, "");

    v->study_front_sub = lv_label_create(v->study_front_box);
    lv_obj_set_style_text_font(v->study_front_sub, UI_FONT_14, 0);
    lv_obj_set_style_text_color(v->study_front_sub, UI_COLOR(UI_COL_MUTED), 0);
    lv_label_set_text(v->study_front_sub, "");

    v->study_front_hint = lv_label_create(v->study_front_box);
    lv_obj_set_style_text_font(v->study_front_hint, UI_FONT_14, 0);
    lv_obj_set_style_text_color(v->study_front_hint, UI_COLOR(UI_COL_DIM), 0);
    lv_label_set_text(v->study_front_hint, "轻点卡片查看中文释义");

    /* Revealed State Container */
    v->study_back_box = lv_obj_create(v->study_card);
    ui_style_clear_container(v->study_back_box);
    lv_obj_set_size(v->study_back_box, 596, 80);
    lv_obj_center(v->study_back_box);
    lv_obj_set_flex_flow(v->study_back_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(v->study_back_box, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_add_flag(v->study_back_box, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(v->study_back_box, LV_OBJ_FLAG_HIDDEN);

    /* Top row: English word + POS pill + phonetic (tap word header to copy entry) */
    lv_obj_t *top_row = lv_obj_create(v->study_back_box);
    ui_style_clear_container(top_row);
    lv_obj_set_size(top_row, 510, 24);
    lv_obj_set_flex_flow(top_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top_row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(top_row, 8, 0);
    lv_obj_add_flag(top_row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(top_row, on_study_word_copy_clicked, LV_EVENT_CLICKED, NULL);

    v->study_back_word = lv_label_create(top_row);
    lv_obj_set_style_text_font(v->study_back_word, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(v->study_back_word, UI_COLOR(UI_COL_TEXT), 0);
    lv_label_set_text(v->study_back_word, "");

    v->study_back_pos_pill = lv_obj_create(top_row);
    ui_style_clear_container(v->study_back_pos_pill);
    lv_obj_remove_flag(v->study_back_pos_pill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(v->study_back_pos_pill, LV_SIZE_CONTENT, 20);
    lv_obj_set_style_bg_color(v->study_back_pos_pill, UI_COLOR(UI_COL_TINT_INDIGO), 0);
    lv_obj_set_style_bg_opa(v->study_back_pos_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(v->study_back_pos_pill, 8, 0);
    lv_obj_set_style_pad_hor(v->study_back_pos_pill, 6, 0);
    v->study_back_pos_lbl = lv_label_create(v->study_back_pos_pill);
    lv_obj_set_style_text_font(v->study_back_pos_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(v->study_back_pos_lbl, UI_COLOR(UI_COL_PURPLE), 0);
    lv_obj_center(v->study_back_pos_lbl);

    v->study_back_phon = lv_label_create(top_row);
    lv_obj_set_style_text_font(v->study_back_phon, UI_FONT_14, 0);
    lv_obj_set_style_text_color(v->study_back_phon, UI_COLOR(UI_COL_MUTED), 0);
    lv_label_set_text(v->study_back_phon, "");

    /* Middle: Chinese meaning (&a7_font_cn_full_18, bright white) */
    v->study_back_meaning = lv_label_create(v->study_back_box);
    lv_obj_set_width(v->study_back_meaning, 592);
    lv_label_set_long_mode(v->study_back_meaning, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(v->study_back_meaning, &a7_font_cn_full_18, 0);
    lv_obj_set_style_text_color(v->study_back_meaning, UI_COLOR(UI_COL_TEXT), 0);
    lv_label_set_text(v->study_back_meaning, "");

    /* Bottom: Example sentence (UI_FONT_14, muted) */
    v->study_back_example = lv_label_create(v->study_back_box);
    lv_obj_set_width(v->study_back_example, 592);
    lv_label_set_long_mode(v->study_back_example, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(v->study_back_example, UI_FONT_14, 0);
    lv_obj_set_style_text_color(v->study_back_example, UI_COLOR(UI_COL_MUTED), 0);
    lv_label_set_text(v->study_back_example, "");

    /* Completed State Container */
    v->study_done_box = lv_obj_create(v->study_card);
    ui_style_clear_container(v->study_done_box);
    lv_obj_set_size(v->study_done_box, 596, 80);
    lv_obj_center(v->study_done_box);
    lv_obj_set_flex_flow(v->study_done_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(v->study_done_box, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(v->study_done_box, 6, 0);
    lv_obj_add_flag(v->study_done_box, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *done_title = lv_label_create(v->study_done_box);
    lv_label_set_text(done_title, "今日背词任务已全部完成！");
    lv_obj_set_style_text_font(done_title, &a7_font_cn_full_18, 0);
    lv_obj_set_style_text_color(done_title, UI_COLOR(UI_COL_GREEN), 0);

    v->study_done_sub = lv_label_create(v->study_done_box);
    lv_obj_set_style_text_font(v->study_done_sub, UI_FONT_14, 0);
    lv_obj_set_style_text_color(v->study_done_sub, UI_COLOR(UI_COL_MUTED), 0);
    lv_label_set_text(v->study_done_sub, "");

    /* Bottom Strip Container (h=34) */
    lv_obj_t *strip_wrap = lv_obj_create(page);
    ui_style_clear_container(strip_wrap);
    lv_obj_set_size(strip_wrap, 624, 34);

    /* Strip A: Pre-reveal (显示释义 + 新词+10) */
    v->row_pre_reveal = lv_obj_create(strip_wrap);
    ui_style_clear_container(v->row_pre_reveal);
    lv_obj_set_size(v->row_pre_reveal, 624, 34);
    lv_obj_set_flex_flow(v->row_pre_reveal, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(v->row_pre_reveal, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(v->row_pre_reveal, 8, 0);

    lv_obj_t *btn_rev = make_pill_btn(v->row_pre_reveal, "显示释义", UI_COL_PURPLE,
                                      34, 12, on_reveal_clicked, NULL, NULL);
    lv_obj_set_flex_grow(btn_rev, 3);

    lv_obj_t *btn_seed = make_pill_btn(v->row_pre_reveal, "新词+10", UI_COL_SURFACE_HI,
                                       34, 12, on_seed_more_clicked, NULL, NULL);
    lv_obj_set_flex_grow(btn_seed, 1);

    /* Strip B: 4 SM-2 Rating Pills (忘记 / 模糊 / 记得 / 秒懂) */
    v->row_ratings = lv_obj_create(strip_wrap);
    ui_style_clear_container(v->row_ratings);
    lv_obj_set_size(v->row_ratings, 624, 34);
    lv_obj_set_flex_flow(v->row_ratings, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(v->row_ratings, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(v->row_ratings, 8, 0);
    lv_obj_add_flag(v->row_ratings, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *b_again = make_pill_btn(v->row_ratings, "忘记 (1天)", UI_COL_RED,
                                      34, 12, on_grade_clicked,
                                      (void *)(intptr_t)A7_SRS_AGAIN, &v->lbl_grade_again);
    lv_obj_set_flex_grow(b_again, 1);

    lv_obj_t *b_hard = make_pill_btn(v->row_ratings, "模糊 (1天)", UI_COL_ORANGE,
                                     34, 12, on_grade_clicked,
                                     (void *)(intptr_t)A7_SRS_HARD, &v->lbl_grade_hard);
    lv_obj_set_flex_grow(b_hard, 1);

    lv_obj_t *b_good = make_pill_btn(v->row_ratings, "记得 (1天)", UI_COL_BLUE,
                                     34, 12, on_grade_clicked,
                                     (void *)(intptr_t)A7_SRS_GOOD, &v->lbl_grade_good);
    lv_obj_set_flex_grow(b_good, 1);

    lv_obj_t *b_easy = make_pill_btn(v->row_ratings, "秒懂 (2天)", UI_COL_GREEN,
                                     34, 12, on_grade_clicked,
                                     (void *)(intptr_t)A7_SRS_EASY, &v->lbl_grade_easy);
    lv_obj_set_flex_grow(b_easy, 1);

    /* Strip C: Done Actions */
    v->row_done_actions = lv_obj_create(strip_wrap);
    ui_style_clear_container(v->row_done_actions);
    lv_obj_set_size(v->row_done_actions, 624, 34);
    lv_obj_set_flex_flow(v->row_done_actions, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(v->row_done_actions, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(v->row_done_actions, 8, 0);
    lv_obj_add_flag(v->row_done_actions, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *d_seed = make_pill_btn(v->row_done_actions, "新词+10", UI_COL_PURPLE,
                                     34, 12, on_seed_more_clicked, NULL, NULL);
    lv_obj_set_flex_grow(d_seed, 2);

    lv_obj_t *d_sync = make_pill_btn(v->row_done_actions, "同步生词本", UI_COL_SURFACE_HI,
                                     34, 12, on_sync_notes_clicked, NULL, NULL);
    lv_obj_set_flex_grow(d_sync, 1);

    lv_obj_t *d_stat = make_pill_btn(v->row_done_actions, "查看统计", UI_COL_BLUE,
                                     34, 12, on_goto_stats_clicked, NULL, NULL);
    lv_obj_set_flex_grow(d_stat, 1);
}

static void build_tab_search(vocab_ctx_t *v, lv_obj_t *body) {
    lv_obj_t *page = lv_obj_create(body);
    ui_style_clear_container(page);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_set_size(page, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_hor(page, 8, 0);
    lv_obj_set_style_pad_ver(page, 5, 0);
    lv_obj_set_style_pad_row(page, 6, 0);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(page, LV_OBJ_FLAG_HIDDEN);
    v->pages[TAB_SEARCH] = page;

    /* Top Search Bar: 624x28 */
    lv_obj_t *bar = lv_obj_create(page);
    ui_style_clear_container(bar);
    lv_obj_set_size(bar, 624, 28);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(bar, 6, 0);

    lv_obj_t *btn_in = make_pill_btn(bar, "输入搜索", UI_COL_PURPLE,
                                     28, 10, on_open_search_ime, NULL, NULL);
    lv_obj_set_width(btn_in, 84);

    lv_obj_t *qbox = lv_obj_create(bar);
    ui_style_card(qbox, 10);
    lv_obj_set_height(qbox, 28);
    lv_obj_set_flex_grow(qbox, 1);
    lv_obj_set_style_pad_hor(qbox, 10, 0);
    lv_obj_remove_flag(qbox, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(qbox, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(qbox, on_open_search_ime, LV_EVENT_CLICKED, NULL);

    v->search_query_lbl = lv_label_create(qbox);
    lv_obj_set_style_text_font(v->search_query_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(v->search_query_lbl, UI_COLOR(UI_COL_MUTED), 0);
    lv_label_set_long_mode(v->search_query_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_width(v->search_query_lbl, 446);
    lv_obj_align(v->search_query_lbl, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t *btn_clr = make_pill_btn(bar, "清空", UI_COL_BTN_SEC,
                                      28, 10, on_clear_search_clicked, NULL, NULL);
    lv_obj_set_width(btn_clr, 56);

    /* Split Content Pane: 624x100 */
    lv_obj_t *split = lv_obj_create(page);
    ui_style_clear_container(split);
    lv_obj_set_size(split, 624, 100);
    lv_obj_set_flex_flow(split, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(split, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(split, 8, 0);

    /* Left Scrollable Match List: 244x100 */
    v->search_list = lv_obj_create(split);
    ui_style_card(v->search_list, 14);
    lv_obj_set_size(v->search_list, 244, 100);
    lv_obj_set_style_pad_all(v->search_list, 6, 0);
    lv_obj_set_style_pad_row(v->search_list, 4, 0);
    lv_obj_set_flex_flow(v->search_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(v->search_list, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(v->search_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(v->search_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(v->search_list, LV_SCROLLBAR_MODE_OFF);

    /* Right Full Meaning & 1-Tap Add Card: 372x100 */
    lv_obj_t *dcard = lv_obj_create(split);
    ui_style_card(dcard, 14);
    lv_obj_set_size(dcard, 372, 100);
    lv_obj_set_style_pad_hor(dcard, 10, 0);
    lv_obj_set_style_pad_ver(dcard, 7, 0);
    lv_obj_set_style_pad_row(dcard, 4, 0);
    lv_obj_set_flex_flow(dcard, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(dcard, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_remove_flag(dcard, LV_OBJ_FLAG_SCROLLABLE);

    /* Detail Header: word + POS + phonetic + 加入背诵 */
    lv_obj_t *dhdr = lv_obj_create(dcard);
    ui_style_clear_container(dhdr);
    lv_obj_set_size(dhdr, 352, 26);
    lv_obj_set_flex_flow(dhdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(dhdr, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(dhdr, 6, 0);

    v->detail_word_lbl = lv_label_create(dhdr);
    lv_obj_set_width(v->detail_word_lbl, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(v->detail_word_lbl, 150, 0);
    lv_label_set_long_mode(v->detail_word_lbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(v->detail_word_lbl, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(v->detail_word_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_label_set_text(v->detail_word_lbl, "");
    lv_obj_add_flag(v->detail_word_lbl, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(v->detail_word_lbl, on_detail_copy_clicked, LV_EVENT_CLICKED, NULL);

    v->detail_pos_pill = lv_obj_create(dhdr);
    ui_style_clear_container(v->detail_pos_pill);
    lv_obj_set_size(v->detail_pos_pill, LV_SIZE_CONTENT, 20);
    lv_obj_set_style_bg_color(v->detail_pos_pill, UI_COLOR(UI_COL_TINT_INDIGO), 0);
    lv_obj_set_style_bg_opa(v->detail_pos_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(v->detail_pos_pill, 8, 0);
    lv_obj_set_style_pad_hor(v->detail_pos_pill, 6, 0);
    v->detail_pos_lbl = lv_label_create(v->detail_pos_pill);
    lv_obj_set_style_text_font(v->detail_pos_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(v->detail_pos_lbl, UI_COLOR(UI_COL_PURPLE), 0);
    lv_obj_center(v->detail_pos_lbl);

    v->detail_phon_lbl = lv_label_create(dhdr);
    lv_obj_set_flex_grow(v->detail_phon_lbl, 1);
    lv_label_set_long_mode(v->detail_phon_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(v->detail_phon_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(v->detail_phon_lbl, UI_COLOR(UI_COL_MUTED), 0);
    lv_label_set_text(v->detail_phon_lbl, "");

    v->detail_copy_btn = make_pill_btn(dhdr, "复制", UI_COL_SURFACE_HI,
                                       24, 10, on_detail_copy_clicked, NULL, NULL);
    lv_obj_set_width(v->detail_copy_btn, 46);

    v->detail_add_btn = make_pill_btn(dhdr, "加入背诵", UI_COL_GREEN,
                                      24, 10, on_add_to_srs_clicked, NULL,
                                      &v->detail_add_lbl);
    lv_obj_set_width(v->detail_add_btn, 72);

    v->detail_meaning_lbl = lv_label_create(dcard);
    lv_obj_set_width(v->detail_meaning_lbl, 352);
    lv_label_set_long_mode(v->detail_meaning_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(v->detail_meaning_lbl, &a7_font_cn_full_18, 0);
    lv_obj_set_style_text_color(v->detail_meaning_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_label_set_text(v->detail_meaning_lbl, "");

    v->detail_example_lbl = lv_label_create(dcard);
    lv_obj_set_width(v->detail_example_lbl, 352);
    lv_label_set_long_mode(v->detail_example_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(v->detail_example_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(v->detail_example_lbl, UI_COLOR(UI_COL_MUTED), 0);
    lv_label_set_text(v->detail_example_lbl, "");
}

static lv_obj_t *make_metric_card(lv_obj_t *parent, const char *title,
                                  uint32_t accent_hex, lv_obj_t **out_val) {
    lv_obj_t *card = lv_obj_create(parent);
    ui_style_card(card, 14);
    lv_obj_set_height(card, 60);
    lv_obj_set_flex_grow(card, 1);
    lv_obj_set_style_pad_ver(card, 6, 0);
    lv_obj_set_style_pad_row(card, 2, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *val = lv_label_create(card);
    lv_label_set_text(val, "0");
    lv_obj_set_style_text_font(val, &lv_font_montserrat_22, 0);
    lv_obj_set_style_text_color(val, UI_COLOR(accent_hex), 0);

    lv_obj_t *lbl = lv_label_create(card);
    lv_label_set_text(lbl, title);
    lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(lbl, UI_COLOR(UI_COL_MUTED), 0);

    if (out_val) *out_val = val;
    return card;
}

static void build_tab_stats(vocab_ctx_t *v, lv_obj_t *body) {
    lv_obj_t *page = lv_obj_create(body);
    ui_style_clear_container(page);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_set_size(page, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_hor(page, 8, 0);
    lv_obj_set_style_pad_ver(page, 5, 0);
    lv_obj_set_style_pad_row(page, 6, 0);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(page, LV_OBJ_FLAG_HIDDEN);
    v->pages[TAB_STATS] = page;

    /* Row 1: 4 MIUIX Metric Cards (624x60) */
    lv_obj_t *m_row = lv_obj_create(page);
    ui_style_clear_container(m_row);
    lv_obj_set_size(m_row, 624, 60);
    lv_obj_set_flex_flow(m_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(m_row, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(m_row, 8, 0);

    (void)make_metric_card(m_row, "词库总数", UI_COL_BLUE, &v->stat_val_total);
    (void)make_metric_card(m_row, "今日待复习", UI_COL_ORANGE, &v->stat_val_due);
    (void)make_metric_card(m_row, "已掌握", UI_COL_GREEN, &v->stat_val_mastered);
    (void)make_metric_card(m_row, "连续打卡(天)", UI_COL_PURPLE, &v->stat_val_streak);

    /* Row 2: Mastery Progress Bar Card (624x28) */
    lv_obj_t *p_card = lv_obj_create(page);
    ui_style_card(p_card, 10);
    lv_obj_set_size(p_card, 624, 28);
    lv_obj_set_style_pad_hor(p_card, 12, 0);
    lv_obj_set_style_pad_column(p_card, 10, 0);
    lv_obj_set_flex_flow(p_card, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(p_card, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(p_card, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *p_lbl = lv_label_create(p_card);
    lv_label_set_text(p_lbl, "掌握进度");
    lv_obj_set_style_text_font(p_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(p_lbl, UI_COLOR(UI_COL_MUTED), 0);

    v->stat_bar = lv_bar_create(p_card);
    lv_obj_set_height(v->stat_bar, 10);
    lv_obj_set_flex_grow(v->stat_bar, 1);
    lv_bar_set_range(v->stat_bar, 0, 100);
    ui_style_bar(v->stat_bar, UI_COL_PURPLE, 5);

    v->stat_prog_lbl = lv_label_create(p_card);
    lv_label_set_text(v->stat_prog_lbl, "0/0 (0%)");
    lv_obj_set_style_text_font(v->stat_prog_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(v->stat_prog_lbl, UI_COLOR(UI_COL_TEXT), 0);

    /* Row 3: Action Buttons (624x34) */
    lv_obj_t *a_row = lv_obj_create(page);
    ui_style_clear_container(a_row);
    lv_obj_set_size(a_row, 624, 34);
    lv_obj_set_flex_flow(a_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(a_row, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(a_row, 10, 0);

    lv_obj_t *btn_more = make_pill_btn(a_row, "补充 10 个新词", UI_COL_PURPLE,
                                       34, 12, on_seed_more_clicked, NULL, NULL);
    lv_obj_set_flex_grow(btn_more, 1);

    lv_obj_t *btn_sync = make_pill_btn(a_row, "同步生词本", UI_COL_BLUE,
                                       34, 12, on_sync_notes_clicked, NULL, NULL);
    lv_obj_set_flex_grow(btn_sync, 1);
}

static void build_ui(vocab_ctx_t *v) {
    build_topbar_tabs(v);
    lv_obj_t *body = a7_app_content(v->app);
    build_tab_study(v, body);
    build_tab_search(v, body);
    build_tab_stats(v, body);
}

/* ---------------- Hardware Key Handler ---------------- */

static void on_app_key(a7_app_t *app, a7_key_event_t ev, void *ud) {
    vocab_ctx_t *v = (vocab_ctx_t *)ud;
    if (ev == A7_KEY_HOME_SHORT) {
        if (v->ime_modal) {
            a7_ime_close(v->ime_modal);
            v->ime_modal = NULL;
        } else {
            a7_app_quit(app);
        }
    }
}

/* ---------------- Entry Point ---------------- */

int main(int argc, char **argv) {
    vocab_tab_t init_tab = TAB_STUDY;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--tab") == 0 && i + 1 < argc) {
            if (strcmp(argv[i + 1], "search") == 0) init_tab = TAB_SEARCH;
            else if (strcmp(argv[i + 1], "stats") == 0) init_tab = TAB_STATS;
            i++;
        }
    }

    memset(&g_vocab, 0, sizeof(g_vocab));
    a7_srs_deck_init(&g_vocab.deck);
    (void)a7_dict_load_custom(NULL);

    g_vocab.today_day = a7_srs_today_day();
    bool loaded = a7_srs_load(NULL, &g_vocab.deck);
    bool dirty = false;

    /* Import any "生词" entries from Notes & Mistake Book */
    if (sync_vocab_from_notes(&g_vocab) > 0u) {
        dirty = true;
    }

    /* Auto-seed 15 core words on first launch / empty deck */
    if (g_vocab.deck.count == 0u) {
        if (a7_srs_seed_from_dict(&g_vocab.deck, VOCAB_INIT_SEED_COUNT,
                                  g_vocab.today_day) > 0u) {
            dirty = true;
        }
    }

    if (dirty || !loaded) {
        (void)a7_srs_save(NULL, &g_vocab.deck);
    }

    a7_app_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.app_id = "a7-vocab";
    cfg.title = "单词记忆";
    cfg.voice_raw_mode = false;
    cfg.idle_timeout_sec = 120;
    cfg.on_key = on_app_key;
    cfg.on_tick = NULL;
    cfg.user_data = &g_vocab;

    g_vocab.app = a7_app_init(&cfg);
    if (!g_vocab.app) {
        fprintf(stderr, "a7-vocab: a7_app_init failed\n");
        a7_dict_unload_custom();
        return 1;
    }

    build_ui(&g_vocab);
    reload_due_queue(&g_vocab);
    load_search_results(&g_vocab);
    refresh_all_views(&g_vocab);
    switch_tab(&g_vocab, init_tab);

    int rc = a7_app_run(g_vocab.app);

    if (g_vocab.ime_modal) {
        a7_ime_close(g_vocab.ime_modal);
        g_vocab.ime_modal = NULL;
    }
    a7_app_deinit(g_vocab.app);
    a7_dict_unload_custom();
    return rc;
}
