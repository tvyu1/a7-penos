#include "a7_app_shade.h"
#include "ui/ui_control_center.h"
#include "ui/ui_perf_overlay.h"
#include "ui/ui_theme.h"
#include "ui/ui_toast.h"

#include <string.h>

static a7_display_t          *s_disp = NULL;
static a7_input_t            *s_input = NULL;
static a7_app_shade_exit_cb_t s_on_exit = NULL;
static void                  *s_on_exit_ud = NULL;

static void on_cc_state(bool open, void *ud) {
    (void)ud;
    if (s_input) {
        hal_input_set_shade_state(s_input, open, false);
    }
}

static void on_cc_exit(void *ud) {
    (void)ud;
    if (s_on_exit) s_on_exit(s_on_exit_ud);
}

static void on_cc_sleep(void *ud) {
    (void)ud;
    if (s_disp) (void)hal_display_set_power(s_disp, false);
}

static bool on_cc_shot(const char *path, void *ud) {
    (void)ud;
    if (!s_disp) return false;
    bool ok = hal_display_capture_ppm(s_disp, path);
    if (ok && path && strcmp(path, "/tmp/a7_capture.ppm") != 0) {
        (void)hal_display_capture_ppm(s_disp, "/tmp/a7_capture.ppm");
    }
    ui_toast_show(ok ? "截屏已保存" : "截屏失败", 1500);
    return ok;
}

static bool on_cc_get_ov(void *ud) { (void)ud; return ui_perf_overlay_is_enabled(); }
static void on_cc_set_ov(bool en, void *ud) { (void)ud; ui_perf_overlay_set_enabled(en, true); }

void a7_app_shade_init(lv_obj_t *parent,
                       a7_display_t *disp,
                       a7_input_t *input,
                       a7_app_shade_exit_cb_t on_exit_home,
                       void *ud) {
    (void)parent;
    s_disp = disp;
    s_input = input;
    s_on_exit = on_exit_home;
    s_on_exit_ud = ud;

    a7_cc_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.font_14 = UI_FONT_14;
    cfg.font_12 = UI_FONT_14;
    cfg.context_name = "应用";
    cfg.is_app = true;
    cfg.on_shade_state_changed = on_cc_state;
    cfg.on_exit_desktop = on_cc_exit;
    cfg.on_sleep = on_cc_sleep;
    cfg.on_screenshot = on_cc_shot;
    cfg.get_overlay_enabled = on_cc_get_ov;
    cfg.set_overlay_enabled = on_cc_set_ov;

    a7_cc_init(lv_layer_top(), &cfg);
}

void a7_app_shade_deinit(void) {
    a7_cc_deinit();
    s_disp = NULL;
    s_input = NULL;
    s_on_exit = NULL;
    s_on_exit_ud = NULL;
}

void a7_app_shade_set_drag_y(int32_t offset_y) { a7_cc_set_drag_y(offset_y); }
void a7_app_shade_open(bool animate)           { a7_cc_open(animate); }
void a7_app_shade_close(bool animate)          { a7_cc_close(animate); }
bool a7_app_shade_is_open(void)                { return a7_cc_is_open(); }
void a7_app_shade_refresh(void)                { a7_cc_refresh(); }
