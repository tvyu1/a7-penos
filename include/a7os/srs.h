#ifndef A7OS_SRS_H
#define A7OS_SRS_H

/*
 * A7-PenOS SuperMemo SM-2 Spaced-Repetition Core (Pure C11)
 *
 * Strictly zero <ctype.h> dependency (uClibc-ng safe).
 * Provides atomic JSON deck persistence, SM-2 scheduling, daily streak tracking,
 * due-card ordering, and deterministic seeding from the built-in offline dictionary.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define A7OS_SRS_STATE_PATH "/userdisk/a7os/vocab_srs.json"
#define A7_SRS_MAX_CARDS    512u

typedef enum {
    A7_SRS_AGAIN = 1,
    A7_SRS_HARD  = 3,
    A7_SRS_GOOD  = 4,
    A7_SRS_EASY  = 5
} a7_srs_grade_t;

typedef struct {
    char     word[64];
    float    ease;
    int      interval_days;
    int      reps;
    int      lapses;
    uint64_t due_day;
    uint64_t last_review_day;
} a7_srs_card_t;

typedef struct {
    a7_srs_card_t cards[A7_SRS_MAX_CARDS];
    size_t        count;
    uint32_t      total_reviews;
    uint32_t      today_reviews;
    uint64_t      last_study_day;
    uint32_t      streak_days;
} a7_srs_deck_t;

/* Reset a deck to empty initial state. */
void a7_srs_deck_init(a7_srs_deck_t *deck);

/* Current UTC+8 day index (time(NULL) + 8*3600) / 86400, clamped >= 1. */
uint64_t a7_srs_today_day(void);

/* Load deck state from JSON file (path==NULL uses A7OS_SRS_STATE_PATH). */
bool a7_srs_load(const char *path, a7_srs_deck_t *deck);

/* Atomically persist deck state to JSON (.tmp + fsync + rename; creates parent dirs). */
bool a7_srs_save(const char *path, const a7_srs_deck_t *deck);

/* Case-insensitive lookup; adds a new due card if missing and capacity permits. */
a7_srs_card_t *a7_srs_find_or_add(a7_srs_deck_t *deck,
                                  const char *word,
                                  uint64_t today_day);

/* Apply one SuperMemo SM-2 review to `card` on `today_day`.
 * `deck` may be NULL for side-effect-free interval preview on a temporary card copy. */
void a7_srs_review(a7_srs_deck_t *deck,
                   a7_srs_card_t *card,
                   a7_srs_grade_t grade,
                   uint64_t today_day);

/* Collect indices of cards due on or before `today_day` (most overdue first). */
size_t a7_srs_get_due_indices(const a7_srs_deck_t *deck,
                              uint64_t today_day,
                              size_t *out_idx,
                              size_t cap);

/* Compute deck summary counts (mastered: reps >= 3 && interval_days >= 14). */
void a7_srs_stats(const a7_srs_deck_t *deck,
                  uint64_t today_day,
                  size_t *out_total,
                  size_t *out_due,
                  size_t *out_mastered);

/* Seed up to `target_new` unseen words from built-in offline dictionary. */
size_t a7_srs_seed_from_dict(a7_srs_deck_t *deck,
                             size_t target_new,
                             uint64_t today_day);

#ifdef __cplusplus
}
#endif

#endif /* A7OS_SRS_H */
