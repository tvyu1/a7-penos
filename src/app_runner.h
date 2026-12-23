#ifndef A7_APP_RUNNER_H
#define A7_APP_RUNNER_H

#include <stddef.h>
#include "sys_hw_parse.h"
#include "hal_display.h"
#include "hal_input.h"

#define A7_MAX_EXTERNAL_APPS 24
#define A7_APPS_DEFAULT_DIR  "/userdisk/a7os/apps"

size_t app_runner_scan(const char *apps_dir, a7_app_manifest_t *out, size_t max_apps);
int    app_runner_launch(const a7_app_manifest_t *app, a7_display_t *disp, a7_input_t *in);

#endif
