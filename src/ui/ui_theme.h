#ifndef A7_UI_THEME_H
#define A7_UI_THEME_H

#include "lvgl/lvgl.h"
#include "fonts/a7_fonts.h"

/* Display and shell layout geometry (640x172 horizontal strip) */
#define UI_W            640
#define UI_H            172
#define UI_TOPBAR_H     26
#define UI_CONTENT_H    146

/* Dark modern slate color palette */
#define UI_COL_BG            0x0B1220u
#define UI_COL_TOPBAR        0x111A2Eu
#define UI_COL_TOPBAR_BORDER 0x24324Au
#define UI_COL_CARD          0x162238u
#define UI_COL_CARD_PRESSED  0x223352u
#define UI_COL_CARD_BORDER   0x293B5Au
#define UI_COL_SURFACE       0x0F172Au
#define UI_COL_TRACK         0x1E293Bu

#define UI_COL_CYAN          0x38BDF8u
#define UI_COL_GREEN         0x22C55Eu
#define UI_COL_AMBER         0xF59E0Bu
#define UI_COL_ROSE          0xF43F5Eu
#define UI_COL_PURPLE        0xA78BFAu
#define UI_COL_BLUE          0x2563EBu
#define UI_COL_SLATE         0x334155u
#define UI_COL_SLATE_DARK    0x1E293Bu

#define UI_COL_TEXT          0xF8FAFCu
#define UI_COL_TEXT_DIM      0x94A3B8u
#define UI_COL_TEXT_MUTED    0x64748Bu

#define UI_COLOR(hex)        lv_color_hex((hex))

/* Fonts */
#define UI_FONT_14           (&a7_font_cn_14)
#define UI_FONT_18           (&a7_font_cn_18)

static inline void ui_style_clear_container(lv_obj_t *obj) {
    lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_outline_width(obj, 0, 0);
    lv_obj_set_style_shadow_width(obj, 0, 0);
    lv_obj_set_style_radius(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
}

static inline void ui_style_card(lv_obj_t *obj, int32_t radius) {
    lv_obj_set_style_bg_color(obj, UI_COLOR(UI_COL_CARD), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(obj, UI_COLOR(UI_COL_CARD_PRESSED), LV_STATE_PRESSED);
    lv_obj_set_style_border_color(obj, UI_COLOR(UI_COL_CARD_BORDER), 0);
    lv_obj_set_style_border_width(obj, 1, 0);
    lv_obj_set_style_outline_width(obj, 0, 0);
    lv_obj_set_style_shadow_width(obj, 0, 0);
    lv_obj_set_style_radius(obj, radius, 0);
}

static inline void ui_style_button(lv_obj_t *btn, uint32_t bg_hex,
                                   uint32_t text_hex, int32_t radius) {
    lv_obj_set_style_bg_color(btn, UI_COLOR(bg_hex), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_80, LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(btn, LV_OPA_40, LV_STATE_DISABLED);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_outline_width(btn, 0, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_radius(btn, radius, 0);
    lv_obj_set_style_text_color(btn, UI_COLOR(text_hex), 0);
    lv_obj_set_style_text_font(btn, UI_FONT_14, 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
}

static inline void ui_style_bar(lv_obj_t *bar, uint32_t ind_hex) {
    lv_obj_set_style_bg_color(bar, UI_COLOR(UI_COL_TRACK), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(bar, 4, LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar, UI_COLOR(ind_hex), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(bar, 4, LV_PART_INDICATOR);
}

#endif /* A7_UI_THEME_H */
