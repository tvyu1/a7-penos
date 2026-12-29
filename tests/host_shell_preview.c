/*
 * Host Headless LVGL 9.2.2 Shell Preview Renderer (640x172 RGB565 -> PNG)
 *
 * Renders REAL a7-shell UI modules on x86_64 host with realistic mock hardware:
 *  - Home launcher (with all 5 new first-party apps + system cards)
 *  - Settings Center (all 5 category tabs!)
 *  - Global Soft Keyboard / IME modal (lowercase + symbols mode)
 */
#include "a7os/ime.h"
#include "a7os/system.h"
#include "lvgl/lvgl.h"
#include "lvgl/src/libs/lodepng/lodepng.h"
#include "ui/ui_anim.h"
#include "ui/ui_lockscreen.h"
#include "ui/ui_manager.h"
#include "ui/ui_perf_overlay.h"
#include "ui/ui_theme.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t g_fb[UI_W * UI_H];
static uint32_t g_fake_ms = 1000;

static uint32_t host_tick_cb(void) { return g_fake_ms; }
static void host_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map) {
    (void)area; (void)px_map;
    lv_display_flush_ready(disp);
}

static void save_png(const char *dir, const char *name) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    uint8_t *rgb = (uint8_t *)malloc((size_t)UI_W * UI_H * 3u);
    if (!rgb) return;
    for (int i = 0; i < UI_W * UI_H; i++) {
        uint16_t p = g_fb[i];
        rgb[i * 3 + 0] = (uint8_t)(((p >> 11) & 0x1Fu) * 255u / 31u);
        rgb[i * 3 + 1] = (uint8_t)(((p >> 5)  & 0x3Fu) * 255u / 63u);
        rgb[i * 3 + 2] = (uint8_t)(( p        & 0x1Fu) * 255u / 31u);
    }
    unsigned char *png = NULL;
    size_t png_sz = 0;
    unsigned err = lodepng_encode24(&png, &png_sz, rgb, UI_W, UI_H);
    free(rgb);
    bool ok = false;
    if (err == 0 && png) {
        FILE *fp = fopen(path, "wb");
        if (fp) {
            ok = (fwrite(png, 1, png_sz, fp) == png_sz);
            fclose(fp);
        }
        lv_free(png);
    }
    fprintf(stderr, "[SHELL-PREVIEW] %s -> %s\n", path, ok ? "OK" : "ERR");
}

static void pump(int n) {
    for (int i = 0; i < n; i++) {
        g_fake_ms += 40;
        lv_timer_handler();
        lv_refr_now(NULL);
    }
}

/* Host font fallback stubs */
extern const lv_font_t a7_font_cn_full_18;
static bool stub_ft_dsc(const lv_font_t *f, lv_font_glyph_dsc_t *d, uint32_t c, uint32_t cn) {
    (void)f; (void)d; (void)c; (void)cn; return false;
}
static const void *stub_ft_bmp(lv_font_glyph_dsc_t *d, lv_draw_buf_t *b) {
    (void)d; (void)b; return NULL;
}
const lv_font_t a7_font_ft_14 = { .get_glyph_dsc = stub_ft_dsc, .get_glyph_bitmap = stub_ft_bmp, .line_height = 17, .base_line = 4, .fallback = &lv_font_montserrat_14 };
const lv_font_t a7_font_ft_18 = { .get_glyph_dsc = stub_ft_dsc, .get_glyph_bitmap = stub_ft_bmp, .line_height = 22, .base_line = 5, .fallback = &lv_font_montserrat_18 };

/* Minimal host stubs for a7-shell UI dependencies */
static a7_ui_ctx_t g_ctx;
a7_ui_ctx_t *ui_manager_ctx(void) { return &g_ctx; }
void ui_manager_show_page(ui_page_id_t p) { g_ctx.active_page = p; }
void ui_manager_toast(const char *t, uint32_t ms) { (void)t; (void)ms; }
void ui_manager_refresh_now(void) {}
void ui_manager_confirm(const char *a, const char *b, const char *c, bool d, ui_confirm_cb_t cb, void *u) {
    (void)a; (void)b; (void)c; (void)d; (void)cb; (void)u;
}
bool ui_anim_is_enabled(void) { return true; }
void ui_anim_set_enabled(bool en) { (void)en; }
void ui_anim_bind_press_feedback(lv_obj_t *o) { (void)o; }
bool ui_perf_overlay_is_enabled(void) { return false; }
void ui_perf_overlay_set_enabled(bool en, bool persist) { (void)en; (void)persist; }
int  sys_hw_get_brightness(void) { return 160; }
bool sys_hw_set_brightness(int v) { (void)v; return true; }
bool sys_hw_is_stage2(void) { return true; }

size_t app_runner_scan_all(a7_app_manifest_t *out, size_t cap) {
    static const struct { const char *id, *name, *ver, *icon; uint32_t col; } k_apps[] = {
        {"a7-study",        "AI扫题学习", "2.2.0", "ai",    0x5E5CE6u},
        {"a7-vocab",        "单词记忆",   "2.2.0", "vocab", 0x30D158u},
        {"a7-notes",        "错题与笔记", "2.2.0", "note",  0xFF9F0Au},
        {"a7-calc",         "科学计算器", "2.2.0", "calc",  0x3482FFu},
        {"a7-clock",        "专注时钟",   "2.2.0", "clock", 0x30D158u},
        {"a7-reader",       "离线阅读",   "2.2.0", "book",  0x0A84FFu},
        {"a7-recorder",     "录音笔记",   "2.2.0", "mic",   0xFF453Au},
        {"a7-term",         "系统终端",   "2.2.0", "term",  0x34D399u},
        {"demo-scan-voice", "扫词语音",   "2.2.0", "scan",  0x64D2FFu},
    };
    size_t n = sizeof(k_apps) / sizeof(k_apps[0]);
    if (n > cap) n = cap;
    for (size_t i = 0; i < n; i++) {
        memset(&out[i], 0, sizeof(out[i]));
        snprintf(out[i].id, sizeof(out[i].id), "%s", k_apps[i].id);
        snprintf(out[i].name, sizeof(out[i].name), "%s", k_apps[i].name);
        snprintf(out[i].version, sizeof(out[i].version), "%s", k_apps[i].ver);
        snprintf(out[i].icon, sizeof(out[i].icon), "%s", k_apps[i].icon);
        snprintf(out[i].exec_path, sizeof(out[i].exec_path), "/usr/share/a7os/apps/%s/%s", k_apps[i].id, k_apps[i].id);
        out[i].color_hex = k_apps[i].col;
    }
    return n;
}

static void build_topbar(lv_obj_t *scr, const char *title) {
    lv_obj_t *tb = lv_obj_create(scr);
    ui_style_clear_container(tb);
    lv_obj_set_pos(tb, 0, 0);
    lv_obj_set_size(tb, UI_W, UI_TOPBAR_H);
    lv_obj_set_style_bg_color(tb, UI_COLOR(UI_COL_TOPBAR), 0);
    lv_obj_set_style_bg_opa(tb, LV_OPA_COVER, 0);

    lv_obj_t *tl = lv_label_create(tb);
    lv_obj_set_style_text_font(tl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(tl, UI_COLOR(UI_COL_TEXT), 0);
    lv_label_set_text(tl, title);
    lv_obj_align(tl, LV_ALIGN_LEFT_MID, 12, 0);

    lv_obj_t *rl = lv_label_create(tb);
    lv_obj_set_style_text_font(rl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(rl, UI_COLOR(UI_COL_GREEN), 0);
    lv_label_set_text(rl, "Wi-Fi  13:15  85%");
    lv_obj_align(rl, LV_ALIGN_RIGHT_MID, -12, 0);
}

int main(int argc, char **argv) {
    const char *out_dir = (argc > 1 && argv[1][0]) ? argv[1] : "/tmp";

    memset(&g_ctx, 0, sizeof(g_ctx));
    g_ctx.idle_timeout_sec = 60;
    g_ctx.hw.is_stage2 = true;
    g_ctx.hw.slot.active_slot = 'b';
    g_ctx.hw.cpu_pct = 18;
    g_ctx.hw.npu_pct = 12;
    g_ctx.hw.mem.mem_total_kb = 92160;
    g_ctx.hw.mem.mem_avail_kb = 61440;
    g_ctx.hw.bat.capacity_pct = 85;
    g_ctx.hw.brightness = 160;
    g_ctx.wifi_snap.status.connected = true;
    snprintf(g_ctx.wifi_snap.status.ssid, sizeof(g_ctx.wifi_snap.status.ssid), "StudyWiFi-5G");
    snprintf(g_ctx.wifi_snap.status.ip, sizeof(g_ctx.wifi_snap.status.ip), "192.168.1.42");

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

    /* 1. Render Home Launcher */
    build_topbar(scr, "A7-PenOS v2.2");
    lv_obj_t *content = lv_obj_create(scr);
    ui_style_clear_container(content);
    lv_obj_set_pos(content, 0, UI_TOPBAR_H);
    lv_obj_set_size(content, UI_W, UI_CONTENT_H);

    lv_obj_t *home = ui_home_create(content, &g_ctx);
    ui_home_update(&g_ctx.hw, &g_ctx.wifi_snap);
    pump(4);
    save_png(out_dir, "preview_shell_home.png");
    lv_obj_delete(home);

    /* 2. Render Settings Center (all 5 tabs!) */
    lv_obj_t *settings = ui_settings_create(content, &g_ctx);
    ui_settings_on_show();
    ui_settings_update(&g_ctx.hw, &g_ctx.wifi_snap);
    pump(4);
    save_png(out_dir, "preview_shell_settings_tab0.png");

    /* Left nav rail is child 0 of settings; click tabs 1..4 */
    lv_obj_t *rail = lv_obj_get_child(settings, 0);
    if (rail) {
        for (int t = 1; t < 5; t++) {
            lv_obj_t *btn = lv_obj_get_child(rail, t);
            if (!btn) continue;
            lv_obj_send_event(btn, LV_EVENT_CLICKED, NULL);
            pump(3);
            char fname[64];
            snprintf(fname, sizeof(fname), "preview_shell_settings_tab%d.png", t);
            save_png(out_dir, fname);
        }
    }

    /* 3. Render Global Soft Keyboard / IME Modal (EN + Chinese Pinyin) */
    a7_ime_opts_t iopt;
    memset(&iopt, 0, sizeof(iopt));
    iopt.title = "输入 AI 接口地址";
    iopt.initial_text = "https://api.openai.com/v1";
    iopt.placeholder = "输入网址或单词";
    iopt.max_len = 128;
    lv_obj_t *ime = a7_ime_open(lv_layer_top(), &iopt);
    pump(4);
    save_png(out_dir, "preview_shell_ime.png");
    a7_ime_close(ime);

    /* 3b. Render Chinese Pinyin IME Mode with live candidates */
    memset(&iopt, 0, sizeof(iopt));
    iopt.title = "中文拼音输入";
    iopt.initial_text = "今日";
    iopt.placeholder = "拼音输入中文";
    iopt.max_len = 128;
    setenv("A7_IME_PREVIEW_PINYIN", "xuexi", 1);
    lv_obj_t *ime_py = a7_ime_open(lv_layer_top(), &iopt);
    unsetenv("A7_IME_PREVIEW_PINYIN");
    pump(4);
    save_png(out_dir, "preview_shell_ime_pinyin.png");
    a7_ime_close(ime_py);

    /* 4. Render HyperOS-Style Wake Lock Screen */
    ui_lockscreen_init(lv_layer_top());
    ui_lockscreen_show(&g_ctx.hw, &g_ctx.wifi_snap);
    pump(4);
    save_png(out_dir, "preview_shell_lockscreen.png");
    ui_lockscreen_hide();

    return 0;
}
