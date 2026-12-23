#ifndef A7_UI_THEME_H
#define A7_UI_THEME_H

#include "lvgl/lvgl.h"
#include "fonts/a7_fonts.h"

/* Display and shell layout geometry (640x172 ultra-wide strip) */
#define UI_W            640
#define UI_H            172
#define UI_TOPBAR_H     28
#define UI_CONTENT_H    144

/* MIUIX (Xiaomi HyperOS Dark) color tokens */
#define UI_COL_BG            0x000000u
#define UI_COL_TOPBAR        0x000000u
#define UI_COL_SURFACE       0x1C1C1Eu
#define UI_COL_SURFACE_HI    0x2C2C30u
#define UI_COL_SURFACE_ROW   0x252529u
#define UI_COL_MODAL         0x242428u
#define UI_COL_BORDER        0x2A2A2Eu
#define UI_COL_TRACK         0x2C2C30u
#define UI_COL_BTN_SEC       0x3A3A3Eu

/* Signature Mi Accents */
#define UI_COL_BLUE          0x3482FFu
#define UI_COL_GREEN         0x30D158u
#define UI_COL_ORANGE        0xFF9F0Au
#define UI_COL_RED           0xFF453Au
#define UI_COL_INDIGO        0x5E5CE6u
#define UI_COL_PURPLE        0xBF5AF2u

/* Subtle tinted pill backgrounds for topbar status indicators */
#define UI_COL_TINT_GREEN    0x132B1Au
#define UI_COL_TINT_INDIGO   0x1C1B38u
#define UI_COL_TINT_ORANGE   0x332005u

/* Typography */
#define UI_COL_TEXT          0xFFFFFFu
#define UI_COL_MUTED         0x8E8E93u
#define UI_COL_DIM           0x636366u

#define UI_COLOR(hex)        lv_color_hex((hex))

/* Fonts (HarmonyOS Sans SC + Montserrat fallback for LV_SYMBOL_*) */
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
    lv_obj_set_style_bg_color(obj, UI_COLOR(UI_COL_SURFACE), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(obj, UI_COLOR(UI_COL_SURFACE_HI), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(obj, 0, 0);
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

static inline void ui_style_bar(lv_obj_t *bar, uint32_t ind_hex, int32_t radius) {
    lv_obj_set_style_bg_color(bar, UI_COLOR(UI_COL_TRACK), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(bar, radius, LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar, UI_COLOR(ind_hex), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(bar, radius, LV_PART_INDICATOR);
}

#endif /* A7_UI_THEME_H */
