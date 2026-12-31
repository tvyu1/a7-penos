/*
 * Host Headless LVGL 9.2.2 Shim for Offline 640x172 Pixel-Exact UI Verification
 *
 * Lets unmodified A7-PenOS first-party apps (a7-study, a7-notes, a7-calc,
 * a7-clock, a7-reader) compile and run on x86_64 host, rendering real RGB565
 * LVGL frames and saving PNG screenshots via LVGL's built-in lodepng.
 *
 * Usage:
 *   A7_PREVIEW_OUT=/path/to/shot.png ./build/host/preview_a7_study
 *   (Automatically captures initial screen + every topbar_center tab click!)
 */
#include "a7os/app.h"
#include "a7os/ai.h"
#include "a7os/asr.h"
#include "a7os/audio.h"
#include "a7os/ocr.h"
#include "a7os/scanner.h"
#include "lvgl/src/libs/lodepng/lodepng.h"
#include "ui/ui_theme.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---------------- Offscreen 640x172 RGB565 Framebuffer ---------------- */

static uint16_t g_fb[UI_W * UI_H];
static uint32_t g_fake_ms = 1000;

static uint32_t host_tick_cb(void) {
    return g_fake_ms;
}

static void host_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map) {
    (void)area;
    (void)px_map;
    lv_display_flush_ready(disp);
}

static bool save_fb_png(const char *path) {
    if (!path || !path[0]) return false;
    uint8_t *rgb = (uint8_t *)malloc((size_t)UI_W * UI_H * 3u);
    if (!rgb) return false;
    for (int i = 0; i < UI_W * UI_H; i++) {
        uint16_t p = g_fb[i];
        uint8_t r = (uint8_t)(((p >> 11) & 0x1Fu) * 255u / 31u);
        uint8_t g = (uint8_t)(((p >> 5)  & 0x3Fu) * 255u / 63u);
        uint8_t b = (uint8_t)(( p        & 0x1Fu) * 255u / 31u);
        rgb[i * 3 + 0] = r;
        rgb[i * 3 + 1] = g;
        rgb[i * 3 + 2] = b;
    }
    unsigned char *png = NULL;
    size_t png_sz = 0;
    unsigned err = lodepng_encode24(&png, &png_sz, rgb, UI_W, UI_H);
    free(rgb);
    if (err != 0 || !png) {
        fprintf(stderr, "[HOST-PREVIEW] lodepng err=%u for %s\n", err, path);
        return false;
    }
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        lv_free(png);
        fprintf(stderr, "[HOST-PREVIEW] fopen failed for %s\n", path);
        return false;
    }
    bool ok = (fwrite(png, 1, png_sz, fp) == png_sz);
    fclose(fp);
    lv_free(png);
    fprintf(stderr, "[HOST-PREVIEW] saved %s (%dx%d, %uB)\n", path, UI_W, UI_H, (unsigned)png_sz);
    return ok;
}

/* Host font fallback stubs (use compiled-in full GB2312 CJK + Montserrat fonts) */
extern const lv_font_t a7_font_cn_full_18;
static bool stub_ft_dsc(const lv_font_t *f, lv_font_glyph_dsc_t *d, uint32_t c, uint32_t cn) {
    (void)f; (void)d; (void)c; (void)cn;
    return false;
}
static const void *stub_ft_bmp(lv_font_glyph_dsc_t *d, lv_draw_buf_t *b) {
    (void)d; (void)b;
    return NULL;
}
const lv_font_t a7_font_ft_14 = {
    .get_glyph_dsc = stub_ft_dsc,
    .get_glyph_bitmap = stub_ft_bmp,
    .line_height = 17,
    .base_line = 4,
    .fallback = &lv_font_montserrat_14,
};
const lv_font_t a7_font_ft_18 = {
    .get_glyph_dsc = stub_ft_dsc,
    .get_glyph_bitmap = stub_ft_bmp,
    .line_height = 22,
    .base_line = 5,
    .fallback = &lv_font_montserrat_18,
};

/* ---------------- liba7app Host Runtime Implementation ---------------- */

struct a7_app {
    a7_app_config_t cfg;
    lv_obj_t       *topbar;
    lv_obj_t       *topbar_center;
    lv_obj_t       *status_pill;
    lv_obj_t       *status_lbl;
    lv_obj_t       *content;
    bool            running;
};

uint64_t a7_app_now_ms(void) {
    return (uint64_t)g_fake_ms;
}

a7_app_t *a7_app_init(const a7_app_config_t *cfg) {
    a7_app_t *app = (a7_app_t *)calloc(1, sizeof(*app));
    if (!app) return NULL;
    if (cfg) app->cfg = *cfg;

    lv_init();
    lv_tick_set_cb(host_tick_cb);

    lv_display_t *disp = lv_display_create(UI_W, UI_H);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(disp, host_flush_cb);
    lv_display_set_buffers(disp, g_fb, NULL, sizeof(g_fb), LV_DISPLAY_RENDER_MODE_DIRECT);

    lv_obj_t *scr = lv_screen_active();
    ui_style_clear_container(scr);
    lv_obj_set_style_bg_color(scr, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(scr, UI_FONT_14, 0);
    lv_obj_set_style_text_color(scr, UI_COLOR(UI_COL_TEXT), 0);

    /* Pixel-exact replica of real a7_app_runtime.c 28px MIUIX topbar */
    app->topbar = lv_obj_create(scr);
    ui_style_clear_container(app->topbar);
    lv_obj_set_pos(app->topbar, 0, 0);
    lv_obj_set_size(app->topbar, UI_W, UI_TOPBAR_H);
    lv_obj_set_style_bg_color(app->topbar, UI_COLOR(UI_COL_TOPBAR), 0);
    lv_obj_set_style_bg_opa(app->topbar, LV_OPA_COVER, 0);

    lv_obj_t *left = lv_obj_create(app->topbar);
    ui_style_clear_container(left);
    lv_obj_set_size(left, 200, UI_TOPBAR_H);
    lv_obj_align(left, LV_ALIGN_LEFT_MID, 8, 0);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(left, 8, 0);

    lv_obj_t *back_btn = lv_button_create(left);
    lv_obj_set_size(back_btn, 64, 22);
    ui_style_button(back_btn, UI_COL_MODAL, UI_COL_TEXT, 11);
    lv_obj_t *back_lbl = lv_label_create(back_btn);
    lv_label_set_text(back_lbl, "← 返回");
    lv_obj_set_style_text_font(back_lbl, UI_FONT_14, 0);
    lv_obj_center(back_lbl);

    lv_obj_t *title_lbl = lv_label_create(left);
    lv_label_set_text(title_lbl, (app->cfg.title && app->cfg.title[0]) ? app->cfg.title : "应用");
    lv_obj_set_style_text_font(title_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(title_lbl, UI_COLOR(UI_COL_TEXT), 0);

    app->topbar_center = lv_obj_create(app->topbar);
    ui_style_clear_container(app->topbar_center);
    lv_obj_set_size(app->topbar_center, 200, UI_TOPBAR_H);
    lv_obj_align(app->topbar_center, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_flex_flow(app->topbar_center, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(app->topbar_center, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(app->topbar_center, 6, 0);

    app->status_pill = lv_obj_create(app->topbar);
    ui_style_clear_container(app->status_pill);
    lv_obj_set_size(app->status_pill, LV_SIZE_CONTENT, 20);
    lv_obj_align(app->status_pill, LV_ALIGN_RIGHT_MID, -8, 0);
    lv_obj_set_style_bg_color(app->status_pill, UI_COLOR(UI_COL_SURFACE), 0);
    lv_obj_set_style_bg_opa(app->status_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(app->status_pill, 10, 0);
    lv_obj_set_style_pad_hor(app->status_pill, 8, 0);
    app->status_lbl = lv_label_create(app->status_pill);
    lv_label_set_text(app->status_lbl, "就绪");
    lv_obj_set_style_text_font(app->status_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(app->status_lbl, UI_COLOR(UI_COL_GREEN), 0);
    lv_obj_center(app->status_lbl);

    app->content = lv_obj_create(scr);
    ui_style_clear_container(app->content);
    lv_obj_set_pos(app->content, 0, UI_TOPBAR_H);
    lv_obj_set_size(app->content, UI_W, UI_CONTENT_H);
    lv_obj_set_style_bg_color(app->content, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(app->content, LV_OPA_COVER, 0);

    return app;
}

static void pump_frames(a7_app_t *app, int count) {
    for (int i = 0; i < count; i++) {
        g_fake_ms += 40;
        if (app->cfg.on_tick) app->cfg.on_tick(app, g_fake_ms, app->cfg.user_data);
        lv_timer_handler();
        lv_refr_now(NULL);
    }
}

int a7_app_run(a7_app_t *app) {
    if (!app) return 1;
    const char *out_base = getenv("A7_PREVIEW_OUT");
    if (!out_base || !out_base[0]) out_base = "/tmp/a7_preview.png";

    pump_frames(app, 4);
    save_fb_png(out_base);

    /* Automatically click every additional tab button inside topbar_center to capture all views! */
    uint32_t nch = lv_obj_get_child_count(app->topbar_center);
    if (nch > 1) {
        char base_no_ext[512];
        snprintf(base_no_ext, sizeof(base_no_ext), "%s", out_base);
        size_t bl = strlen(base_no_ext);
        if (bl > 4 && strcmp(base_no_ext + bl - 4, ".png") == 0) {
            base_no_ext[bl - 4] = '\0';
        }
        for (uint32_t i = 1; i < nch && i < 6; i++) {
            lv_obj_t *ch = lv_obj_get_child(app->topbar_center, (int32_t)i);
            if (!ch || !lv_obj_has_flag(ch, LV_OBJ_FLAG_CLICKABLE)) continue;
            lv_obj_send_event(ch, LV_EVENT_CLICKED, NULL);
            pump_frames(app, 3);
            char tab_path[560];
            snprintf(tab_path, sizeof(tab_path), "%s_tab%u.png", base_no_ext, (unsigned)i);
            save_fb_png(tab_path);
        }
    }
    return 0;
}

void a7_app_quit(a7_app_t *app) { if (app) app->running = false; }
void a7_app_deinit(a7_app_t *app) { free(app); }
lv_obj_t *a7_app_content(a7_app_t *app) { return app ? app->content : NULL; }
lv_obj_t *a7_app_topbar_center(a7_app_t *app) { return app ? app->topbar_center : NULL; }
void a7_app_set_status(a7_app_t *app, const char *text, uint32_t color_hex) {
    if (!app || !app->status_lbl) return;
    lv_label_set_text(app->status_lbl, text ? text : "");
    lv_obj_set_style_text_color(app->status_lbl, UI_COLOR(color_hex), 0);
}
void a7_app_toast(a7_app_t *app, const char *text, uint32_t duration_ms) {
    (void)app; (void)text; (void)duration_ms;
}
void a7_app_open_shade(a7_app_t *app, bool animate) { (void)app; (void)animate; }
void a7_app_close_shade(a7_app_t *app, bool animate) { (void)app; (void)animate; }
bool a7_app_is_scan_pressed(const a7_app_t *app) { (void)app; return false; }
bool a7_app_is_voice_pressed(const a7_app_t *app) { (void)app; return false; }
bool a7_app_capture_screenshot(a7_app_t *app, const char *ppm_path) { (void)app; (void)ppm_path; return false; }

/* ---------------- Hardware HAL Stubs for Headless Host ---------------- */

a7_ocr_t *a7_ocr_init(const a7_ocr_config_t *cfg) { (void)cfg; return NULL; }
void a7_ocr_deinit(a7_ocr_t *ocr) { (void)ocr; }
bool a7_ocr_is_npu_ready(const a7_ocr_t *ocr) { (void)ocr; return true; }
const char *a7_ocr_last_error(const a7_ocr_t *ocr) { (void)ocr; return ""; }
void a7_ocr_set_options(a7_ocr_t *ocr, bool multi_line, bool math_mode, a7_ocr_format_t format) {
    (void)ocr; (void)multi_line; (void)math_mode; (void)format;
}
void a7_ocr_set_ten_line(a7_ocr_t *ocr, bool ten_line) { (void)ocr; (void)ten_line; }
void ui_anim_bind_press_feedback(lv_obj_t *obj) { (void)obj; }
bool a7_ocr_config_load(const char *path, a7_ocr_config_t *out) {
    (void)path; a7_ocr_config_defaults(out); return true;
}
bool a7_ocr_config_save(const char *path, const a7_ocr_config_t *cfg) { (void)path; (void)cfg; return true; }
bool a7_ocr_config_ensure_template(const char *path) { (void)path; return true; }
bool a7_ocr_recognize_y8(a7_ocr_t *ocr, const uint8_t *y8, uint32_t w, uint32_t h, uint32_t s, a7_ocr_result_t *out) {
    (void)ocr; (void)y8; (void)w; (void)h; (void)s; (void)out; return false;
}
bool a7_ocr_scan_begin(a7_ocr_t *ocr, uint32_t w, uint32_t h, bool right_hand) {
    (void)ocr; (void)w; (void)h; (void)right_hand; return false;
}
int  a7_ocr_scan_push_y8(a7_ocr_t *ocr, const uint8_t *y8, uint32_t s) { (void)ocr; (void)y8; (void)s; return -1; }
bool a7_ocr_scan_finish(a7_ocr_t *ocr, a7_ocr_result_t *out) { (void)ocr; (void)out; return false; }
bool a7_ocr_take_last_stitched_y8(a7_ocr_t *ocr, uint8_t **g, uint32_t *w, uint32_t *h) {
    (void)ocr; (void)g; (void)w; (void)h; return false;
}
size_t a7_ocr_get_last_row_boxes(const a7_ocr_t *ocr, a7_ocr_row_box_t *b, size_t m) {
    (void)ocr; (void)b; (void)m; return 0;
}

bool a7_asr_config_load(const char *path, a7_asr_config_t *out) {
    (void)path; a7_asr_config_defaults(out); return true;
}
bool a7_asr_config_ensure_template(const char *path) { (void)path; return true; }
bool a7_asr_recognize_wav(const a7_asr_config_t *cfg, const char *wav_path, a7_asr_result_t *out) {
    (void)cfg; (void)wav_path; (void)out; return false;
}

bool a7_ai_config_load(const char *path, a7_ai_config_t *out) {
    (void)path; a7_ai_config_defaults(out);
    snprintf(out->model, sizeof(out->model), "gpt-4o-mini");
    snprintf(out->base_url, sizeof(out->base_url), "https://api.openai.com/v1");
    snprintf(out->api_key, sizeof(out->api_key), "sk-demo-preview-key-1234");
    return true;
}
bool a7_ai_config_save(const char *path, const a7_ai_config_t *cfg) { (void)path; (void)cfg; return true; }
bool a7_ai_config_ensure_template(const char *path) { (void)path; return true; }
bool a7_ai_chat_complete(const a7_ai_config_t *c, const a7_ai_request_t *r, a7_ai_stream_cb cb, void *ud, a7_ai_result_t *o) {
    (void)c; (void)r; (void)cb; (void)ud; (void)o; return false;
}
bool a7_ai_ask(const a7_ai_config_t *c, const char *s, const char *u, const char *img, a7_ai_stream_cb cb, void *ud, a7_ai_result_t *o) {
    (void)c; (void)s; (void)u; (void)img; (void)cb; (void)ud; (void)o; return false;
}
bool a7_ai_list_models(const a7_ai_config_t *c, a7_ai_model_list_t *o) { (void)c; (void)o; return false; }
bool a7_ai_tts_to_file(const a7_ai_config_t *c, const char *t, const char *v, const char *f, const char *p, char *e, size_t es) {
    (void)c; (void)t; (void)v; (void)f; (void)p; (void)e; (void)es; return false;
}
bool a7_ai_deepseek_ocr(const a7_ai_config_t *c, const char *p, const char *pu, a7_ai_ocr_result_t *o) {
    (void)c; (void)p; (void)pu; (void)o; return false;
}
bool a7_ai_deepseek_asr(const a7_ai_config_t *c, const char *p, a7_ai_asr_result_t *o) {
    (void)c; (void)p; (void)o; return false;
}
bool a7_ai_deepseek_balance(const a7_ai_config_t *c, a7_ai_balance_t *o) {
    (void)c; (void)o; return false;
}
bool a7_ai_ask_study_bundle(const a7_ai_config_t *c, const char *b, const char *q, bool inc, a7_ai_stream_cb cb, void *ud, a7_ai_result_t *o) {
    (void)c; (void)b; (void)q; (void)inc; (void)cb; (void)ud; (void)o; return false;
}
a7_ai_chat_t *a7_ai_chat_create(const a7_ai_config_t *c, const char *s) { (void)c; (void)s; return NULL; }
void a7_ai_chat_destroy(a7_ai_chat_t *c) { (void)c; }
void a7_ai_chat_clear(a7_ai_chat_t *c) { (void)c; }
void a7_ai_chat_set_system(a7_ai_chat_t *c, const char *s) { (void)c; (void)s; }
void a7_ai_chat_set_max_turns(a7_ai_chat_t *c, size_t m) { (void)c; (void)m; }
size_t a7_ai_chat_turn_count(const a7_ai_chat_t *c) { (void)c; return 0; }
bool a7_ai_chat_send(a7_ai_chat_t *c, const char *u, const char *img, a7_ai_stream_cb cb, void *ud, a7_ai_result_t *o) {
    (void)c; (void)u; (void)img; (void)cb; (void)ud; (void)o; return false;
}
