#ifndef A7_UI_MANAGER_H
#define A7_UI_MANAGER_H

#include <stdbool.h>
#include "lvgl/lvgl.h"
#include "hal_display.h"
#include "hal_input.h"
#include "sys_hw.h"
#include "sys_wifi.h"
#include "app_runner.h"

typedef enum {
    UI_PAGE_HOME = 0,
    UI_PAGE_SYSMON,
    UI_PAGE_WIFI,
    UI_PAGE_CONTROLS,
    UI_PAGE_SYSTEM,
    UI_PAGE_COUNT
} ui_page_id_t;

typedef void (*ui_confirm_cb_t)(void *ud);
typedef void (*ui_launch_app_cb_t)(const a7_app_manifest_t *app, void *ud);

typedef struct {
    a7_display_t *disp;
    a7_input_t *input;
    a7_wifi_t *wifi;

    a7_hw_state_t hw;
    a7_wifi_snapshot_t wifi_snap;

    int idle_timeout_sec; /* 30 / 60 / 180 / 0 (never) */
    bool request_exit;

    ui_launch_app_cb_t on_launch_app;
    void *on_launch_app_ud;

    ui_page_id_t active_page;
} a7_ui_ctx_t;

void ui_manager_init(a7_ui_ctx_t *ctx,
                     a7_display_t *disp,
                     a7_input_t *input,
                     a7_wifi_t *wifi,
                     ui_launch_app_cb_t on_launch_app,
                     void *ud);
void ui_manager_deinit(void);

a7_ui_ctx_t *ui_manager_ctx(void);
void ui_manager_show_page(ui_page_id_t page);
ui_page_id_t ui_manager_current_page(void);

void ui_manager_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi);

void ui_manager_confirm(const char *title,
                        const char *body,
                        const char *confirm_label,
                        bool is_danger,
                        ui_confirm_cb_t on_confirm,
                        void *ud);
void ui_manager_close_modal(void);
void ui_manager_show_power_menu(void);
void ui_manager_request_exit(void);
void ui_manager_refresh_now(void);

/* Page lifecycle hooks */
lv_obj_t *ui_home_create(lv_obj_t *parent, a7_ui_ctx_t *ctx);
void      ui_home_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi);

lv_obj_t *ui_sysmon_create(lv_obj_t *parent, a7_ui_ctx_t *ctx);
void      ui_sysmon_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi);

lv_obj_t *ui_wifi_create(lv_obj_t *parent, a7_ui_ctx_t *ctx);
void      ui_wifi_on_show(void);
void      ui_wifi_on_hide(void);
void      ui_wifi_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi);

lv_obj_t *ui_controls_create(lv_obj_t *parent, a7_ui_ctx_t *ctx);
void      ui_controls_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi);

lv_obj_t *ui_system_create(lv_obj_t *parent, a7_ui_ctx_t *ctx);
void      ui_system_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi);

#endif /* A7_UI_MANAGER_H */
