#include "ui/ui_music_float.h"
#include "ui/ui_theme.h"
#include "a7_playerd_ctl.h"
#include "app_runner.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MFLOAT_W          236
#define MFLOAT_H          36
#define MFLOAT_REFRESH_MS 350u

static a7_ui_ctx_t *s_ctx = NULL;
static lv_obj_t    *s_pill = NULL;
static lv_obj_t    *s_dot = NULL;
static lv_obj_t    *s_title = NULL;
static lv_obj_t    *s_play_btn = NULL;
static lv_obj_t    *s_play_lbl = NULL;
static lv_obj_t    *s_close_btn = NULL;

static int32_t      s_pos_x = UI_W - MFLOAT_W - 8;
static int32_t      s_pos_y = UI_H - MFLOAT_H - 6;
static bool         s_visible = false;
static bool         s_dismissed = false;
static uint32_t     s_last_tgen = 0xFFFFFFFFu;
static bool         s_last_playing = false;
static uint64_t     s_last_tick_ms = 0;

static bool         s_dragging = false;
static bool         s_drag_moved = false;
static int32_t      s_drag_acc = 0;
static char         s_last_title[128] = {0};

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void sync_ignore_rect(void) {
    if (s_ctx && s_ctx->input) {
        hal_input_set_overlay_rect_slot(s_ctx->input, 1, s_visible && s_pill != NULL,
                                        s_pos_x, s_pos_y, MFLOAT_W, MFLOAT_H);
    }
}

static void apply_pos(int32_t x, int32_t y) {
    s_pos_x = clamp_i32(x, 4, UI_W - MFLOAT_W - 4);
    s_pos_y = clamp_i32(y, 26, UI_H - MFLOAT_H - 4);
    if (s_pill) {
        lv_obj_set_pos(s_pill, s_pos_x, s_pos_y);
    }
    sync_ignore_rect();
}

static void set_visible(bool vis) {
    if (s_visible == vis) return;
    s_visible = vis;
    if (s_pill) {
        if (vis) {
            lv_obj_remove_flag(s_pill, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(s_pill);
        } else {
            lv_obj_add_flag(s_pill, LV_OBJ_FLAG_HIDDEN);
        }
    }
    sync_ignore_rect();
}

static void on_pill_pressed(lv_event_t *e) {
    (void)e;
    s_dragging = true;
    s_drag_moved = false;
    s_drag_acc = 0;
}

static void on_pill_pressing(lv_event_t *e) {
    (void)e;
    if (!s_dragging || !s_pill) return;
    lv_indev_t *indev = lv_indev_active();
    if (!indev) return;
    lv_point_t v;
    lv_indev_get_vect(indev, &v);
    if (v.x == 0 && v.y == 0) return;
    s_drag_acc += (v.x < 0 ? -v.x : v.x) + (v.y < 0 ? -v.y : v.y);
    if (!s_drag_moved && s_drag_acc < 8) return;
    if (!s_drag_moved) {
        s_drag_moved = true;
        lv_obj_set_style_border_color(s_pill, UI_COLOR(UI_COL_BLUE), 0);
        lv_obj_move_foreground(s_pill);
    }
    apply_pos(s_pos_x + v.x, s_pos_y + v.y);
}

static void on_pill_released(lv_event_t *e) {
    (void)e;
    if (!s_dragging) return;
    s_dragging = false;
    if (s_pill) {
        lv_obj_set_style_border_color(s_pill, UI_COLOR(0x334155u), 0);
    }
}

static void on_pill_clicked(lv_event_t *e) {
    (void)e;
    if (s_drag_moved) {
        s_drag_moved = false;
        return;
    }
    if (!s_ctx || !s_ctx->on_launch_app) return;
    a7_app_manifest_t m;
    if (app_runner_find_by_id("music", &m)) {
        a7_playerd_request_open_player();
        s_ctx->on_launch_app(&m, s_ctx->on_launch_app_ud);
    }
}

static void on_play_clicked(lv_event_t *e) {
    (void)e;
    a7_playerd_toggle_pause();
    s_last_tick_ms = 0;
}

static void on_close_clicked(lv_event_t *e) {
    (void)e;
    s_dismissed = true;
    set_visible(false);
}

void ui_music_float_init(lv_obj_t *layer_top, a7_ui_ctx_t *ctx) {
    ui_music_float_deinit();
    s_ctx = ctx;
    if (!layer_top) return;

    s_pill = lv_obj_create(layer_top);
    ui_style_clear_container(s_pill);
    lv_obj_set_size(s_pill, MFLOAT_W, MFLOAT_H);
    lv_obj_set_pos(s_pill, s_pos_x, s_pos_y);
    lv_obj_set_style_radius(s_pill, 18, 0);
    lv_obj_set_style_bg_color(s_pill, UI_COLOR(0x111622u), 0);
    lv_obj_set_style_bg_opa(s_pill, 242, 0);
    lv_obj_set_style_border_width(s_pill, 1, 0);
    lv_obj_set_style_border_color(s_pill, UI_COLOR(0x334155u), 0);
    lv_obj_add_flag(s_pill, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_pill, on_pill_pressed, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_pill, on_pill_pressing, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_pill, on_pill_released, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_pill, on_pill_released, LV_EVENT_PRESS_LOST, NULL);
    lv_obj_add_event_cb(s_pill, on_pill_clicked, LV_EVENT_CLICKED, NULL);

    s_dot = lv_obj_create(s_pill);
    ui_style_clear_container(s_dot);
    lv_obj_set_size(s_dot, 8, 8);
    lv_obj_set_pos(s_dot, 12, 13);
    lv_obj_set_style_radius(s_dot, 4, 0);
    lv_obj_set_style_bg_color(s_dot, UI_COLOR(UI_COL_BLUE), 0);
    lv_obj_set_style_bg_opa(s_dot, LV_OPA_COVER, 0);

    s_title = lv_label_create(s_pill);
    lv_obj_set_pos(s_title, 26, 9);
    lv_obj_set_size(s_title, 136, 18);
    lv_obj_set_style_text_font(s_title, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_title, UI_COLOR(UI_COL_TEXT), 0);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_DOT);
    lv_label_set_text(s_title, "");

    s_play_btn = lv_button_create(s_pill);
    lv_obj_set_size(s_play_btn, 28, 28);
    lv_obj_set_pos(s_play_btn, 166, 3);
    lv_obj_set_ext_click_area(s_play_btn, 4);
    ui_style_button(s_play_btn, UI_COL_BLUE, UI_COL_TEXT, 14);
    lv_obj_add_event_cb(s_play_btn, on_play_clicked, LV_EVENT_CLICKED, NULL);
    s_play_lbl = lv_label_create(s_play_btn);
    lv_obj_set_style_text_font(s_play_lbl, UI_FONT_14, 0);
    lv_label_set_text(s_play_lbl, LV_SYMBOL_PAUSE);
    lv_obj_center(s_play_lbl);

    s_close_btn = lv_button_create(s_pill);
    lv_obj_set_size(s_close_btn, 30, 30);
    lv_obj_set_pos(s_close_btn, 200, 2);
    lv_obj_set_ext_click_area(s_close_btn, 6);
    ui_style_button(s_close_btn, 0x242B3Bu, UI_COL_TEXT, 15);
    lv_obj_add_event_cb(s_close_btn, on_close_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cl = lv_label_create(s_close_btn);
    lv_obj_set_style_text_font(cl, UI_FONT_14, 0);
    lv_label_set_text(cl, "×");
    lv_obj_center(cl);

    s_visible = false;
    s_dismissed = false;
    s_last_tgen = 0xFFFFFFFFu;
    s_last_tick_ms = 0;
}

void ui_music_float_deinit(void) {
    if (s_ctx && s_ctx->input) {
        hal_input_set_overlay_rect_slot(s_ctx->input, 1, false, 0, 0, 0, 0);
    }
    if (s_pill) {
        lv_obj_delete(s_pill);
        s_pill = NULL;
    }
    s_dot = NULL;
    s_title = NULL;
    s_play_btn = NULL;
    s_play_lbl = NULL;
    s_close_btn = NULL;
    s_visible = false;
    s_dragging = false;
    s_ctx = NULL;
}

void ui_music_float_tick(uint64_t now_ms) {
    if (!s_pill) return;
    if (s_last_tick_ms != 0 && now_ms >= s_last_tick_ms &&
        (now_ms - s_last_tick_ms) < MFLOAT_REFRESH_MS) {
        return;
    }
    s_last_tick_ms = now_ms;

    a7_playerd_pub_t *st = (a7_playerd_pub_t *)malloc(sizeof(*st));
    if (!st) return;
    if (!a7_playerd_read_state(st) || !st->has_track || st->state == 0u) {
        free(st);
        s_dismissed = false;
        set_visible(false);
        return;
    }

    bool playing = (st->playing != 0);
    if (st->track_gen != s_last_tgen || (playing && !s_last_playing)) {
        s_last_tgen = st->track_gen;
        if (playing) s_dismissed = false;
    }
    s_last_playing = playing;

    if (s_dismissed || (!playing && !s_visible)) {
        free(st);
        set_visible(false);
        return;
    }

    set_visible(true);
    const char *ttl = st->title[0] ? st->title : "后台播放中";
    if (strcmp(ttl, s_last_title) != 0) {
        snprintf(s_last_title, sizeof(s_last_title), "%s", ttl);
        lv_label_set_text(s_title, ttl);
    }
    free(st);
    lv_obj_set_style_bg_color(s_dot, UI_COLOR(playing ? UI_COL_GREEN : UI_COL_ORANGE), 0);
    lv_obj_set_style_bg_color(s_play_btn, UI_COLOR(playing ? UI_COL_BLUE : 0x242B3Bu), 0);
    lv_label_set_text(s_play_lbl, playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
}
