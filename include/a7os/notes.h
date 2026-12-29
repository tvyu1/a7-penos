#ifndef A7OS_NOTES_H
#define A7OS_NOTES_H

/*
 * A7-PenOS Notes & Mistake Book (错题与笔记) Storage API
 *
 * Pure C11, zero external dependencies, host unit-testable.
 * Stores each note as a UTF-8 JSON file under <dir>/<id>.json.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define A7OS_NOTES_DIR "/userdisk/a7os/notes"

typedef struct {
    char     id[48];          /* Unique ID, e.g. note_20261229_103015_001 */
    char     tag[24];         /* "错题" | "笔记" | "生词" */
    char     title[96];       /* Display title (auto-derived from front if empty) */
    char     front[1024];     /* Question / word / scanned text */
    char     back[2048];      /* Solution / AI explanation / translation */
    char     image_path[256]; /* Optional linked stitched scan PNG */
    uint64_t created_ms;      /* Unix epoch timestamp in milliseconds */
    bool     mastered;        /* Review mastery status */
} a7_note_t;

/* Save a note to <dir>/<id>.json (dir==NULL uses A7OS_NOTES_DIR).
 * Auto-generates note->id ("note_YYYYMMDD_HHMMSS_NNN") if empty,
 * fills created_ms if 0, defaults tag to "笔记" if empty, and derives title if empty. */
bool a7_notes_save(const char *dir, a7_note_t *note);

/* Load a note by ID from <dir>/<id>.json. */
bool a7_notes_load(const char *dir, const char *id, a7_note_t *out);

/* List notes sorted newest-first.
 * tag_filter: NULL, "", or "全部" returns all; "未掌握" returns !mastered;
 * otherwise matches note.tag exactly (e.g. "错题", "笔记", "生词"). */
size_t a7_notes_list(const char *dir,
                     const char *tag_filter,
                     a7_note_t *out,
                     size_t max_notes);

/* Delete <dir>/<id>.json. */
bool a7_notes_delete(const char *dir, const char *id);

/* Update mastered flag on an existing note. */
bool a7_notes_set_mastered(const char *dir, const char *id, bool mastered);

/* Import a scan study bundle JSON (from a7_study_payload_export) + optional AI answer
 * directly into the Notes & Mistake Book. */
bool a7_notes_import_study_bundle(const char *dir,
                                  const char *bundle_json_path,
                                  const char *tag,
                                  const char *ai_answer,
                                  a7_note_t *out);

#ifdef __cplusplus
}
#endif

#endif /* A7OS_NOTES_H */
