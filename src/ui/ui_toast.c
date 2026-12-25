#include "ui/ui_toast.h"
#include "ui/ui_anim.h"
#include "ui/ui_theme.h"

#include <stddef.h>

#define TOAST_HIDDEN_Y (-34)
#define TOAST_SHOWN_Y  6

static lv_obj_t *s_pill = NULL;
static lv_obj_t *s_lbl = NULL;
static lv_timer_t *s_timer = NULL;

static void on_hide_done(lv_obj_t *obj, void *ud) {
    (void)ud;
    if (obj) {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

static void on_toast_timeout(lv_timer_t *t) {
    (void)t;
    if (s_timer) {
        lv_timer_delete(s_timer);
        s_timer = NULL;
    }
    if (s_pill) {
        ui_anim_slide_y(s_pill, lv_obj_get_y(s_pill), TOAST_HIDDEN_Y,
                        160, false, on_hide_done, NULL);
    }
}

void ui_toast_init(lv_obj_t *parent) {
    ui_toast_deinit();
    if (!parent) {
        return;
    }

    s_pill = lv_obj_create(parent);
    ui_style_clear_container(s_pill);
    lv_obj_set_size(s_pill, LV_SIZE_CONTENT, 28);
    lv_obj_set_style_max_width(s_pill, 460, 0);
    lv_obj_set_style_bg_color(s_pill, UI_COLOR(UI_COL_MODAL), 0);
    lv_obj_set_style_bg_opa(s_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_pill, UI_COLOR(UI_COL_BTN_SEC), 0);
    lv_obj_set_style_border_width(s_pill, 1, 0);
    lv_obj_set_style_radius(s_pill, 14, 0);
    lv_obj_set_style_pad_hor(s_pill, 14, 0);
    lv_obj_set_style_pad_ver(s_pill, 4, 0);
    lv_obj_remove_flag(s_pill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(s_pill, LV_ALIGN_TOP_MID, 0, TOAST_HIDDEN_Y);
    lv_obj_add_flag(s_pill, LV_OBJ_FLAG_HIDDEN);

    s_lbl = lv_label_create(s_pill);
    lv_label_set_text(s_lbl, "");
    lv_obj_set_style_text_font(s_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_center(s_lbl);
}

void ui_toast_deinit(void) {
    if (s_timer) {
        lv_timer_delete(s_timer);
        s_timer = NULL;
    }
    s_pill = NULL;
    s_lbl = NULL;
}

void ui_toast_show(const char *text, uint32_t duration_ms) {
    if (!s_pill || !s_lbl || !text || text[0] == '\0') {
        return;
    }
    if (duration_ms < 600) {
        duration_ms = 2200;
    }
    if (duration_ms > 8000) {
        duration_ms = 8000;
    }

    lv_label_set_text(s_lbl, text);
    lv_obj_remove_flag(s_pill, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_pill);
    lv_obj_align(s_pill, LV_ALIGN_TOP_MID, 0, TOAST_HIDDEN_Y);
    ui_anim_slide_y(s_pill, TOAST_HIDDEN_Y, TOAST_SHOWN_Y, 180, true, NULL, NULL);

    if (s_timer) {
        lv_timer_delete(s_timer);
        s_timer = NULL;
    }
    s_timer = lv_timer_create(on_toast_timeout, duration_ms, NULL);
    if (s_timer) {
        lv_timer_set_repeat_count(s_timer, 1);
    }
}
