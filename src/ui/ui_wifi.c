#include "ui/ui_manager.h"
#include "ui/ui_theme.h"
#include "a7os/clipboard.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    lv_obj_t *row;
    lv_obj_t *ssid_lbl;
    lv_obj_t *rssi_lbl;
    lv_obj_t *sec_lbl;
} wifi_ap_row_t;

static a7_ui_ctx_t *s_ctx = NULL;

/* Main split-view widgets */
static lv_obj_t *s_ssid_lbl = NULL;
static lv_obj_t *s_ip_lbl = NULL;
static lv_obj_t *s_msg_lbl = NULL;
static lv_obj_t *s_scan_btn = NULL;
static lv_obj_t *s_scan_lbl = NULL;
static lv_obj_t *s_disc_btn = NULL;
static lv_obj_t *s_ap_list = NULL;
static lv_obj_t *s_empty_lbl = NULL;

static wifi_ap_row_t s_rows[A7_WIFI_MAX_APS];
static size_t s_rows_created = 0;
static a7_wifi_ap_t s_aps[A7_WIFI_MAX_APS];
static size_t s_ap_count = 0;

/* Password overlay widgets */
static lv_obj_t *s_pw_overlay = NULL;
static lv_obj_t *s_pw_ta = NULL;
static lv_obj_t *s_pw_eye_lbl = NULL;
static lv_obj_t *s_pw_kb = NULL;
static char s_target_ssid[96];
static bool s_pw_visible = false;
static int s_kb_layer = 0; /* 0=abc, 1=ABC, 2=123 */

static const char *const k_map_lower[] = {
    "q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "\n",
    "a", "s", "d", "f", "g", "h", "j", "k", "l", "\n",
    "ABC", "z", "x", "c", "v", "b", "n", "m", LV_SYMBOL_BACKSPACE, "\n",
    "123", "-", "_", "空格", ".", "完成", ""
};

static const char *const k_map_upper[] = {
    "Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "\n",
    "A", "S", "D", "F", "G", "H", "J", "K", "L", "\n",
    "abc", "Z", "X", "C", "V", "B", "N", "M", LV_SYMBOL_BACKSPACE, "\n",
    "123", "-", "_", "空格", ".", "完成", ""
};

static const char *const k_map_num[] = {
    "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
    "@", "#", "$", "%", "&", "*", "(", ")", "-", "_", "\n",
    "!", "?", "/", ":", ";", "+", "=", ".", LV_SYMBOL_BACKSPACE, "\n",
    "abc", ",", "'", "\"", "空格", "完成", ""
};

static void apply_kb_layer(int layer) {
    if (!s_pw_kb) {
        return;
    }
    s_kb_layer = layer;
    if (layer == 0) {
        lv_buttonmatrix_set_map(s_pw_kb, k_map_lower);
        lv_buttonmatrix_clear_button_ctrl_all(s_pw_kb, LV_BUTTONMATRIX_CTRL_CHECKED);
        lv_buttonmatrix_set_button_width(s_pw_kb, 19, 2); /* ABC */
        lv_buttonmatrix_set_button_width(s_pw_kb, 27, 2); /* BS */
        lv_buttonmatrix_set_button_width(s_pw_kb, 28, 2); /* 123 */
        lv_buttonmatrix_set_button_width(s_pw_kb, 31, 4); /* space */
        lv_buttonmatrix_set_button_width(s_pw_kb, 33, 2); /* done */
        lv_buttonmatrix_set_button_ctrl(s_pw_kb, 33, LV_BUTTONMATRIX_CTRL_CHECKED);
    } else if (layer == 1) {
        lv_buttonmatrix_set_map(s_pw_kb, k_map_upper);
        lv_buttonmatrix_clear_button_ctrl_all(s_pw_kb, LV_BUTTONMATRIX_CTRL_CHECKED);
        lv_buttonmatrix_set_button_width(s_pw_kb, 19, 2); /* abc */
        lv_buttonmatrix_set_button_width(s_pw_kb, 27, 2); /* BS */
        lv_buttonmatrix_set_button_width(s_pw_kb, 28, 2); /* 123 */
        lv_buttonmatrix_set_button_width(s_pw_kb, 31, 4); /* space */
        lv_buttonmatrix_set_button_width(s_pw_kb, 33, 2); /* done */
        lv_buttonmatrix_set_button_ctrl(s_pw_kb, 33, LV_BUTTONMATRIX_CTRL_CHECKED);
    } else {
        lv_buttonmatrix_set_map(s_pw_kb, k_map_num);
        lv_buttonmatrix_clear_button_ctrl_all(s_pw_kb, LV_BUTTONMATRIX_CTRL_CHECKED);
        lv_buttonmatrix_set_button_width(s_pw_kb, 28, 2); /* BS */
        lv_buttonmatrix_set_button_width(s_pw_kb, 29, 2); /* abc */
        lv_buttonmatrix_set_button_width(s_pw_kb, 33, 4); /* space */
        lv_buttonmatrix_set_button_width(s_pw_kb, 34, 2); /* done */
        lv_buttonmatrix_set_button_ctrl(s_pw_kb, 34, LV_BUTTONMATRIX_CTRL_CHECKED);
    }
}

static void secure_wipe(void *buf, size_t len) {
    if (!buf || len == 0u) {
        return;
    }
    volatile unsigned char *p = (volatile unsigned char *)buf;
    for (size_t i = 0u; i < len; i++) {
        p[i] = 0u;
    }
}

static void hide_pw_overlay(void) {
    if (s_pw_ta) {
        lv_textarea_set_text(s_pw_ta, "");
    }
    if (s_pw_overlay) {
        lv_obj_add_flag(s_pw_overlay, LV_OBJ_FLAG_HIDDEN);
    }
}

static void submit_pw_connect(void) {
    if (!s_ctx || !s_ctx->wifi || s_target_ssid[0] == '\0') {
        hide_pw_overlay();
        return;
    }
    char psk_buf[128];
    const char *raw = s_pw_ta ? lv_textarea_get_text(s_pw_ta) : "";
    snprintf(psk_buf, sizeof(psk_buf), "%s", raw ? raw : "");
    sys_wifi_request_connect(s_ctx->wifi, s_target_ssid, psk_buf);
    secure_wipe(psk_buf, sizeof(psk_buf));
    hide_pw_overlay();
}

static void show_pw_overlay(const char *ssid) {
    if (!s_pw_overlay || !ssid) {
        return;
    }
    snprintf(s_target_ssid, sizeof(s_target_ssid), "%s", ssid);
    s_pw_visible = false;
    lv_textarea_set_text(s_pw_ta, "");
    lv_textarea_set_password_mode(s_pw_ta, true);

    char ph[128];
    snprintf(ph, sizeof(ph), "输入 %s 密码", ssid);
    lv_textarea_set_placeholder_text(s_pw_ta, ph);
    lv_label_set_text(s_pw_eye_lbl, "显示");

    apply_kb_layer(0);
    lv_obj_remove_flag(s_pw_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_pw_overlay);
}

static void on_scan_clicked(lv_event_t *e) {
    (void)e;
    if (s_ctx && s_ctx->wifi) {
        sys_wifi_request_scan(s_ctx->wifi);
    }
}

static void on_disconnect_clicked(lv_event_t *e) {
    (void)e;
    if (s_ctx && s_ctx->wifi) {
        sys_wifi_request_disconnect(s_ctx->wifi);
    }
}

static void on_ap_row_clicked(lv_event_t *e) {
    size_t idx = (size_t)(uintptr_t)lv_event_get_user_data(e);
    if (idx >= s_ap_count) {
        return;
    }
    const a7_wifi_ap_t *ap = &s_aps[idx];
    if (!ap->secured) {
        if (s_ctx && s_ctx->wifi) {
            sys_wifi_request_connect(s_ctx->wifi, ap->ssid, "");
        }
    } else {
        show_pw_overlay(ap->ssid);
    }
}

static void on_pw_cancel_clicked(lv_event_t *e) {
    (void)e;
    hide_pw_overlay();
}

static void on_pw_eye_clicked(lv_event_t *e) {
    (void)e;
    s_pw_visible = !s_pw_visible;
    lv_textarea_set_password_mode(s_pw_ta, !s_pw_visible);
    lv_label_set_text(s_pw_eye_lbl, s_pw_visible ? "隐藏" : "显示");
}

static void on_pw_paste_clicked(lv_event_t *e) {
    (void)e;
    if (!s_pw_ta) {
        return;
    }
    char clip_buf[A7_CLIP_MAX_TEXT];
    memset(clip_buf, 0, sizeof(clip_buf));
    if (a7_clip_get(clip_buf, sizeof(clip_buf)) && clip_buf[0] != '\0') {
        size_t len = strlen(clip_buf);
        while (len > 0u &&
               (clip_buf[len - 1u] == '\r' || clip_buf[len - 1u] == '\n')) {
            clip_buf[--len] = '\0';
        }
        if (len > 0u) {
            lv_textarea_add_text(s_pw_ta, clip_buf);
            ui_manager_toast("已粘贴密码", 1200);
        } else {
            ui_manager_toast("剪贴板为空", 1200);
        }
    } else {
        ui_manager_toast("剪贴板为空", 1200);
    }
    secure_wipe(clip_buf, sizeof(clip_buf));
}

static void on_pw_connect_clicked(lv_event_t *e) {
    (void)e;
    submit_pw_connect();
}

static void on_kb_value_changed(lv_event_t *e) {
    lv_obj_t *bm = lv_event_get_target_obj(e);
    uint32_t btn_id = lv_buttonmatrix_get_selected_button(bm);
    if (btn_id == LV_BUTTONMATRIX_BUTTON_NONE) {
        return;
    }
    const char *txt = lv_buttonmatrix_get_button_text(bm, btn_id);
    if (!txt || txt[0] == '\0') {
        return;
    }

    if (strcmp(txt, "ABC") == 0) {
        apply_kb_layer(1);
    } else if (strcmp(txt, "abc") == 0) {
        apply_kb_layer(0);
    } else if (strcmp(txt, "123") == 0) {
        apply_kb_layer(2);
    } else if (strcmp(txt, LV_SYMBOL_BACKSPACE) == 0) {
        lv_textarea_delete_char(s_pw_ta);
    } else if (strcmp(txt, "空格") == 0) {
        lv_textarea_add_text(s_pw_ta, " ");
    } else if (strcmp(txt, "完成") == 0) {
        submit_pw_connect();
    } else {
        lv_textarea_add_text(s_pw_ta, txt);
    }
}

static void ensure_ap_rows(size_t needed) {
    if (needed > A7_WIFI_MAX_APS) {
        needed = A7_WIFI_MAX_APS;
    }
    while (s_rows_created < needed) {
        size_t i = s_rows_created;
        lv_obj_t *row = lv_button_create(s_ap_list);
        lv_obj_set_size(row, 412, 36);
        ui_style_card(row, 12);
        lv_obj_set_style_bg_color(row, UI_COLOR(UI_COL_SURFACE_ROW), 0);
        lv_obj_set_style_bg_color(row, UI_COLOR(UI_COL_SURFACE_HI),
                                  LV_STATE_PRESSED);
        lv_obj_set_style_pad_hor(row, 12, 0);
        lv_obj_set_style_pad_ver(row, 0, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_add_event_cb(row, on_ap_row_clicked, LV_EVENT_CLICKED,
                            (void *)(uintptr_t)i);

        lv_obj_t *ssid_lbl = lv_label_create(row);
        lv_label_set_text(ssid_lbl, "");
        lv_label_set_long_mode(ssid_lbl, LV_LABEL_LONG_DOT);
        lv_obj_set_width(ssid_lbl, 252);
        lv_obj_set_style_text_font(ssid_lbl, &a7_font_ft_14, 0);
        lv_obj_set_style_text_color(ssid_lbl, UI_COLOR(UI_COL_TEXT), 0);

        /* Explicit 126px right cluster (NEVER LV_SIZE_CONTENT with END) */
        lv_obj_t *right = lv_obj_create(row);
        ui_style_clear_container(right);
        lv_obj_set_size(right, 126, 28);
        lv_obj_remove_flag(right, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_flex_flow(right, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(right, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(right, 8, 0);

        lv_obj_t *rssi_lbl = lv_label_create(right);
        lv_label_set_text(rssi_lbl, "");
        lv_obj_set_style_text_font(rssi_lbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(rssi_lbl, UI_COLOR(UI_COL_MUTED), 0);

        lv_obj_t *sec_lbl = lv_label_create(right);
        lv_label_set_text(sec_lbl, "");
        lv_obj_set_style_text_font(sec_lbl, UI_FONT_14, 0);

        s_rows[i].row = row;
        s_rows[i].ssid_lbl = ssid_lbl;
        s_rows[i].rssi_lbl = rssi_lbl;
        s_rows[i].sec_lbl = sec_lbl;
        s_rows_created++;
    }
}

static void create_pw_overlay(lv_obj_t *page) {
    s_pw_overlay = lv_obj_create(page);
    ui_style_clear_container(s_pw_overlay);
    lv_obj_set_pos(s_pw_overlay, 0, 0);
    lv_obj_set_size(s_pw_overlay, UI_W, UI_CONTENT_H);
    lv_obj_set_style_bg_color(s_pw_overlay, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(s_pw_overlay, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_pw_overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_pad_hor(s_pw_overlay, 4, 0);
    lv_obj_set_style_pad_ver(s_pw_overlay, 2, 0);
    lv_obj_set_style_pad_row(s_pw_overlay, 2, 0);
    lv_obj_set_flex_flow(s_pw_overlay, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_pw_overlay, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(s_pw_overlay, LV_OBJ_FLAG_HIDDEN);

    /* Top 32px row: Cancel (56), textarea (376), Paste (54), Show/Hide (54), Connect (68) + 4*6 gaps = 632 */
    lv_obj_t *top = lv_obj_create(s_pw_overlay);
    ui_style_clear_container(top);
    lv_obj_set_size(top, 632, 32);
    lv_obj_set_flex_flow(top, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(top, 6, 0);

    lv_obj_t *cancel_btn = lv_button_create(top);
    lv_obj_set_size(cancel_btn, 56, 28);
    ui_style_button(cancel_btn, UI_COL_SURFACE_HI, UI_COL_TEXT, 14);
    lv_obj_add_event_cb(cancel_btn, on_pw_cancel_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cancel_lbl = lv_label_create(cancel_btn);
    lv_label_set_text(cancel_lbl, "取消");
    lv_obj_center(cancel_lbl);

    s_pw_ta = lv_textarea_create(top);
    lv_obj_set_size(s_pw_ta, 376, 28);
    lv_textarea_set_one_line(s_pw_ta, true);
    lv_textarea_set_password_mode(s_pw_ta, true);
    lv_textarea_set_max_length(s_pw_ta, 64);
    lv_obj_set_style_bg_color(s_pw_ta, UI_COLOR(UI_COL_SURFACE), 0);
    lv_obj_set_style_bg_opa(s_pw_ta, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_pw_ta, UI_COLOR(UI_COL_BORDER), 0);
    lv_obj_set_style_border_width(s_pw_ta, 1, 0);
    lv_obj_set_style_radius(s_pw_ta, 14, 0);
    lv_obj_set_style_pad_hor(s_pw_ta, 10, 0);
    lv_obj_set_style_pad_ver(s_pw_ta, 4, 0);
    lv_obj_set_style_text_font(s_pw_ta, &a7_font_ft_14, 0);
    lv_obj_set_style_text_color(s_pw_ta, UI_COLOR(UI_COL_TEXT), 0);

    lv_obj_t *paste_btn = lv_button_create(top);
    lv_obj_set_size(paste_btn, 54, 28);
    ui_style_button(paste_btn, UI_COL_SURFACE_HI, UI_COL_TEXT, 14);
    lv_obj_add_event_cb(paste_btn, on_pw_paste_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *paste_lbl = lv_label_create(paste_btn);
    lv_label_set_text(paste_lbl, "粘贴");
    lv_obj_center(paste_lbl);

    lv_obj_t *eye_btn = lv_button_create(top);
    lv_obj_set_size(eye_btn, 54, 28);
    ui_style_button(eye_btn, UI_COL_SURFACE_HI, UI_COL_TEXT, 14);
    lv_obj_add_event_cb(eye_btn, on_pw_eye_clicked, LV_EVENT_CLICKED, NULL);
    s_pw_eye_lbl = lv_label_create(eye_btn);
    lv_label_set_text(s_pw_eye_lbl, "显示");
    lv_obj_center(s_pw_eye_lbl);

    lv_obj_t *conn_btn = lv_button_create(top);
    lv_obj_set_size(conn_btn, 68, 28);
    ui_style_button(conn_btn, UI_COL_BLUE, UI_COL_TEXT, 14);
    lv_obj_add_event_cb(conn_btn, on_pw_connect_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *conn_lbl = lv_label_create(conn_btn);
    lv_label_set_text(conn_lbl, "连接");
    lv_obj_center(conn_lbl);

    /* Bottom 106px MIUIX rounded-keycap 4-row buttonmatrix */
    s_pw_kb = lv_buttonmatrix_create(s_pw_overlay);
    lv_obj_set_size(s_pw_kb, 632, 106);
    lv_obj_set_style_bg_color(s_pw_kb, UI_COLOR(UI_COL_BG), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_pw_kb, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_pw_kb, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_pw_kb, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_pw_kb, 1, LV_PART_MAIN);
    lv_obj_set_style_pad_row(s_pw_kb, 3, LV_PART_MAIN);
    lv_obj_set_style_pad_column(s_pw_kb, 3, LV_PART_MAIN);

    lv_obj_set_style_bg_color(s_pw_kb, UI_COLOR(UI_COL_MODAL), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(s_pw_kb, UI_COLOR(UI_COL_BLUE),
                              LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(s_pw_kb, UI_COLOR(UI_COL_BLUE),
                              LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_text_color(s_pw_kb, UI_COLOR(UI_COL_TEXT), LV_PART_ITEMS);
    lv_obj_set_style_text_font(s_pw_kb, UI_FONT_14, LV_PART_ITEMS);
    lv_obj_set_style_border_width(s_pw_kb, 0, LV_PART_ITEMS);
    lv_obj_set_style_radius(s_pw_kb, 8, LV_PART_ITEMS);
    lv_obj_set_style_shadow_width(s_pw_kb, 0, LV_PART_ITEMS);

    apply_kb_layer(0);
    lv_obj_add_event_cb(s_pw_kb, on_kb_value_changed, LV_EVENT_VALUE_CHANGED, NULL);
}

lv_obj_t *ui_wifi_create(lv_obj_t *parent, a7_ui_ctx_t *ctx) {
    s_ctx = ctx;
    s_rows_created = 0;
    s_ap_count = 0;
    s_target_ssid[0] = '\0';

    lv_obj_t *page = lv_obj_create(parent);
    ui_style_clear_container(page);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_set_size(page, UI_W, UI_CONTENT_H);

    /* Main split container (180 + 8 + 432 + 20 = 640) */
    lv_obj_t *main_view = lv_obj_create(page);
    ui_style_clear_container(main_view);
    lv_obj_set_pos(main_view, 0, 0);
    lv_obj_set_size(main_view, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_hor(main_view, 10, 0);
    lv_obj_set_style_pad_ver(main_view, 6, 0);
    lv_obj_set_style_pad_column(main_view, 8, 0);
    lv_obj_set_flex_flow(main_view, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(main_view, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    /* Left squircle status card (180x132, radius=20) */
    lv_obj_t *left = lv_obj_create(main_view);
    ui_style_card(left, 20);
    lv_obj_remove_flag(left, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(left, 180, 132);
    lv_obj_set_style_pad_all(left, 10, 0);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    s_ssid_lbl = lv_label_create(left);
    lv_label_set_text(s_ssid_lbl, "未连接");
    lv_label_set_long_mode(s_ssid_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_width(s_ssid_lbl, 160);
    lv_obj_set_style_text_font(s_ssid_lbl, &a7_font_ft_14, 0);
    lv_obj_set_style_text_color(s_ssid_lbl, UI_COLOR(UI_COL_TEXT), 0);

    s_ip_lbl = lv_label_create(left);
    lv_label_set_text(s_ip_lbl, "IP: --");
    lv_label_set_long_mode(s_ip_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_width(s_ip_lbl, 160);
    lv_obj_set_style_text_font(s_ip_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_ip_lbl, UI_COLOR(UI_COL_MUTED), 0);

    s_msg_lbl = lv_label_create(left);
    lv_label_set_text(s_msg_lbl, "就绪");
    lv_label_set_long_mode(s_msg_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_width(s_msg_lbl, 160);
    lv_obj_set_style_text_font(s_msg_lbl, &a7_font_ft_14, 0);
    lv_obj_set_style_text_color(s_msg_lbl, UI_COLOR(UI_COL_BLUE), 0);

    s_scan_btn = lv_button_create(left);
    lv_obj_set_size(s_scan_btn, 160, 30);
    ui_style_button(s_scan_btn, UI_COL_BLUE, UI_COL_TEXT, 15);
    lv_obj_add_event_cb(s_scan_btn, on_scan_clicked, LV_EVENT_CLICKED, NULL);
    s_scan_lbl = lv_label_create(s_scan_btn);
    lv_label_set_text(s_scan_lbl, LV_SYMBOL_REFRESH " 刷新扫描");
    lv_obj_center(s_scan_lbl);

    s_disc_btn = lv_button_create(left);
    lv_obj_set_size(s_disc_btn, 160, 26);
    ui_style_button(s_disc_btn, UI_COL_SURFACE_HI, UI_COL_TEXT, 13);
    lv_obj_add_state(s_disc_btn, LV_STATE_DISABLED);
    lv_obj_add_event_cb(s_disc_btn, on_disconnect_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *disc_lbl = lv_label_create(s_disc_btn);
    lv_label_set_text(disc_lbl, "断开");
    lv_obj_center(disc_lbl);

    /* Right squircle AP list card (432x132, radius=20) */
    s_ap_list = lv_obj_create(main_view);
    ui_style_card(s_ap_list, 20);
    lv_obj_set_size(s_ap_list, 432, 132);
    lv_obj_add_flag(s_ap_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s_ap_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_ap_list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_pad_all(s_ap_list, 6, 0);
    lv_obj_set_style_pad_row(s_ap_list, 5, 0);
    lv_obj_set_flex_flow(s_ap_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_ap_list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    s_empty_lbl = lv_label_create(s_ap_list);
    lv_label_set_text(s_empty_lbl, "点击左侧刷新扫描周边无线热点");
    lv_obj_set_style_text_font(s_empty_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_empty_lbl, UI_COLOR(UI_COL_MUTED), 0);

    create_pw_overlay(page);
    return page;
}

void ui_wifi_on_show(void) {
    if (s_ctx && s_ctx->wifi && s_ap_count == 0 && !s_ctx->wifi_snap.scanning) {
        sys_wifi_request_scan(s_ctx->wifi);
    }
}

void ui_wifi_on_hide(void) {
    hide_pw_overlay();
}

void ui_wifi_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi) {
    (void)hw;
    if (!wifi || !s_ssid_lbl) {
        return;
    }

    if (wifi->status.connected && wifi->status.ssid[0] != '\0') {
        lv_label_set_text(s_ssid_lbl, wifi->status.ssid);
        lv_obj_set_style_text_color(s_ssid_lbl, UI_COLOR(UI_COL_GREEN), 0);
    } else {
        lv_label_set_text(s_ssid_lbl, "未连接");
        lv_obj_set_style_text_color(s_ssid_lbl, UI_COLOR(UI_COL_TEXT), 0);
    }

    if (wifi->status.connected && wifi->status.ip[0] != '\0') {
        lv_label_set_text_fmt(s_ip_lbl, "IP: %s", wifi->status.ip);
    } else {
        lv_label_set_text(s_ip_lbl, "IP: --");
    }

    if (wifi->last_msg[0] != '\0') {
        lv_label_set_text(s_msg_lbl, wifi->last_msg);
    } else if (wifi->scanning) {
        lv_label_set_text(s_msg_lbl, "正在扫描...");
    } else if (wifi->connecting) {
        lv_label_set_text(s_msg_lbl, "连接中...");
    } else {
        lv_label_set_text(s_msg_lbl, "就绪");
    }

    lv_label_set_text(s_scan_lbl, wifi->scanning ? "扫描中..." : LV_SYMBOL_REFRESH " 刷新扫描");

    if (wifi->status.connected) {
        lv_obj_remove_state(s_disc_btn, LV_STATE_DISABLED);
    } else {
        lv_obj_add_state(s_disc_btn, LV_STATE_DISABLED);
    }

    /* Update AP rows in place */
    size_t cnt = wifi->ap_count;
    if (cnt > A7_WIFI_MAX_APS) {
        cnt = A7_WIFI_MAX_APS;
    }
    s_ap_count = cnt;
    if (cnt > 0) {
        memcpy(s_aps, wifi->aps, cnt * sizeof(s_aps[0]));
        lv_obj_add_flag(s_empty_lbl, LV_OBJ_FLAG_HIDDEN);
        ensure_ap_rows(cnt);
    } else {
        lv_label_set_text(s_empty_lbl,
                          wifi->scanning ? "正在扫描无线热点..." : "未找到无线热点，请点击刷新扫描");
        lv_obj_remove_flag(s_empty_lbl, LV_OBJ_FLAG_HIDDEN);
    }

    for (size_t i = 0; i < s_rows_created; i++) {
        if (i < cnt) {
            const a7_wifi_ap_t *ap = &s_aps[i];
            lv_label_set_text(s_rows[i].ssid_lbl, ap->ssid);
            lv_label_set_text_fmt(s_rows[i].rssi_lbl, "%d dBm", ap->rssi);
            if (ap->secured) {
                lv_label_set_text(s_rows[i].sec_lbl, "加密");
                lv_obj_set_style_text_color(s_rows[i].sec_lbl,
                                            UI_COLOR(UI_COL_ORANGE), 0);
            } else {
                lv_label_set_text(s_rows[i].sec_lbl, "开放");
                lv_obj_set_style_text_color(s_rows[i].sec_lbl,
                                            UI_COLOR(UI_COL_GREEN), 0);
            }
            lv_obj_remove_flag(s_rows[i].row, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_rows[i].row, LV_OBJ_FLAG_HIDDEN);
        }
    }
}
