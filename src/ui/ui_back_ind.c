#include "ui/ui_back_ind.h"
#include "ui/ui_theme.h"

#define BACK_IND_W 30
#define BACK_IND_H 52

static lv_obj_t *s_pill = NULL;
static lv_obj_t *s_arrow = NULL;

void ui_back_ind_init(lv_obj_t *layer_top) {
    if (!layer_top) {
        return;
    }
    ui_back_ind_deinit();

    s_pill = lv_obj_create(layer_top);
    ui_style_clear_container(s_pill);
    lv_obj_remove_flag(s_pill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(s_pill, BACK_IND_W, BACK_IND_H);
    lv_obj_set_style_bg_color(s_pill, UI_COLOR(UI_COL_MODAL), 0);
    lv_obj_set_style_bg_opa(s_pill, 225, 0);
    lv_obj_set_style_radius(s_pill, 15, 0);
    lv_obj_set_style_border_width(s_pill, 1, 0);
    lv_obj_set_style_border_color(s_pill, UI_COLOR(UI_COL_BORDER), 0);
    lv_obj_add_flag(s_pill, LV_OBJ_FLAG_HIDDEN);

    s_arrow = lv_label_create(s_pill);
    lv_label_set_text(s_arrow, "←");
    lv_obj_set_style_text_font(s_arrow, UI_FONT_18, 0);
    lv_obj_set_style_text_color(s_arrow, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_center(s_arrow);
}

void ui_back_ind_deinit(void) {
    if (s_pill) {
        lv_obj_delete(s_pill);
        s_pill = NULL;
        s_arrow = NULL;
    }
}

void ui_back_ind_update(bool from_right, int32_t y, int32_t pull_px, bool ready) {
    if (!s_pill || !s_arrow) {
        return;
    }
    if (pull_px <= 0) {
        ui_back_ind_hide();
        return;
    }

    int32_t reach = pull_px / 2;
    if (reach > 26) reach = 26;
    if (reach < 6) reach = 6;

    int32_t py = y - BACK_IND_H / 2;
    if (py < 8) py = 8;
    if (py > UI_H - BACK_IND_H - 8) py = UI_H - BACK_IND_H - 8;

    int32_t px = from_right ? (UI_W - reach - 8) : (reach - BACK_IND_W + 8);
    lv_obj_set_pos(s_pill, px, py);
    lv_label_set_text(s_arrow, from_right ? "←" : "→");

    lv_obj_set_style_bg_color(s_pill, UI_COLOR(ready ? UI_COL_BLUE : UI_COL_MODAL), 0);
    lv_obj_set_style_border_color(s_pill, UI_COLOR(ready ? UI_COL_BLUE : UI_COL_BORDER), 0);

    lv_obj_remove_flag(s_pill, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_pill);
}

void ui_back_ind_hide(void) {
    if (s_pill) {
        lv_obj_add_flag(s_pill, LV_OBJ_FLAG_HIDDEN);
    }
}
