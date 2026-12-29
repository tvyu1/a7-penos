#ifndef A7OS_IME_H
#define A7OS_IME_H

/*
 * A7-PenOS Shared LVGL Soft Keyboard Modal (640x172)
 *
 * Pure C11, zero <ctype.h> dependency, safe for both a7-shell and liba7app apps.
 * Supports lowercase, uppercase, and symbol/URL modes, password masking,
 * UTF-8 safe editing, and live text injection from pen-tip OCR / voice ASR.
 */

#include <stdbool.h>
#include <stddef.h>
#include "lvgl/lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*a7_ime_done_cb_t)(bool confirmed, const char *text, void *ud);

typedef struct {
    const char      *title;
    const char      *initial_text;
    const char      *placeholder;
    size_t           max_len;
    bool             password_mode;
    a7_ime_done_cb_t on_done;
    void            *user_data;
} a7_ime_opts_t;

/* Create a full-screen 640x172 soft keyboard overlay on `parent` (or lv_layer_top() if NULL). */
lv_obj_t *a7_ime_open(lv_obj_t *parent, const a7_ime_opts_t *opts);

/* Programmatically close and destroy an open keyboard modal without invoking on_done. */
void a7_ime_close(lv_obj_t *ime_modal);

/* Append UTF-8 text (e.g. from OCR scan or ASR dictation) directly into the open keyboard. */
void a7_ime_append_text(lv_obj_t *ime_modal, const char *utf8);

#ifdef __cplusplus
}
#endif

#endif /* A7OS_IME_H */
