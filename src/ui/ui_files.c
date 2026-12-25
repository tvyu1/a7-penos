#include "ui/ui_manager.h"
#include "ui/ui_anim.h"
#include "ui/ui_shade.h"
#include "ui/ui_theme.h"
#include "ui/ui_toast.h"
#include "sys_files.h"
#include "sys_log.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define FM_THUMB_W 200
#define FM_THUMB_H 86
#define FM_ROOT_COUNT 5

typedef struct {
    const char *label;
    const char *path;
} fm_root_t;

static const fm_root_t k_roots[FM_ROOT_COUNT] = {
    { "用户盘",   "/userdisk" },
    { "抓拍截图", "/userdisk/a7os/captures" },
    { "日志目录", "/userdisk/a7os/logs" },
    { "数据区",   "/userdata" },
    { "根目录",   "/" },
};

static a7_ui_ctx_t *s_ctx = NULL;
static char s_cur_dir[256] = "/userdisk";
static a7_file_entry_t s_entries[A7_FILES_MAX_ENTRIES];
static size_t s_entry_count = 0;

static lv_obj_t *s_root_btns[FM_ROOT_COUNT];
static lv_obj_t *s_path_lbl = NULL;
static lv_obj_t *s_count_lbl = NULL;
static lv_obj_t *s_list = NULL;

static lv_obj_t *s_preview_modal = NULL;
static char s_selected_path[384];
static uint16_t s_thumb_buf[FM_THUMB_W * FM_THUMB_H];
static lv_image_dsc_t s_thumb_dsc;

static void reload_directory(const char *path);

static void close_preview_modal(void) {
    if (s_preview_modal) {
        lv_obj_delete(s_preview_modal);
        s_preview_modal = NULL;
    }
    if (s_ctx && s_ctx->input) {
        hal_input_set_shade_state(s_ctx->input, ui_shade_is_open(),
                                  ui_manager_has_modal());
    }
}

static void on_preview_close_clicked(lv_event_t *e) {
    (void)e;
    close_preview_modal();
}

static void on_delete_confirmed(void *ud) {
    (void)ud;
    if (!a7_files_is_deletable_path(s_selected_path)) {
        ui_toast_show("系统保护目录禁止删除", 1800);
        return;
    }
    if (unlink(s_selected_path) == 0) {
        a7_logf("FILES", "deleted %s", s_selected_path);
        ui_toast_show("文件已删除", 1600);
        reload_directory(s_cur_dir);
    } else {
        ui_toast_show("删除失败", 1600);
    }
}

static void on_preview_delete_clicked(lv_event_t *e) {
    (void)e;
    close_preview_modal();
    const char *base = strrchr(s_selected_path, '/');
    base = base ? (base + 1) : s_selected_path;
    char body[192];
    snprintf(body, sizeof(body), "确定永久删除 %.120s？", base);
    ui_manager_confirm("删除文件", body, "确认删除", true, on_delete_confirmed, NULL);
}

static void show_file_preview(const a7_file_entry_t *entry) {
    if (!entry) return;
    close_preview_modal();

    a7_files_join_path(s_cur_dir, entry->name, s_selected_path, sizeof(s_selected_path));

    lv_obj_t *scr = lv_screen_active();
    if (!scr) return;

    s_preview_modal = lv_obj_create(scr);
    ui_style_clear_container(s_preview_modal);
    lv_obj_set_pos(s_preview_modal, 0, 0);
    lv_obj_set_size(s_preview_modal, UI_W, UI_H);
    lv_obj_set_style_bg_color(s_preview_modal, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(s_preview_modal, 175, 0);
    lv_obj_add_flag(s_preview_modal, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_move_foreground(s_preview_modal);

    lv_obj_t *card = lv_obj_create(s_preview_modal);
    ui_style_clear_container(card);
    lv_obj_set_style_bg_color(card, UI_COLOR(UI_COL_MODAL), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 20, 0);
    lv_obj_set_size(card, 560, 142);
    lv_obj_center(card);
    lv_obj_set_style_pad_hor(card, 14, 0);
    lv_obj_set_style_pad_ver(card, 10, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    /* Header: filename + size + action buttons */
    lv_obj_t *hdr = lv_obj_create(card);
    ui_style_clear_container(hdr);
    lv_obj_set_size(hdr, 532, 26);
    lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    char sz_str[24];
    a7_files_format_size(entry->size, sz_str, sizeof(sz_str));

    lv_obj_t *title = lv_label_create(hdr);
    lv_obj_set_width(title, 390);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_label_set_text_fmt(title, "%s  (%s)", entry->name, sz_str);
    lv_obj_set_style_text_font(title, UI_FONT_14, 0);
    lv_obj_set_style_text_color(title, UI_COLOR(UI_COL_TEXT), 0);

    lv_obj_t *btns = lv_obj_create(hdr);
    ui_style_clear_container(btns);
    lv_obj_set_size(btns, 134, 24);
    lv_obj_set_flex_flow(btns, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btns, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(btns, 6, 0);

    if (a7_files_is_deletable_path(s_selected_path)) {
        lv_obj_t *del_btn = lv_button_create(btns);
        lv_obj_set_size(del_btn, 58, 24);
        ui_style_button(del_btn, UI_COL_RED, UI_COL_TEXT, 12);
        ui_anim_bind_press_feedback(del_btn);
        lv_obj_add_event_cb(del_btn, on_preview_delete_clicked, LV_EVENT_CLICKED, NULL);
        lv_obj_t *dl = lv_label_create(del_btn);
        lv_label_set_text(dl, "删除");
        lv_obj_center(dl);
    }

    lv_obj_t *cls_btn = lv_button_create(btns);
    lv_obj_set_size(cls_btn, 58, 24);
    ui_style_button(cls_btn, UI_COL_BTN_SEC, UI_COL_TEXT, 12);
    ui_anim_bind_press_feedback(cls_btn);
    lv_obj_add_event_cb(cls_btn, on_preview_close_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cl = lv_label_create(cls_btn);
    lv_label_set_text(cl, "关闭");
    lv_obj_center(cl);

    /* Body: PNM image preview OR text preview OR file info */
    lv_obj_t *body = lv_obj_create(card);
    ui_style_clear_container(body);
    lv_obj_set_size(body, 532, 90);
    lv_obj_set_style_bg_color(body, UI_COLOR(0x141416u), 0);
    lv_obj_set_style_bg_opa(body, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(body, 12, 0);
    lv_obj_set_style_pad_all(body, 6, 0);

    int src_w = 0, src_h = 0;
    if (a7_files_is_pnm_name(entry->name) &&
        a7_files_load_pnm_thumb(s_selected_path, s_thumb_buf,
                                FM_THUMB_W, FM_THUMB_H, &src_w, &src_h)) {
        lv_obj_set_flex_flow(body, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(body, LV_FLEX_ALIGN_SPACE_BETWEEN,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_hor(body, 12, 0);

        lv_obj_t *img = lv_image_create(body);
        lv_image_set_src(img, &s_thumb_dsc);
        lv_obj_set_size(img, FM_THUMB_W, FM_THUMB_H - 6);

        lv_obj_t *meta = lv_label_create(body);
        lv_obj_set_width(meta, 290);
        lv_label_set_long_mode(meta, LV_LABEL_LONG_WRAP);
        lv_label_set_text_fmt(meta, "图像预览 (%dx%d)\n路径: %s\n大小: %llu 字节",
                              src_w, src_h, s_selected_path,
                              (unsigned long long)entry->size);
        lv_obj_set_style_text_font(meta, UI_FONT_14, 0);
        lv_obj_set_style_text_color(meta, UI_COLOR(UI_COL_MUTED), 0);
    } else if (a7_files_is_text_name(entry->name) || entry->size <= 4096u) {
        lv_obj_add_flag(body, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scroll_dir(body, LV_DIR_VER);
        lv_obj_set_scrollbar_mode(body, LV_SCROLLBAR_MODE_AUTO);

        char preview[1536];
        size_t n = a7_files_read_text_preview(s_selected_path, preview, sizeof(preview));
        lv_obj_t *txt = lv_label_create(body);
        lv_obj_set_width(txt, 512);
        lv_label_set_long_mode(txt, LV_LABEL_LONG_WRAP);
        lv_label_set_text(txt, n > 0 ? preview : "(空文件)");
        lv_obj_set_style_text_font(txt, UI_FONT_14, 0);
        lv_obj_set_style_text_color(txt, UI_COLOR(UI_COL_TEXT), 0);
    } else {
        struct tm tm_m;
        char tbuf[64] = "--";
        if (localtime_r(&entry->mtime, &tm_m) != NULL) {
            snprintf(tbuf, sizeof(tbuf), "%04d-%02d-%02d %02d:%02d",
                     tm_m.tm_year + 1900, tm_m.tm_mon + 1, tm_m.tm_mday,
                     tm_m.tm_hour, tm_m.tm_min);
        }
        lv_obj_t *info = lv_label_create(body);
        lv_obj_set_width(info, 512);
        lv_label_set_long_mode(info, LV_LABEL_LONG_WRAP);
        lv_label_set_text_fmt(info,
                              "路径: %s\n大小: %s (%llu 字节)\n修改时间: %s\n提示: 二进制文件不支持内嵌文本预览",
                              s_selected_path, sz_str,
                              (unsigned long long)entry->size, tbuf);
        lv_obj_set_style_text_font(info, UI_FONT_14, 0);
        lv_obj_set_style_text_color(info, UI_COLOR(UI_COL_MUTED), 0);
    }

    if (s_ctx && s_ctx->input) {
        hal_input_set_shade_state(s_ctx->input, ui_shade_is_open(), true);
    }
    ui_anim_modal_in(s_preview_modal, card);
}

static void on_entry_clicked(lv_event_t *e) {
    size_t idx = (size_t)(uintptr_t)lv_event_get_user_data(e);
    if (idx >= s_entry_count) {
        return;
    }
    const a7_file_entry_t *ent = &s_entries[idx];
    if (ent->is_dir) {
        char next[256];
        a7_files_join_path(s_cur_dir, ent->name, next, sizeof(next));
        reload_directory(next);
    } else {
        show_file_preview(ent);
    }
}

static void on_root_clicked(lv_event_t *e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx >= 0 && idx < FM_ROOT_COUNT) {
        reload_directory(k_roots[idx].path);
    }
}

static void on_up_clicked(lv_event_t *e) {
    (void)e;
    char parent[256];
    a7_files_parent_dir(s_cur_dir, parent, sizeof(parent));
    if (strcmp(parent, s_cur_dir) != 0) {
        reload_directory(parent);
    }
}

static void on_refresh_clicked(lv_event_t *e) {
    (void)e;
    reload_directory(s_cur_dir);
    ui_toast_show("目录已刷新", 1100);
}

static void highlight_active_root(void) {
    int best = -1;
    size_t best_len = 0;
    for (int i = 0; i < FM_ROOT_COUNT; i++) {
        size_t len = strlen(k_roots[i].path);
        bool match = false;
        if (len == 1 && k_roots[i].path[0] == '/') {
            match = (s_cur_dir[0] == '/');
        } else if (strncmp(s_cur_dir, k_roots[i].path, len) == 0 &&
                   (s_cur_dir[len] == '\0' || s_cur_dir[len] == '/')) {
            match = true;
        }
        if (match && len > best_len) {
            best = i;
            best_len = len;
        }
    }

    for (int i = 0; i < FM_ROOT_COUNT; i++) {
        if (!s_root_btns[i]) continue;
        bool active = (i == best);
        lv_obj_set_style_bg_color(
            s_root_btns[i],
            UI_COLOR(active ? UI_COL_BLUE : UI_COL_SURFACE_HI), 0);
    }
}

static void reload_directory(const char *path) {
    if (!path || !s_list) {
        return;
    }
    snprintf(s_cur_dir, sizeof(s_cur_dir), "%s", path);
    s_entry_count = a7_files_list(s_cur_dir, s_entries, A7_FILES_MAX_ENTRIES);

    if (s_path_lbl) {
        lv_label_set_text(s_path_lbl, s_cur_dir);
    }
    if (s_count_lbl) {
        lv_label_set_text_fmt(s_count_lbl, "%u项", (unsigned)s_entry_count);
    }
    highlight_active_root();

    lv_obj_clean(s_list);
    lv_obj_scroll_to_y(s_list, 0, LV_ANIM_OFF);

    if (s_entry_count == 0) {
        lv_obj_t *empty = lv_label_create(s_list);
        lv_label_set_text(empty, "此目录为空或无访问权限");
        lv_obj_set_style_text_font(empty, UI_FONT_14, 0);
        lv_obj_set_style_text_color(empty, UI_COLOR(UI_COL_MUTED), 0);
        return;
    }

    for (size_t i = 0; i < s_entry_count; i++) {
        const a7_file_entry_t *e = &s_entries[i];
        lv_obj_t *row = lv_button_create(s_list);
        lv_obj_set_size(row, 462, 28);
        ui_style_button(row, UI_COL_SURFACE_ROW, UI_COL_TEXT, 10);
        ui_anim_bind_press_feedback(row);
        lv_obj_set_style_pad_hor(row, 9, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_add_event_cb(row, on_entry_clicked, LV_EVENT_CLICKED,
                            (void *)(uintptr_t)i);

        lv_obj_t *left = lv_obj_create(row);
        ui_style_clear_container(left);
        lv_obj_remove_flag(left, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(left, 376, 22);
        lv_obj_set_flex_flow(left, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(left, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(left, 7, 0);

        lv_obj_t *ico = lv_label_create(left);
        const char *sym = LV_SYMBOL_FILE;
        uint32_t col = UI_COL_MUTED;
        if (e->is_dir) {
            sym = LV_SYMBOL_DIRECTORY;
            col = UI_COL_ORANGE;
        } else if (a7_files_is_pnm_name(e->name)) {
            sym = LV_SYMBOL_IMAGE;
            col = UI_COL_BLUE;
        }
        lv_label_set_text(ico, sym);
        lv_obj_set_style_text_font(ico, UI_FONT_14, 0);
        lv_obj_set_style_text_color(ico, UI_COLOR(col), 0);

        lv_obj_t *nl = lv_label_create(left);
        lv_obj_set_width(nl, 348);
        lv_label_set_long_mode(nl, LV_LABEL_LONG_DOT);
        lv_label_set_text(nl, e->name);
        lv_obj_set_style_text_font(nl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(nl, UI_COLOR(UI_COL_TEXT), 0);

        lv_obj_t *szl = lv_label_create(row);
        char sz_str[24];
        if (e->is_dir) {
            snprintf(sz_str, sizeof(sz_str), "目录 ›");
        } else {
            a7_files_format_size(e->size, sz_str, sizeof(sz_str));
        }
        lv_label_set_text(szl, sz_str);
        lv_obj_set_style_text_font(szl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(szl, UI_COLOR(e->is_dir ? UI_COL_DIM : UI_COL_MUTED), 0);
    }
}

lv_obj_t *ui_files_create(lv_obj_t *parent, a7_ui_ctx_t *ctx) {
    s_ctx = ctx;

    memset(&s_thumb_dsc, 0, sizeof(s_thumb_dsc));
    s_thumb_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_thumb_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    s_thumb_dsc.header.w = FM_THUMB_W;
    s_thumb_dsc.header.h = FM_THUMB_H;
    s_thumb_dsc.header.stride = FM_THUMB_W * 2;
    s_thumb_dsc.data_size = sizeof(s_thumb_buf);
    s_thumb_dsc.data = (const uint8_t *)s_thumb_buf;

    lv_obj_t *page = lv_obj_create(parent);
    ui_style_clear_container(page);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_set_size(page, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_hor(page, 10, 0);
    lv_obj_set_style_pad_ver(page, 6, 0);
    lv_obj_set_style_pad_column(page, 8, 0);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    /* Left: Quick bookmark rail (124x132) */
    lv_obj_t *rail = lv_obj_create(page);
    ui_style_card(rail, 18);
    lv_obj_remove_flag(rail, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(rail, 124, 132);
    lv_obj_set_style_pad_all(rail, 6, 0);
    lv_obj_set_flex_flow(rail, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(rail, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    for (int i = 0; i < FM_ROOT_COUNT; i++) {
        lv_obj_t *b = lv_button_create(rail);
        lv_obj_set_size(b, 112, 22);
        ui_style_button(b, UI_COL_SURFACE_HI, UI_COL_TEXT, 10);
        ui_anim_bind_press_feedback(b);
        lv_obj_add_event_cb(b, on_root_clicked, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, k_roots[i].label);
        lv_obj_set_style_text_font(l, UI_FONT_14, 0);
        lv_obj_center(l);
        s_root_btns[i] = b;
    }

    /* Right: File browser card (488x132) */
    lv_obj_t *main_card = lv_obj_create(page);
    ui_style_card(main_card, 18);
    lv_obj_remove_flag(main_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(main_card, 488, 132);
    lv_obj_set_style_pad_hor(main_card, 10, 0);
    lv_obj_set_style_pad_ver(main_card, 7, 0);
    lv_obj_set_flex_flow(main_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(main_card, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    /* Path toolbar (468x24) */
    lv_obj_t *bar = lv_obj_create(main_card);
    ui_style_clear_container(bar);
    lv_obj_set_size(bar, 468, 24);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(bar, 6, 0);

    lv_obj_t *up_btn = lv_button_create(bar);
    lv_obj_set_size(up_btn, 58, 22);
    ui_style_button(up_btn, UI_COL_BTN_SEC, UI_COL_TEXT, 11);
    ui_anim_bind_press_feedback(up_btn);
    lv_obj_add_event_cb(up_btn, on_up_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *up_l = lv_label_create(up_btn);
    lv_label_set_text(up_l, "↑ 上级");
    lv_obj_center(up_l);

    s_path_lbl = lv_label_create(bar);
    lv_obj_set_flex_grow(s_path_lbl, 1);
    lv_label_set_long_mode(s_path_lbl, LV_LABEL_LONG_DOT);
    lv_label_set_text(s_path_lbl, "/userdisk");
    lv_obj_set_style_text_font(s_path_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_path_lbl, UI_COLOR(UI_COL_BLUE), 0);

    s_count_lbl = lv_label_create(bar);
    lv_label_set_text(s_count_lbl, "0项");
    lv_obj_set_style_text_font(s_count_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_count_lbl, UI_COLOR(UI_COL_MUTED), 0);

    lv_obj_t *ref_btn = lv_button_create(bar);
    lv_obj_set_size(ref_btn, 46, 22);
    ui_style_button(ref_btn, UI_COL_SURFACE_HI, UI_COL_TEXT, 11);
    ui_anim_bind_press_feedback(ref_btn);
    lv_obj_add_event_cb(ref_btn, on_refresh_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ref_l = lv_label_create(ref_btn);
    lv_label_set_text(ref_l, "刷新");
    lv_obj_center(ref_l);

    /* Scrollable directory list (468x90) */
    s_list = lv_obj_create(main_card);
    ui_style_clear_container(s_list);
    lv_obj_set_size(s_list, 468, 90);
    lv_obj_add_flag(s_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_list, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(s_list, 4, 0);

    return page;
}

void ui_files_on_show(void) {
    reload_directory(s_cur_dir[0] ? s_cur_dir : "/userdisk");
}

void ui_files_on_hide(void) {
    close_preview_modal();
}

void ui_files_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi) {
    (void)hw;
    (void)wifi;
}
