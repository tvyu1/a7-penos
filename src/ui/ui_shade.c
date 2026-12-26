#include "ui/ui_shade.h"
#include "ui/ui_control_center.h"
#include "ui/ui_perf_overlay.h"
#include "ui/ui_theme.h"
#include "ui/ui_toast.h"
#include "sys_log.h"

#include <stdio.h>
#include <string.h>

static a7_ui_ctx_t *s_ctx = NULL;

static void on_cc_state_changed(bool open, void *ud) {
    (void)ud;
    if (s_ctx && s_ctx->input) {
        hal_input_set_shade_state(s_ctx->input, open, ui_manager_has_modal());
    }
}

static void on_cc_sleep(void *ud) {
    (void)ud;
    if (s_ctx && s_ctx->disp) {
        ui_manager_on_sleep_prepare();
        (void)hal_display_set_power(s_ctx->disp, false);
    }
}

static bool on_cc_screenshot(const char *path, void *ud) {
    (void)ud;
    if (!s_ctx || !s_ctx->disp) return false;
    (void)hal_display_capture_ppm(s_ctx->disp, "/tmp/a7_capture.ppm");
    bool ok = hal_display_capture_ppm(s_ctx->disp, path);
    ui_toast_show(ok ? "截屏已保存" : "截屏失败", 1500);
    return ok;
}

static bool on_cc_get_ov(void *ud) { (void)ud; return ui_perf_overlay_is_enabled(); }
static void on_cc_set_ov(bool en, void *ud) { (void)ud; ui_perf_overlay_set_enabled(en, true); }
static bool on_cc_get_log(void *ud) { (void)ud; return a7_log_is_enabled(); }
static void on_cc_set_log(bool en, void *ud) { (void)ud; (void)a7_log_set_enabled(en); }

static bool on_cc_get_wifi(char *out_ssid, size_t sz, bool *out_connected, void *ud) {
    (void)ud;
    if (!s_ctx) return false;
    bool conn = s_ctx->wifi_snap.status.connected;
    if (out_connected) *out_connected = conn;
    if (out_ssid && sz > 0) {
        snprintf(out_ssid, sz, "%s", conn ? s_ctx->wifi_snap.status.ssid : "");
    }
    return true;
}

static void on_cc_wifi_click(void *ud) {
    (void)ud;
    ui_manager_show_page(UI_PAGE_WIFI);
}

static bool on_cc_get_media(a7_cc_media_state_t *out, void *ud) {
    (void)ud;
    char name[96] = {0};
    bool playing = false;
    if (ui_files_get_audio_state(name, sizeof(name), &playing) && playing) {
        out->kind = A7_CC_MEDIA_AUDIO;
        out->playing = true;
        snprintf(out->title, sizeof(out->title), "%s", name);
        snprintf(out->subtitle, sizeof(out->subtitle), "文件管理 · WAV 音频");
        out->pos_ms = 0;
        out->dur_ms = 0;
        out->has_preview = false;
        return true;
    }
    return false;
}

static void on_cc_media_cmd(a7_cc_media_cmd_t cmd, void *ud) {
    (void)ud;
    if (cmd == A7_CC_MCMD_STOP || cmd == A7_CC_MCMD_TOGGLE_PLAY) {
        ui_files_stop_audio();
    }
}

void ui_shade_init(lv_obj_t *parent, a7_ui_ctx_t *ctx) {
    (void)parent;
    s_ctx = ctx;

    a7_cc_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.font_14 = UI_FONT_14;
    cfg.font_12 = UI_FONT_14;
    cfg.context_name = "桌面";
    cfg.is_app = false;
    cfg.on_shade_state_changed = on_cc_state_changed;
    cfg.on_sleep = on_cc_sleep;
    cfg.on_screenshot = on_cc_screenshot;
    cfg.get_overlay_enabled = on_cc_get_ov;
    cfg.set_overlay_enabled = on_cc_set_ov;
    cfg.get_debug_log = on_cc_get_log;
    cfg.set_debug_log = on_cc_set_log;
    cfg.get_wifi_info = on_cc_get_wifi;
    cfg.on_wifi_click = on_cc_wifi_click;
    cfg.get_media_state = on_cc_get_media;
    cfg.on_media_cmd = on_cc_media_cmd;

    a7_cc_init(lv_layer_top(), &cfg);
}

void ui_shade_deinit(void) {
    a7_cc_deinit();
    s_ctx = NULL;
}

void ui_shade_set_drag_y(int32_t offset_y) { a7_cc_set_drag_y(offset_y); }
void ui_shade_open(bool animate)           { a7_cc_open(animate); }
void ui_shade_close(bool animate)          { a7_cc_close(animate); }
bool ui_shade_is_open(void)                { return a7_cc_is_open(); }

void ui_shade_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi) {
    (void)hw;
    (void)wifi;
    if (a7_cc_is_open()) {
        a7_cc_refresh();
    }
}
