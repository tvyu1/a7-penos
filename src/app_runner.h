#ifndef A7_APP_RUNNER_H
#define A7_APP_RUNNER_H

#include <stdbool.h>
#include <stddef.h>
#include "sys_hw_parse.h"
#include "hal_display.h"
#include "hal_input.h"

#define A7_MAX_EXTERNAL_APPS 24
#define A7_APPS_SYSTEM_DIR   "/usr/share/a7os/apps"
#define A7_APPS_DEFAULT_DIR  "/userdisk/a7os/apps"
#define A7_APP_ACTIVE_PID    "/run/a7os/app_active.pid"

/* Return true from callback to request immediate termination of the running app */
typedef bool (*a7_app_wait_cb_t)(void *ud);

size_t app_runner_scan(const char *apps_dir, a7_app_manifest_t *out, size_t max_apps);
size_t app_runner_scan_all(a7_app_manifest_t *out, size_t max_apps);
bool   app_runner_find_by_id(const char *id, a7_app_manifest_t *out);
int    app_runner_launch(const a7_app_manifest_t *app, a7_display_t *disp, a7_input_t *in);
int    app_runner_launch_ex(const a7_app_manifest_t *app,
                            a7_display_t *disp,
                            a7_input_t *in,
                            a7_app_wait_cb_t on_wait_tick,
                            void *wait_ud,
                            int *out_term_sig);

#endif
