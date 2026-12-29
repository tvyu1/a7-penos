#include "ui/ui_manager.h"
#include "ui/ui_anim.h"
#include "ui/ui_shade.h"
#include "ui/ui_theme.h"
#include "ui/ui_toast.h"
#include "a7_playerd_ctl.h"
#include "a7os/audio.h"
#include "a7os/clipboard.h"
#include "a7os/ime.h"
#include "sys_files.h"
#include "sys_log.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define FM_THUMB_W          200
#define FM_THUMB_H          88
#define FM_ROOT_COUNT       5
#define FM_EDIT_MAX_SZ      16384u
#define FM_SCROLL_CACHE_MAX 16

typedef struct {
    const char *label;
    const char *path;
} fm_root_t;

static const fm_root_t k_roots[FM_ROOT_COUNT] = {
    { "用户盘",   "/userdisk" },
    { "抓拍截图", "/userdisk/a7os/captures" },
    { "数据区",   "/userdata" },
    { "配置数据", "/userdata/a7os" },
    { "根目录",   "/" },
};

typedef struct {
    char    path[256];
    int32_t scroll_y;
} fm_scroll_entry_t;

static a7_ui_ctx_t       *s_ctx = NULL;
static char               s_cur_dir[256] = "/userdisk";
static a7_file_entry_t    s_entries[A7_FILES_MAX_ENTRIES];
static size_t             s_entry_count = 0;

static fm_scroll_entry_t  s_scroll_cache[FM_SCROLL_CACHE_MAX];
static size_t             s_scroll_cache_n = 0;
static bool               s_suppress_next_click = false;

/* Clipboard for cross-directory Copy / Move */
static bool               s_clip_active = false;
static bool               s_clip_is_move = false;
static char               s_clip_path[384];
static char               s_clip_name[128];

static lv_obj_t *s_root_btns[FM_ROOT_COUNT];
static lv_obj_t *s_path_lbl = NULL;
static lv_obj_t *s_count_lbl = NULL;
static lv_obj_t *s_paste_btn = NULL;
static lv_obj_t *s_new_btn = NULL;
static lv_obj_t *s_list = NULL;

/* Active modals (mutually exclusive) */
static lv_obj_t *s_preview_modal = NULL;
static lv_obj_t *s_editor_modal = NULL;
static lv_obj_t *s_name_modal = NULL;
static lv_obj_t *s_active_ime = NULL;

/* Selected item state */
static char      s_selected_path[384];
static char      s_selected_name[128];
static bool      s_selected_is_dir = false;
static uint64_t  s_selected_size = 0;
static time_t    s_selected_mtime = 0;

/* Image preview buffer */
static uint16_t       s_thumb_buf[FM_THUMB_W * FM_THUMB_H];
static lv_image_dsc_t s_thumb_dsc;

/* Async interruptible WAV playback state */
static pthread_t      s_audio_th;
static bool           s_audio_thread_live = false;
static volatile bool  s_audio_playing = false;
static volatile bool  s_audio_cancel = false;
static char           s_audio_path[384];
static lv_obj_t      *s_audio_btn = NULL;
static lv_obj_t      *s_audio_btn_lbl = NULL;
static lv_obj_t      *s_audio_state_lbl = NULL;

/* TXT editor state */
static lv_obj_t *s_edit_ta = NULL;
static lv_obj_t *s_edit_kb = NULL;
static lv_obj_t *s_edit_kb_lbl = NULL;
static bool      s_edit_kb_visible = false;

/* Name prompt modal (Create File / Directory) */
static lv_obj_t      *s_name_ta = NULL;

static void reload_directory(const char *path, bool restore_scroll);
static void show_file_preview(const a7_file_entry_t *entry);
static void show_file_context_menu(const a7_file_entry_t *entry);
static void show_item_details_modal(void);
static void open_text_editor(const char *path, const char *display_name);

/* ---------------- Scroll Position Memory ---------------- */

static void save_current_scroll_pos(void) {
    if (!s_list || s_cur_dir[0] == '\0') return;
    int32_t y = lv_obj_get_scroll_y(s_list);
    if (y < 0) y = 0;

    for (size_t i = 0; i < s_scroll_cache_n; i++) {
        if (strcmp(s_scroll_cache[i].path, s_cur_dir) == 0) {
            s_scroll_cache[i].scroll_y = y;
            return;
        }
    }
    if (s_scroll_cache_n < FM_SCROLL_CACHE_MAX) {
        snprintf(s_scroll_cache[s_scroll_cache_n].path,
                 sizeof(s_scroll_cache[0].path), "%s", s_cur_dir);
        s_scroll_cache[s_scroll_cache_n].scroll_y = y;
        s_scroll_cache_n++;
    } else {
        /* Shift LRU */
        memmove(&s_scroll_cache[0], &s_scroll_cache[1],
                (FM_SCROLL_CACHE_MAX - 1) * sizeof(s_scroll_cache[0]));
        snprintf(s_scroll_cache[FM_SCROLL_CACHE_MAX - 1].path,
                 sizeof(s_scroll_cache[0].path), "%s", s_cur_dir);
        s_scroll_cache[FM_SCROLL_CACHE_MAX - 1].scroll_y = y;
    }
}

static int32_t lookup_saved_scroll_pos(const char *path) {
    if (!path) return 0;
    for (size_t i = 0; i < s_scroll_cache_n; i++) {
        if (strcmp(s_scroll_cache[i].path, path) == 0) {
            return s_scroll_cache[i].scroll_y;
        }
    }
    return 0;
}

static void sync_input_modal_state(void) {
    if (s_ctx && s_ctx->input) {
        bool any_modal = ui_manager_has_modal() ||
                         (s_preview_modal != NULL) ||
                         (s_editor_modal != NULL) ||
                         (s_name_modal != NULL) ||
                         (s_active_ime != NULL);
        hal_input_set_shade_state(s_ctx->input, ui_shade_is_open(), any_modal);
    }
}

static size_t utf8_safe_trunc_len(const char *s, size_t max_bytes) {
    if (!s || max_bytes == 0u) return 0u;
    size_t pos = 0u;
    while (s[pos] != '\0') {
        unsigned char b = (unsigned char)s[pos];
        size_t step = 1u;
        if ((b & 0x80u) == 0u) step = 1u;
        else if ((b & 0xE0u) == 0xC0u) step = 2u;
        else if ((b & 0xF0u) == 0xE0u) step = 3u;
        else if ((b & 0xF8u) == 0xF0u) step = 4u;
        size_t avail = 1u;
        while (avail < step && s[pos + avail] != '\0') {
            avail++;
        }
        if (pos + avail > max_bytes) {
            break;
        }
        pos += avail;
    }
    return pos;
}

static void on_active_ime_deleted(lv_event_t *e) {
    if (s_active_ime == lv_event_get_target_obj(e)) {
        s_active_ime = NULL;
        sync_input_modal_state();
    }
}

static void close_active_ime(void) {
    if (s_active_ime) {
        lv_obj_t *m = s_active_ime;
        s_active_ime = NULL;
        a7_ime_close(m);
    }
    sync_input_modal_state();
}

static lv_obj_t *open_tracked_ime(const a7_ime_opts_t *opts) {
    close_active_ime();
    s_active_ime = a7_ime_open(lv_layer_top(), opts);
    if (s_active_ime) {
        lv_obj_add_event_cb(s_active_ime, on_active_ime_deleted, LV_EVENT_DELETE, NULL);
        sync_input_modal_state();
    }
    return s_active_ime;
}

static void sync_toolbar_buttons(void) {
    bool writable = a7_files_is_writable_dir(s_cur_dir);
    if (s_new_btn) {
        lv_obj_set_style_bg_color(s_new_btn,
                                  UI_COLOR(writable ? UI_COL_BLUE : UI_COL_SURFACE_HI), 0);
    }
    if (s_paste_btn) {
        if (s_clip_active && writable) {
            lv_obj_remove_flag(s_paste_btn, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_paste_btn, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

/* ---------------- Async Audio Preview ---------------- */

static void stop_audio_playback(void) {
    if (s_audio_thread_live) {
        s_audio_cancel = true;
        pthread_join(s_audio_th, NULL);
        s_audio_thread_live = false;
    }
    s_audio_playing = false;
    s_audio_cancel = false;
}

static void sync_audio_btn_ui(void) {
    if (!s_audio_btn || !s_audio_btn_lbl) return;
    if (s_audio_playing) {
        lv_obj_set_style_bg_color(s_audio_btn, UI_COLOR(UI_COL_RED), 0);
        lv_label_set_text(s_audio_btn_lbl, LV_SYMBOL_STOP " 停止播放");
        if (s_audio_state_lbl) {
            lv_label_set_text(s_audio_state_lbl, "状态: 正在播放...");
            lv_obj_set_style_text_color(s_audio_state_lbl, UI_COLOR(UI_COL_GREEN), 0);
        }
    } else {
        lv_obj_set_style_bg_color(s_audio_btn, UI_COLOR(UI_COL_GREEN), 0);
        lv_label_set_text(s_audio_btn_lbl, LV_SYMBOL_PLAY " 播放音频");
        if (s_audio_state_lbl) {
            lv_label_set_text(s_audio_state_lbl, "状态: 已就绪");
            lv_obj_set_style_text_color(s_audio_state_lbl, UI_COLOR(UI_COL_MUTED), 0);
        }
    }
}

static void *audio_play_thread(void *arg) {
    (void)arg;
    (void)a7_playerd_pause_release_audio();
    (void)a7_audio_play_wav_ex(s_audio_path, &s_audio_cancel);
    s_audio_playing = false;
    return NULL;
}

static void on_audio_toggle_clicked(lv_event_t *e) {
    (void)e;
    if (s_audio_playing) {
        stop_audio_playback();
        sync_audio_btn_ui();
        return;
    }
    if (s_audio_thread_live) {
        pthread_join(s_audio_th, NULL);
        s_audio_thread_live = false;
    }
    snprintf(s_audio_path, sizeof(s_audio_path), "%s", s_selected_path);
    s_audio_cancel = false;
    s_audio_playing = true;
    if (pthread_create(&s_audio_th, NULL, audio_play_thread, NULL) == 0) {
        s_audio_thread_live = true;
    } else {
        s_audio_playing = false;
        ui_toast_show("音频播放启动失败", 1500);
    }
    sync_audio_btn_ui();
}

/* ---------------- Modal Closers ---------------- */

static void close_preview_modal(void) {
    stop_audio_playback();
    s_audio_btn = NULL;
    s_audio_btn_lbl = NULL;
    s_audio_state_lbl = NULL;
    if (s_preview_modal) {
        lv_obj_delete(s_preview_modal);
        s_preview_modal = NULL;
    }
    sync_input_modal_state();
}

bool ui_files_get_audio_state(char *out_name, size_t sz, bool *out_playing) {
    if (!s_audio_playing || s_audio_path[0] == '\0') {
        if (out_playing) *out_playing = false;
        return false;
    }
    const char *base = strrchr(s_audio_path, '/');
    base = base ? (base + 1) : s_audio_path;
    if (out_name && sz > 0) snprintf(out_name, sz, "%s", base);
    if (out_playing) *out_playing = true;
    return true;
}

void ui_files_stop_audio(void) {
    stop_audio_playback();
    sync_audio_btn_ui();
}

static void close_editor_modal(void) {
    close_active_ime();
    if (s_editor_modal) {
        lv_obj_delete(s_editor_modal);
        s_editor_modal = NULL;
    }
    s_edit_ta = NULL;
    s_edit_kb = NULL;
    s_edit_kb_lbl = NULL;
    s_edit_kb_visible = false;
    sync_input_modal_state();
}

static void close_name_modal(void) {
    close_active_ime();
    if (s_name_modal) {
        lv_obj_delete(s_name_modal);
        s_name_modal = NULL;
    }
    s_name_ta = NULL;
    sync_input_modal_state();
}

static void close_all_modals(void) {
    close_active_ime();
    close_name_modal();
    close_editor_modal();
    close_preview_modal();
}

/* ---------------- TXT Full-Screen Editor ---------------- */

static void update_editor_layout(void) {
    if (!s_edit_ta || !s_edit_kb) return;
    if (s_edit_kb_visible) {
        lv_obj_set_size(s_edit_ta, 604, 46);
        lv_obj_remove_flag(s_edit_kb, LV_OBJ_FLAG_HIDDEN);
        if (s_edit_kb_lbl) lv_label_set_text(s_edit_kb_lbl, "收起键盘");
    } else {
        lv_obj_add_flag(s_edit_kb, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_size(s_edit_ta, 604, 120);
        if (s_edit_kb_lbl) lv_label_set_text(s_edit_kb_lbl, "键盘");
    }
}

static void on_edit_kb_toggle(lv_event_t *e) {
    (void)e;
    s_edit_kb_visible = !s_edit_kb_visible;
    update_editor_layout();
}

static void on_edit_ta_clicked(lv_event_t *e) {
    (void)e;
    if (!s_edit_kb_visible) {
        s_edit_kb_visible = true;
        update_editor_layout();
    }
}

static void on_edit_kb_event(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CANCEL || code == LV_EVENT_READY) {
        s_edit_kb_visible = false;
        update_editor_layout();
    }
}

static void on_edit_save_clicked(lv_event_t *e) {
    (void)e;
    if (!s_edit_ta) return;
    const char *txt = lv_textarea_get_text(s_edit_ta);
    size_t len = txt ? strlen(txt) : 0u;
    if (a7_files_write_text(s_selected_path, txt ? txt : "", len)) {
        a7_logf("FILES", "saved %s (%u bytes)", s_selected_path, (unsigned)len);
        ui_toast_show("文件已保存", 1500);
        close_editor_modal();
        reload_directory(s_cur_dir, true);
    } else {
        ui_toast_show("保存失败（目录受保护或空间不足）", 2000);
    }
}

static void on_edit_cancel_clicked(lv_event_t *e) {
    (void)e;
    close_editor_modal();
}

static void on_edit_ime_done(bool confirmed, const char *text, void *ud) {
    (void)ud;
    if (!confirmed || !text || text[0] == '\0' || !s_edit_ta) return;
    lv_textarea_add_text(s_edit_ta, text);
}

static void on_edit_pinyin_clicked(lv_event_t *e) {
    (void)e;
    if (!s_edit_ta) return;
    if (s_edit_kb_visible) {
        s_edit_kb_visible = false;
        update_editor_layout();
    }
    a7_ime_opts_t opt;
    memset(&opt, 0, sizeof(opt));
    opt.title = "拼音输入";
    opt.placeholder = "点「拼」输中文，或「粘贴」剪贴板";
    opt.max_len = 512u;
    opt.password_mode = false;
    opt.on_done = on_edit_ime_done;
    (void)open_tracked_ime(&opt);
}

static void on_edit_copy_clicked(lv_event_t *e) {
    (void)e;
    if (!s_edit_ta) return;
    const char *txt = lv_textarea_get_text(s_edit_ta);
    if (!txt || txt[0] == '\0') {
        ui_manager_toast("内容为空", 1200);
        return;
    }
    size_t n = utf8_safe_trunc_len(txt, 500u);
    char clip_buf[501];
    memcpy(clip_buf, txt, n);
    clip_buf[n] = '\0';
    if (a7_clip_set(clip_buf, "files")) {
        ui_manager_toast("已复制到剪贴板", 1500);
    } else {
        ui_manager_toast("复制失败", 1400);
    }
}

static void open_text_editor(const char *path, const char *display_name) {
    if (!path || !a7_files_is_deletable_path(path)) {
        ui_toast_show("系统保护目录禁止编辑", 1800);
        return;
    }
    save_current_scroll_pos();
    close_all_modals();

    lv_obj_t *scr = lv_screen_active();
    if (!scr) return;

    char *buf = (char *)malloc(FM_EDIT_MAX_SZ);
    if (!buf) {
        ui_toast_show("内存不足", 1500);
        return;
    }
    (void)a7_files_read_text_preview(path, buf, FM_EDIT_MAX_SZ);

    s_editor_modal = lv_obj_create(scr);
    ui_style_clear_container(s_editor_modal);
    lv_obj_set_pos(s_editor_modal, 0, 0);
    lv_obj_set_size(s_editor_modal, UI_W, UI_H);
    lv_obj_set_style_bg_color(s_editor_modal, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(s_editor_modal, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_editor_modal, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_move_foreground(s_editor_modal);

    lv_obj_t *card = lv_obj_create(s_editor_modal);
    ui_style_clear_container(card);
    lv_obj_set_style_bg_color(card, UI_COLOR(UI_COL_MODAL), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 14, 0);
    lv_obj_set_size(card, 624, 162);
    lv_obj_center(card);
    lv_obj_set_style_pad_hor(card, 10, 0);
    lv_obj_set_style_pad_ver(card, 6, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    /* Topbar (604x24): explicit widths (308 + 8 + 288 = 604) to avoid clipping */
    lv_obj_t *hdr = lv_obj_create(card);
    ui_style_clear_container(hdr);
    lv_obj_set_size(hdr, 604, 24);
    lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *ttl = lv_label_create(hdr);
    lv_obj_set_width(ttl, 308);
    lv_label_set_long_mode(ttl, LV_LABEL_LONG_DOT);
    lv_label_set_text_fmt(ttl, "编辑: %s", display_name ? display_name : path);
    lv_obj_set_style_text_font(ttl, &a7_font_ft_14, 0);
    lv_obj_set_style_text_color(ttl, UI_COLOR(UI_COL_BLUE), 0);

    lv_obj_t *btns = lv_obj_create(hdr);
    ui_style_clear_container(btns);
    lv_obj_set_size(btns, 288, 24);
    lv_obj_set_flex_flow(btns, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btns, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(btns, 4, 0);

    lv_obj_t *py_btn = lv_button_create(btns);
    lv_obj_set_size(py_btn, 68, 22);
    ui_style_button(py_btn, UI_COL_INDIGO, UI_COL_TEXT, 11);
    ui_anim_bind_press_feedback(py_btn);
    lv_obj_add_event_cb(py_btn, on_edit_pinyin_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *pyl = lv_label_create(py_btn);
    lv_label_set_text(pyl, "拼音输入");
    lv_obj_center(pyl);

    lv_obj_t *cp_btn = lv_button_create(btns);
    lv_obj_set_size(cp_btn, 46, 22);
    ui_style_button(cp_btn, UI_COL_SURFACE_HI, UI_COL_TEXT, 11);
    ui_anim_bind_press_feedback(cp_btn);
    lv_obj_add_event_cb(cp_btn, on_edit_copy_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cpl = lv_label_create(cp_btn);
    lv_label_set_text(cpl, "复制");
    lv_obj_center(cpl);

    lv_obj_t *kb_btn = lv_button_create(btns);
    lv_obj_set_size(kb_btn, 62, 22);
    ui_style_button(kb_btn, UI_COL_SURFACE_HI, UI_COL_TEXT, 11);
    ui_anim_bind_press_feedback(kb_btn);
    lv_obj_add_event_cb(kb_btn, on_edit_kb_toggle, LV_EVENT_CLICKED, NULL);
    s_edit_kb_lbl = lv_label_create(kb_btn);
    lv_label_set_text(s_edit_kb_lbl, "键盘");
    lv_obj_center(s_edit_kb_lbl);

    lv_obj_t *save_btn = lv_button_create(btns);
    lv_obj_set_size(save_btn, 48, 22);
    ui_style_button(save_btn, UI_COL_GREEN, UI_COL_TEXT, 11);
    ui_anim_bind_press_feedback(save_btn);
    lv_obj_add_event_cb(save_btn, on_edit_save_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *sl = lv_label_create(save_btn);
    lv_label_set_text(sl, "保存");
    lv_obj_center(sl);

    lv_obj_t *can_btn = lv_button_create(btns);
    lv_obj_set_size(can_btn, 48, 22);
    ui_style_button(can_btn, UI_COL_BTN_SEC, UI_COL_TEXT, 11);
    ui_anim_bind_press_feedback(can_btn);
    lv_obj_add_event_cb(can_btn, on_edit_cancel_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cl = lv_label_create(can_btn);
    lv_label_set_text(cl, "取消");
    lv_obj_center(cl);

    /* Textarea (FreeType 14px font for full CJK support) */
    s_edit_ta = lv_textarea_create(card);
    lv_obj_set_size(s_edit_ta, 604, 120);
    lv_textarea_set_max_length(s_edit_ta, FM_EDIT_MAX_SZ - 1);
    lv_textarea_set_text(s_edit_ta, buf);
    lv_obj_set_style_bg_color(s_edit_ta, UI_COLOR(0x111114u), 0);
    lv_obj_set_style_bg_opa(s_edit_ta, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(s_edit_ta, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_set_style_text_font(s_edit_ta, &a7_font_ft_14, 0);
    lv_obj_set_style_border_width(s_edit_ta, 1, 0);
    lv_obj_set_style_border_color(s_edit_ta, UI_COLOR(UI_COL_BORDER), 0);
    lv_obj_set_style_radius(s_edit_ta, 10, 0);
    lv_obj_set_style_pad_all(s_edit_ta, 6, 0);
    lv_obj_add_event_cb(s_edit_ta, on_edit_ta_clicked, LV_EVENT_CLICKED, NULL);
    free(buf);

    /* Compact Keyboard (hidden until tapped so full text is readable) */
    s_edit_kb = lv_keyboard_create(card);
    lv_obj_set_size(s_edit_kb, 604, 74);
    lv_keyboard_set_textarea(s_edit_kb, s_edit_ta);
    lv_obj_set_style_bg_color(s_edit_kb, UI_COLOR(0x141418u), 0);
    lv_obj_set_style_pad_all(s_edit_kb, 2, 0);
    lv_obj_set_style_pad_gap(s_edit_kb, 2, 0);
    lv_obj_add_event_cb(s_edit_kb, on_edit_kb_event, LV_EVENT_ALL, NULL);

    s_edit_kb_visible = false;
    update_editor_layout();
    sync_input_modal_state();
}

/* ---------------- Rename via Shared Pinyin IME & Create Modal ---------------- */

static void on_rename_ime_done(bool confirmed, const char *text, void *ud) {
    (void)ud;
    if (!confirmed) return;
    if (!text || text[0] == '\0') {
        ui_manager_toast("名称不能为空", 1400);
        return;
    }
    if (!a7_files_is_valid_name(text)) {
        ui_manager_toast("名称含非法字符", 1500);
        return;
    }
    if (strcmp(text, s_selected_name) == 0) {
        return;
    }
    char out_path[384];
    if (a7_files_rename(s_selected_path, text, out_path, sizeof(out_path))) {
        a7_logf("FILES", "renamed %s -> %s", s_selected_path, out_path);
        ui_manager_toast("重命名成功", 1400);
        reload_directory(s_cur_dir, true);
    } else {
        ui_manager_toast("重命名失败（可能重名或无权限）", 1800);
    }
}

static void open_rename_ime(void) {
    if (!a7_files_is_deletable_path(s_selected_path)) {
        ui_manager_toast("系统保护项禁止重命名", 1600);
        return;
    }
    save_current_scroll_pos();
    close_all_modals();

    a7_ime_opts_t opt;
    memset(&opt, 0, sizeof(opt));
    opt.title = "重命名";
    opt.initial_text = s_selected_name;
    opt.placeholder = "输入新名称 (支持中文拼音)";
    opt.max_len = 96u;
    opt.password_mode = false;
    opt.on_done = on_rename_ime_done;
    (void)open_tracked_ime(&opt);
}

static void submit_create_action(bool create_dir) {
    if (!s_name_ta) return;
    const char *raw = lv_textarea_get_text(s_name_ta);
    if (!raw || raw[0] == '\0') {
        ui_toast_show("名称不能为空", 1400);
        return;
    }
    char name[128];
    snprintf(name, sizeof(name), "%s", raw);
    if (!a7_files_is_valid_name(name)) {
        ui_toast_show("名称含非法字符", 1500);
        return;
    }

    char out_path[384];
    if (create_dir) {
        if (a7_files_create_dir(s_cur_dir, name, out_path, sizeof(out_path))) {
            a7_logf("FILES", "mkdir %s", out_path);
            ui_toast_show("目录已创建", 1400);
            close_name_modal();
            reload_directory(s_cur_dir, true);
        } else {
            ui_toast_show("创建目录失败（可能已存在）", 1800);
        }
    } else {
        if (strchr(name, '.') == NULL && strlen(name) + 4 < sizeof(name)) {
            strcat(name, ".txt");
        }
        if (a7_files_create_file(s_cur_dir, name, out_path, sizeof(out_path))) {
            a7_logf("FILES", "created %s", out_path);
            snprintf(s_selected_path, sizeof(s_selected_path), "%s", out_path);
            snprintf(s_selected_name, sizeof(s_selected_name), "%s", name);
            s_selected_is_dir = false;
            s_selected_size = 0;
            close_name_modal();
            reload_directory(s_cur_dir, true);
            open_text_editor(s_selected_path, s_selected_name);
        } else {
            ui_toast_show("创建文件失败（可能已存在）", 1800);
        }
    }
}

static void on_name_ok_file(lv_event_t *e) {
    (void)e;
    submit_create_action(false);
}

static void on_name_ok_dir(lv_event_t *e) {
    (void)e;
    submit_create_action(true);
}

static void on_name_cancel(lv_event_t *e) {
    (void)e;
    close_name_modal();
}

static void on_create_ime_done(bool confirmed, const char *text, void *ud) {
    (void)ud;
    if (!confirmed || !s_name_ta) return;
    lv_textarea_set_text(s_name_ta, text ? text : "");
}

static void on_create_pinyin_clicked(lv_event_t *e) {
    (void)e;
    if (!s_name_ta) return;
    const char *cur = lv_textarea_get_text(s_name_ta);
    a7_ime_opts_t opt;
    memset(&opt, 0, sizeof(opt));
    opt.title = "新建名称";
    opt.initial_text = (cur && cur[0] != '\0') ? cur : NULL;
    opt.placeholder = "输入文件名或目录名";
    opt.max_len = 96u;
    opt.password_mode = false;
    opt.on_done = on_create_ime_done;
    (void)open_tracked_ime(&opt);
}

static void on_name_kb_event(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_READY) {
        submit_create_action(false);
    } else if (code == LV_EVENT_CANCEL) {
        close_name_modal();
    }
}

static void open_create_modal(const char *initial) {
    save_current_scroll_pos();
    close_all_modals();

    lv_obj_t *scr = lv_screen_active();
    if (!scr) return;

    s_name_modal = lv_obj_create(scr);
    ui_style_clear_container(s_name_modal);
    lv_obj_set_pos(s_name_modal, 0, 0);
    lv_obj_set_size(s_name_modal, UI_W, UI_H);
    lv_obj_set_style_bg_color(s_name_modal, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(s_name_modal, 220, 0);
    lv_obj_add_flag(s_name_modal, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_move_foreground(s_name_modal);

    lv_obj_t *card = lv_obj_create(s_name_modal);
    ui_style_clear_container(card);
    lv_obj_set_style_bg_color(card, UI_COLOR(UI_COL_MODAL), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 14, 0);
    lv_obj_set_size(card, 624, 162);
    lv_obj_center(card);
    lv_obj_set_style_pad_hor(card, 10, 0);
    lv_obj_set_style_pad_ver(card, 6, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    lv_obj_t *top = lv_obj_create(card);
    ui_style_clear_container(top);
    lv_obj_set_size(top, 604, 30);
    lv_obj_set_flex_flow(top, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(top, 6, 0);

    s_name_ta = lv_textarea_create(top);
    lv_textarea_set_one_line(s_name_ta, true);
    lv_textarea_set_max_length(s_name_ta, 96);
    lv_textarea_set_placeholder_text(s_name_ta, "输入文件名或目录名");
    if (initial && initial[0]) {
        lv_textarea_set_text(s_name_ta, initial);
    }
    lv_obj_set_width(s_name_ta, 332);
    lv_obj_set_height(s_name_ta, 28);
    lv_obj_set_style_bg_color(s_name_ta, UI_COLOR(0x111114u), 0);
    lv_obj_set_style_text_color(s_name_ta, UI_COLOR(UI_COL_TEXT), 0);
    lv_obj_set_style_text_font(s_name_ta, &a7_font_ft_14, 0);
    lv_obj_set_style_border_width(s_name_ta, 1, 0);
    lv_obj_set_style_border_color(s_name_ta, UI_COLOR(UI_COL_BLUE), 0);
    lv_obj_set_style_radius(s_name_ta, 8, 0);
    lv_obj_set_style_pad_hor(s_name_ta, 8, 0);
    lv_obj_set_style_pad_ver(s_name_ta, 4, 0);

    lv_obj_t *py_btn = lv_button_create(top);
    lv_obj_set_size(py_btn, 48, 26);
    ui_style_button(py_btn, UI_COL_INDIGO, UI_COL_TEXT, 12);
    ui_anim_bind_press_feedback(py_btn);
    lv_obj_add_event_cb(py_btn, on_create_pinyin_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *pyl = lv_label_create(py_btn);
    lv_label_set_text(pyl, "拼音");
    lv_obj_center(pyl);

    lv_obj_t *f_btn = lv_button_create(top);
    lv_obj_set_size(f_btn, 72, 26);
    ui_style_button(f_btn, UI_COL_BLUE, UI_COL_TEXT, 12);
    ui_anim_bind_press_feedback(f_btn);
    lv_obj_add_event_cb(f_btn, on_name_ok_file, LV_EVENT_CLICKED, NULL);
    lv_obj_t *fl = lv_label_create(f_btn);
    lv_label_set_text(fl, "建TXT");
    lv_obj_center(fl);

    lv_obj_t *d_btn = lv_button_create(top);
    lv_obj_set_size(d_btn, 68, 26);
    ui_style_button(d_btn, UI_COL_ORANGE, UI_COL_TEXT, 12);
    ui_anim_bind_press_feedback(d_btn);
    lv_obj_add_event_cb(d_btn, on_name_ok_dir, LV_EVENT_CLICKED, NULL);
    lv_obj_t *dl = lv_label_create(d_btn);
    lv_label_set_text(dl, "建目录");
    lv_obj_center(dl);

    lv_obj_t *can_btn = lv_button_create(top);
    lv_obj_set_size(can_btn, 56, 26);
    ui_style_button(can_btn, UI_COL_BTN_SEC, UI_COL_TEXT, 12);
    ui_anim_bind_press_feedback(can_btn);
    lv_obj_add_event_cb(can_btn, on_name_cancel, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cl = lv_label_create(can_btn);
    lv_label_set_text(cl, "取消");
    lv_obj_center(cl);

    lv_obj_t *kb = lv_keyboard_create(card);
    lv_obj_set_size(kb, 604, 114);
    lv_keyboard_set_textarea(kb, s_name_ta);
    lv_obj_set_style_bg_color(kb, UI_COLOR(0x141418u), 0);
    lv_obj_set_style_pad_all(kb, 2, 0);
    lv_obj_set_style_pad_gap(kb, 2, 0);
    lv_obj_add_event_cb(kb, on_name_kb_event, LV_EVENT_ALL, NULL);

    sync_input_modal_state();
}

/* ---------------- Common Action Handlers ---------------- */

static void on_preview_close_clicked(lv_event_t *e) {
    (void)e;
    close_preview_modal();
}

static void on_preview_edit_clicked(lv_event_t *e) {
    (void)e;
    open_text_editor(s_selected_path, s_selected_name);
}

static void on_preview_rename_clicked(lv_event_t *e) {
    (void)e;
    open_rename_ime();
}

static void on_delete_confirmed(void *ud) {
    (void)ud;
    if (!a7_files_is_deletable_path(s_selected_path)) {
        ui_toast_show("系统保护目录禁止删除", 1800);
        return;
    }
    if (a7_files_delete(s_selected_path)) {
        a7_logf("FILES", "deleted %s", s_selected_path);
        if (s_clip_active && strcmp(s_clip_path, s_selected_path) == 0) {
            s_clip_active = false;
        }
        ui_toast_show(s_selected_is_dir ? "目录已删除" : "文件已删除", 1500);
        reload_directory(s_cur_dir, true);
    } else {
        ui_toast_show(s_selected_is_dir ? "删除失败（目录非空或无权限）" : "删除失败", 1800);
    }
}

static void on_preview_delete_clicked(lv_event_t *e) {
    (void)e;
    save_current_scroll_pos();
    close_preview_modal();
    const char *base = s_selected_name[0] ? s_selected_name : s_selected_path;
    char body[192];
    snprintf(body, sizeof(body), "确定永久删除 %s「%.100s」？",
             s_selected_is_dir ? "目录" : "文件", base);
    ui_manager_confirm("删除确认", body, "确认删除", true, on_delete_confirmed, NULL);
}

static void on_ctx_open_clicked(lv_event_t *e) {
    (void)e;
    if (s_selected_is_dir) {
        char next[384];
        snprintf(next, sizeof(next), "%s", s_selected_path);
        save_current_scroll_pos();
        close_preview_modal();
        reload_directory(next, true);
    } else {
        a7_file_entry_t tmp;
        memset(&tmp, 0, sizeof(tmp));
        snprintf(tmp.name, sizeof(tmp.name), "%s", s_selected_name);
        tmp.is_dir = false;
        tmp.size = s_selected_size;
        tmp.mtime = s_selected_mtime;
        show_file_preview(&tmp);
    }
}

static void on_ctx_copy_clicked(lv_event_t *e) {
    (void)e;
    if (s_selected_is_dir) {
        ui_toast_show("暂仅支持复制单个文件", 1500);
        return;
    }
    s_clip_active = true;
    s_clip_is_move = false;
    snprintf(s_clip_path, sizeof(s_clip_path), "%s", s_selected_path);
    snprintf(s_clip_name, sizeof(s_clip_name), "%s", s_selected_name);
    close_preview_modal();
    sync_toolbar_buttons();
    char msg[160];
    snprintf(msg, sizeof(msg), "已复制「%.40s」，到目标目录点「粘贴」", s_clip_name);
    ui_toast_show(msg, 2200);
}

static void on_ctx_move_clicked(lv_event_t *e) {
    (void)e;
    if (!a7_files_is_deletable_path(s_selected_path)) {
        ui_toast_show("系统保护项禁止移动", 1600);
        return;
    }
    s_clip_active = true;
    s_clip_is_move = true;
    snprintf(s_clip_path, sizeof(s_clip_path), "%s", s_selected_path);
    snprintf(s_clip_name, sizeof(s_clip_name), "%s", s_selected_name);
    close_preview_modal();
    sync_toolbar_buttons();
    char msg[160];
    snprintf(msg, sizeof(msg), "已剪切「%.40s」，到目标目录点「粘贴」", s_clip_name);
    ui_toast_show(msg, 2200);
}

static void on_ctx_copy_path_clicked(lv_event_t *e) {
    (void)e;
    if (s_selected_path[0] == '\0') return;
    char path_copy[384];
    snprintf(path_copy, sizeof(path_copy), "%s", s_selected_path);
    close_preview_modal();
    if (a7_clip_set(path_copy, "files")) {
        ui_manager_toast("已复制路径", 1400);
    } else {
        ui_manager_toast("复制路径失败", 1400);
    }
}

static void on_ctx_details_clicked(lv_event_t *e) {
    (void)e;
    show_item_details_modal();
}

static void on_paste_clicked(lv_event_t *e) {
    (void)e;
    if (!s_clip_active) return;
    if (!a7_files_is_writable_dir(s_cur_dir)) {
        ui_toast_show("当前目录受保护，无法粘贴", 1600);
        return;
    }
    save_current_scroll_pos();
    char out_path[384];
    bool ok = false;
    if (s_clip_is_move) {
        ok = a7_files_move_path(s_clip_path, s_cur_dir, out_path, sizeof(out_path));
        if (ok) {
            s_clip_active = false;
            ui_toast_show("已移动到当前目录", 1500);
        } else {
            ui_toast_show("移动失败（可能同名或跨区目录）", 1800);
        }
    } else {
        ok = a7_files_copy_file(s_clip_path, s_cur_dir, out_path, sizeof(out_path));
        if (ok) {
            ui_toast_show("已复制粘贴到当前目录", 1500);
        } else {
            ui_toast_show("复制失败", 1600);
        }
    }
    sync_toolbar_buttons();
    if (ok) {
        reload_directory(s_cur_dir, true);
    }
}

/* ---------------- Item Details Modal ---------------- */

static void show_item_details_modal(void) {
    close_all_modals();

    lv_obj_t *scr = lv_screen_active();
    if (!scr) return;

    struct stat st;
    bool has_st = (lstat(s_selected_path, &st) == 0);
    char mode_str[12] = "----------";
    char tbuf[48] = "--";
    if (has_st) {
        a7_files_format_mode(st.st_mode, mode_str);
        struct tm tm_m;
        if (localtime_r(&st.st_mtime, &tm_m) != NULL) {
            snprintf(tbuf, sizeof(tbuf), "%04d-%02d-%02d %02d:%02d:%02d",
                     tm_m.tm_year + 1900, tm_m.tm_mon + 1, tm_m.tm_mday,
                     tm_m.tm_hour, tm_m.tm_min, tm_m.tm_sec);
        }
    }

    const char *kind = "二进制文件";
    if (s_selected_is_dir) kind = "文件夹";
    else if (a7_files_is_image_name(s_selected_name)) kind = "图片文件";
    else if (a7_files_is_audio_name(s_selected_name)) kind = "WAV 音频";
    else if (a7_files_is_text_name(s_selected_name)) kind = "文本 / 配置";

    char sz_str[24];
    a7_files_format_size(s_selected_size, sz_str, sizeof(sz_str));

    s_preview_modal = lv_obj_create(scr);
    ui_style_clear_container(s_preview_modal);
    lv_obj_set_pos(s_preview_modal, 0, 0);
    lv_obj_set_size(s_preview_modal, UI_W, UI_H);
    lv_obj_set_style_bg_color(s_preview_modal, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(s_preview_modal, 180, 0);
    lv_obj_add_flag(s_preview_modal, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_move_foreground(s_preview_modal);

    lv_obj_t *card = lv_obj_create(s_preview_modal);
    ui_style_clear_container(card);
    lv_obj_set_style_bg_color(card, UI_COLOR(UI_COL_MODAL), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 18, 0);
    lv_obj_set_size(card, 560, 140);
    lv_obj_center(card);
    lv_obj_set_style_pad_hor(card, 14, 0);
    lv_obj_set_style_pad_ver(card, 10, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    lv_obj_t *hdr = lv_obj_create(card);
    ui_style_clear_container(hdr);
    lv_obj_set_size(hdr, 532, 24);
    lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *ttl = lv_label_create(hdr);
    lv_obj_set_width(ttl, 470);
    lv_label_set_long_mode(ttl, LV_LABEL_LONG_DOT);
    lv_label_set_text_fmt(ttl, "属性详情 · %s", s_selected_name);
    lv_obj_set_style_text_font(ttl, &a7_font_ft_14, 0);
    lv_obj_set_style_text_color(ttl, UI_COLOR(UI_COL_BLUE), 0);

    lv_obj_t *cls_btn = lv_button_create(hdr);
    lv_obj_set_size(cls_btn, 52, 22);
    ui_style_button(cls_btn, UI_COL_BTN_SEC, UI_COL_TEXT, 11);
    ui_anim_bind_press_feedback(cls_btn);
    lv_obj_add_event_cb(cls_btn, on_preview_close_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cl = lv_label_create(cls_btn);
    lv_label_set_text(cl, "关闭");
    lv_obj_center(cl);

    lv_obj_t *body = lv_obj_create(card);
    ui_style_clear_container(body);
    lv_obj_set_size(body, 532, 88);
    lv_obj_set_style_bg_color(body, UI_COLOR(0x141416u), 0);
    lv_obj_set_style_bg_opa(body, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(body, 12, 0);
    lv_obj_set_style_pad_all(body, 8, 0);

    lv_obj_t *info = lv_label_create(body);
    lv_obj_set_width(info, 514);
    lv_label_set_long_mode(info, LV_LABEL_LONG_WRAP);
    lv_label_set_text_fmt(info,
                          "路径: %s\n类型: %s  ·  权限: %s  ·  %s\n大小: %s (%llu 字节)\n修改时间: %s",
                          s_selected_path, kind, mode_str,
                          a7_files_is_deletable_path(s_selected_path) ? "可删改" : "只读保护",
                          sz_str, (unsigned long long)s_selected_size, tbuf);
    lv_obj_set_style_text_font(info, &a7_font_ft_14, 0);
    lv_obj_set_style_text_color(info, UI_COLOR(UI_COL_TEXT), 0);

    sync_input_modal_state();
    ui_anim_modal_in(s_preview_modal, card);
}

/* ---------------- Long-Press Context Menu Modal ---------------- */

static lv_obj_t *make_ctx_btn(lv_obj_t *parent, int32_t w, int32_t h,
                              const char *txt, uint32_t bg, bool enabled,
                              lv_event_cb_t cb) {
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, w, h);
    ui_style_button(b, bg, UI_COL_TEXT, 14);
    ui_anim_bind_press_feedback(b);
    if (!enabled) {
        lv_obj_add_state(b, LV_STATE_DISABLED);
    } else if (cb) {
        lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    }
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, UI_FONT_14, 0);
    lv_obj_center(l);
    return b;
}

static void show_file_context_menu(const a7_file_entry_t *entry) {
    if (!entry) return;
    save_current_scroll_pos();
    close_all_modals();

    a7_files_join_path(s_cur_dir, entry->name, s_selected_path, sizeof(s_selected_path));
    snprintf(s_selected_name, sizeof(s_selected_name), "%s", entry->name);
    s_selected_is_dir = entry->is_dir;
    s_selected_size = entry->size;
    s_selected_mtime = entry->mtime;

    lv_obj_t *scr = lv_screen_active();
    if (!scr) return;

    bool writable = a7_files_is_deletable_path(s_selected_path);
    bool is_img = !entry->is_dir && a7_files_is_image_name(entry->name);
    bool is_aud = !entry->is_dir && a7_files_is_audio_name(entry->name);
    bool can_edit = !entry->is_dir && writable && !is_img && !is_aud &&
                    (a7_files_is_text_name(entry->name) || entry->size <= 4096u) &&
                    entry->size < FM_EDIT_MAX_SZ;

    s_preview_modal = lv_obj_create(scr);
    ui_style_clear_container(s_preview_modal);
    lv_obj_set_pos(s_preview_modal, 0, 0);
    lv_obj_set_size(s_preview_modal, UI_W, UI_H);
    lv_obj_set_style_bg_color(s_preview_modal, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(s_preview_modal, 180, 0);
    lv_obj_add_flag(s_preview_modal, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_move_foreground(s_preview_modal);

    lv_obj_t *card = lv_obj_create(s_preview_modal);
    ui_style_clear_container(card);
    lv_obj_set_style_bg_color(card, UI_COLOR(UI_COL_MODAL), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 20, 0);
    lv_obj_set_size(card, 560, 134);
    lv_obj_center(card);
    lv_obj_set_style_pad_hor(card, 14, 0);
    lv_obj_set_style_pad_ver(card, 10, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    /* Header (532x24) */
    lv_obj_t *hdr = lv_obj_create(card);
    ui_style_clear_container(hdr);
    lv_obj_set_size(hdr, 532, 24);
    lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    char sz_str[24];
    a7_files_format_size(entry->size, sz_str, sizeof(sz_str));

    lv_obj_t *ttl = lv_label_create(hdr);
    lv_obj_set_width(ttl, 470);
    lv_label_set_long_mode(ttl, LV_LABEL_LONG_DOT);
    if (entry->is_dir) {
        lv_label_set_text_fmt(ttl, LV_SYMBOL_DIRECTORY " %s", entry->name);
    } else {
        lv_label_set_text_fmt(ttl, "%s  (%s)", entry->name, sz_str);
    }
    lv_obj_set_style_text_font(ttl, &a7_font_ft_14, 0);
    lv_obj_set_style_text_color(ttl, UI_COLOR(UI_COL_TEXT), 0);

    lv_obj_t *cls_btn = lv_button_create(hdr);
    lv_obj_set_size(cls_btn, 52, 22);
    ui_style_button(cls_btn, UI_COL_BTN_SEC, UI_COL_TEXT, 11);
    ui_anim_bind_press_feedback(cls_btn);
    lv_obj_add_event_cb(cls_btn, on_preview_close_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cl = lv_label_create(cls_btn);
    lv_label_set_text(cl, "取消");
    lv_obj_center(cl);

    /* Row 1 (532x38): Primary actions */
    lv_obj_t *r1 = lv_obj_create(card);
    ui_style_clear_container(r1);
    lv_obj_set_size(r1, 532, 38);
    lv_obj_set_flex_flow(r1, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r1, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    if (entry->is_dir) {
        (void)make_ctx_btn(r1, 170, 36, LV_SYMBOL_DIRECTORY " 打开目录", UI_COL_BLUE, true, on_ctx_open_clicked);
        (void)make_ctx_btn(r1, 170, 36, LV_SYMBOL_EDIT " 重命名", UI_COL_INDIGO, writable, on_preview_rename_clicked);
        (void)make_ctx_btn(r1, 170, 36, "属性详情", UI_COL_SURFACE_HI, true, on_ctx_details_clicked);
    } else {
        (void)make_ctx_btn(r1, 170, 36,
                           is_aud ? LV_SYMBOL_AUDIO " 播放预览" : (is_img ? LV_SYMBOL_IMAGE " 查看图片" : "打开预览"),
                           UI_COL_BLUE, true, on_ctx_open_clicked);
        (void)make_ctx_btn(r1, 170, 36, LV_SYMBOL_EDIT " 编辑文本", UI_COL_PURPLE, can_edit, on_preview_edit_clicked);
        (void)make_ctx_btn(r1, 170, 36, "重命名", UI_COL_INDIGO, writable, on_preview_rename_clicked);
    }

    /* Row 2 (532x38): Secondary & destructive actions */
    lv_obj_t *r2 = lv_obj_create(card);
    ui_style_clear_container(r2);
    lv_obj_set_size(r2, 532, 38);
    lv_obj_set_flex_flow(r2, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r2, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    if (entry->is_dir) {
        (void)make_ctx_btn(r2, 170, 36, LV_SYMBOL_COPY " 复制路径", UI_COL_GREEN, true, on_ctx_copy_path_clicked);
        (void)make_ctx_btn(r2, 170, 36, "移动目录", UI_COL_ORANGE, writable, on_ctx_move_clicked);
        (void)make_ctx_btn(r2, 170, 36, LV_SYMBOL_TRASH " 删除空目录", UI_COL_RED, writable, on_preview_delete_clicked);
    } else {
        (void)make_ctx_btn(r2, 96, 36, LV_SYMBOL_COPY " 复制", UI_COL_GREEN, true, on_ctx_copy_clicked);
        (void)make_ctx_btn(r2, 108, 36, "复制路径", UI_COL_BLUE, true, on_ctx_copy_path_clicked);
        (void)make_ctx_btn(r2, 92, 36, "移动", UI_COL_ORANGE, writable, on_ctx_move_clicked);
        (void)make_ctx_btn(r2, 108, 36, "属性详情", UI_COL_SURFACE_HI, true, on_ctx_details_clicked);
        (void)make_ctx_btn(r2, 96, 36, LV_SYMBOL_TRASH " 删除", UI_COL_RED, writable, on_preview_delete_clicked);
    }

    sync_input_modal_state();
    ui_anim_modal_in(s_preview_modal, card);
}

/* ---------------- File Preview Modal (Fixed Exact Header Widths) ---------------- */

static void show_file_preview(const a7_file_entry_t *entry) {
    if (!entry) return;
    save_current_scroll_pos();
    close_all_modals();

    a7_files_join_path(s_cur_dir, entry->name, s_selected_path, sizeof(s_selected_path));
    snprintf(s_selected_name, sizeof(s_selected_name), "%s", entry->name);
    s_selected_is_dir = false;
    s_selected_size = entry->size;
    s_selected_mtime = entry->mtime;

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
    lv_obj_set_size(card, 596, 148);
    lv_obj_center(card);
    lv_obj_set_style_pad_hor(card, 14, 0);
    lv_obj_set_style_pad_ver(card, 10, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    bool writable = a7_files_is_deletable_path(s_selected_path);
    bool is_img = a7_files_is_image_name(entry->name);
    bool is_aud = a7_files_is_audio_name(entry->name);
    bool is_txt = (!is_img && !is_aud) && (a7_files_is_text_name(entry->name) || entry->size <= 4096u);
    bool show_edit = writable && is_txt && entry->size < FM_EDIT_MAX_SZ;

    /* Compute EXACT button bar width (zero LV_SIZE_CONTENT clipping!) */
    int32_t btns_w = 50; /* 关闭 */
    if (writable) btns_w += (58 + 5) + (50 + 5); /* 重命名 + 删除 */
    if (show_edit) btns_w += (52 + 5);           /* 编辑 */
    int32_t title_w = 568 - btns_w - 8;

    lv_obj_t *hdr = lv_obj_create(card);
    ui_style_clear_container(hdr);
    lv_obj_set_size(hdr, 568, 26);
    lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    char sz_str[24];
    a7_files_format_size(entry->size, sz_str, sizeof(sz_str));

    lv_obj_t *title = lv_label_create(hdr);
    lv_obj_set_width(title, title_w);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_label_set_text_fmt(title, "%s (%s)", entry->name, sz_str);
    lv_obj_set_style_text_font(title, &a7_font_ft_14, 0);
    lv_obj_set_style_text_color(title, UI_COLOR(UI_COL_TEXT), 0);

    lv_obj_t *btns = lv_obj_create(hdr);
    ui_style_clear_container(btns);
    lv_obj_set_size(btns, btns_w, 24);
    lv_obj_set_flex_flow(btns, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btns, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(btns, 5, 0);

    if (show_edit) {
        lv_obj_t *ed_btn = lv_button_create(btns);
        lv_obj_set_size(ed_btn, 52, 24);
        ui_style_button(ed_btn, UI_COL_BLUE, UI_COL_TEXT, 12);
        ui_anim_bind_press_feedback(ed_btn);
        lv_obj_add_event_cb(ed_btn, on_preview_edit_clicked, LV_EVENT_CLICKED, NULL);
        lv_obj_t *el = lv_label_create(ed_btn);
        lv_label_set_text(el, "编辑");
        lv_obj_center(el);
    }

    if (writable) {
        lv_obj_t *rn_btn = lv_button_create(btns);
        lv_obj_set_size(rn_btn, 58, 24);
        ui_style_button(rn_btn, UI_COL_INDIGO, UI_COL_TEXT, 12);
        ui_anim_bind_press_feedback(rn_btn);
        lv_obj_add_event_cb(rn_btn, on_preview_rename_clicked, LV_EVENT_CLICKED, NULL);
        lv_obj_t *rl = lv_label_create(rn_btn);
        lv_label_set_text(rl, "重命名");
        lv_obj_center(rl);

        lv_obj_t *del_btn = lv_button_create(btns);
        lv_obj_set_size(del_btn, 50, 24);
        ui_style_button(del_btn, UI_COL_RED, UI_COL_TEXT, 12);
        ui_anim_bind_press_feedback(del_btn);
        lv_obj_add_event_cb(del_btn, on_preview_delete_clicked, LV_EVENT_CLICKED, NULL);
        lv_obj_t *dl = lv_label_create(del_btn);
        lv_label_set_text(dl, "删除");
        lv_obj_center(dl);
    }

    lv_obj_t *cls_btn = lv_button_create(btns);
    lv_obj_set_size(cls_btn, 50, 24);
    ui_style_button(cls_btn, UI_COL_BTN_SEC, UI_COL_TEXT, 12);
    ui_anim_bind_press_feedback(cls_btn);
    lv_obj_add_event_cb(cls_btn, on_preview_close_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cl = lv_label_create(cls_btn);
    lv_label_set_text(cl, "关闭");
    lv_obj_center(cl);

    /* Body: Image preview / Audio preview / Text preview / Binary info */
    lv_obj_t *body = lv_obj_create(card);
    ui_style_clear_container(body);
    lv_obj_set_size(body, 568, 96);
    lv_obj_set_style_bg_color(body, UI_COLOR(0x141416u), 0);
    lv_obj_set_style_bg_opa(body, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(body, 12, 0);
    lv_obj_set_style_pad_all(body, 6, 0);

    int src_w = 0, src_h = 0;
    a7_wav_info_t wav_info;
    if (is_img && a7_files_load_image_thumb(s_selected_path, s_thumb_buf,
                                            FM_THUMB_W, FM_THUMB_H, &src_w, &src_h)) {
        lv_obj_set_flex_flow(body, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(body, LV_FLEX_ALIGN_SPACE_BETWEEN,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_hor(body, 12, 0);

        lv_obj_t *img = lv_image_create(body);
        lv_image_set_src(img, &s_thumb_dsc);
        lv_obj_set_size(img, FM_THUMB_W, FM_THUMB_H - 4);

        lv_obj_t *meta = lv_label_create(body);
        lv_obj_set_width(meta, 324);
        lv_label_set_long_mode(meta, LV_LABEL_LONG_WRAP);
        lv_label_set_text_fmt(meta, "图片预览 · %dx%d\n路径: %s\n大小: %s (%llu 字节)",
                              src_w, src_h, s_selected_path, sz_str,
                              (unsigned long long)entry->size);
        lv_obj_set_style_text_font(meta, &a7_font_ft_14, 0);
        lv_obj_set_style_text_color(meta, UI_COLOR(UI_COL_MUTED), 0);
    } else if (is_aud && a7_audio_probe_wav(s_selected_path, &wav_info)) {
        lv_obj_set_flex_flow(body, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(body, LV_FLEX_ALIGN_SPACE_BETWEEN,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_hor(body, 16, 0);

        lv_obj_t *left = lv_obj_create(body);
        ui_style_clear_container(left);
        lv_obj_set_size(left, 360, 80);
        lv_obj_set_flex_flow(left, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(left, LV_FLEX_ALIGN_SPACE_EVENLY,
                              LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

        unsigned dur_t = (wav_info.duration_ms + 50u) / 100u;
        lv_obj_t *fmt_lbl = lv_label_create(left);
        lv_label_set_text_fmt(fmt_lbl, LV_SYMBOL_AUDIO " WAV 音频 · %uHz · %s · %ubit",
                              (unsigned)wav_info.sample_rate,
                              wav_info.channels == 1 ? "单声道" : "双声道",
                              (unsigned)wav_info.bits_per_sample);
        lv_obj_set_style_text_font(fmt_lbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(fmt_lbl, UI_COLOR(UI_COL_TEXT), 0);

        lv_obj_t *dur_lbl = lv_label_create(left);
        lv_label_set_text_fmt(dur_lbl, "时长: %u.%u 秒 · 大小: %s",
                              dur_t / 10u, dur_t % 10u, sz_str);
        lv_obj_set_style_text_font(dur_lbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(dur_lbl, UI_COLOR(UI_COL_BLUE), 0);

        s_audio_state_lbl = lv_label_create(left);
        lv_label_set_text(s_audio_state_lbl, "状态: 已就绪");
        lv_obj_set_style_text_font(s_audio_state_lbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(s_audio_state_lbl, UI_COLOR(UI_COL_MUTED), 0);

        s_audio_btn = lv_button_create(body);
        lv_obj_set_size(s_audio_btn, 148, 44);
        ui_style_button(s_audio_btn, UI_COL_GREEN, UI_COL_TEXT, 18);
        ui_anim_bind_press_feedback(s_audio_btn);
        lv_obj_add_event_cb(s_audio_btn, on_audio_toggle_clicked, LV_EVENT_CLICKED, NULL);
        s_audio_btn_lbl = lv_label_create(s_audio_btn);
        lv_label_set_text(s_audio_btn_lbl, LV_SYMBOL_PLAY " 播放音频");
        lv_obj_set_style_text_font(s_audio_btn_lbl, UI_FONT_14, 0);
        lv_obj_center(s_audio_btn_lbl);
    } else if (is_txt) {
        lv_obj_add_flag(body, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scroll_dir(body, LV_DIR_VER);
        lv_obj_set_scrollbar_mode(body, LV_SCROLLBAR_MODE_AUTO);

        char preview[3072];
        size_t n = a7_files_read_text_preview(s_selected_path, preview, sizeof(preview));
        lv_obj_t *txt = lv_label_create(body);
        lv_obj_set_width(txt, 548);
        lv_label_set_long_mode(txt, LV_LABEL_LONG_WRAP);
        lv_label_set_text(txt, n > 0 ? preview : "(空文件，点右上角「编辑」写入内容)");
        lv_obj_set_style_text_font(txt, &a7_font_ft_14, 0);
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
        lv_obj_set_width(info, 548);
        lv_label_set_long_mode(info, LV_LABEL_LONG_WRAP);
        lv_label_set_text_fmt(info,
                              "路径: %s\n大小: %s (%llu 字节)\n修改时间: %s\n提示: %s",
                              s_selected_path, sz_str,
                              (unsigned long long)entry->size, tbuf,
                              is_img ? "图片格式解码失败或分辨率过大"
                                     : (is_aud ? "仅支持 16-bit PCM WAV 音频预览"
                                               : "二进制文件不支持文本预览"));
        lv_obj_set_style_text_font(info, &a7_font_ft_14, 0);
        lv_obj_set_style_text_color(info, UI_COLOR(UI_COL_MUTED), 0);
    }

    sync_input_modal_state();
    ui_anim_modal_in(s_preview_modal, card);
}

/* ---------------- Directory Browser ---------------- */

static void on_entry_pressed(lv_event_t *e) {
    (void)e;
    s_suppress_next_click = false;
}

static void on_entry_clicked(lv_event_t *e) {
    if (s_suppress_next_click) {
        s_suppress_next_click = false;
        return;
    }
    size_t idx = (size_t)(uintptr_t)lv_event_get_user_data(e);
    if (idx >= s_entry_count) {
        return;
    }
    const a7_file_entry_t *ent = &s_entries[idx];
    if (ent->is_dir) {
        save_current_scroll_pos();
        char next[256];
        a7_files_join_path(s_cur_dir, ent->name, next, sizeof(next));
        reload_directory(next, true);
    } else {
        show_file_preview(ent);
    }
}

static void on_entry_long_pressed(lv_event_t *e) {
    size_t idx = (size_t)(uintptr_t)lv_event_get_user_data(e);
    if (idx >= s_entry_count) {
        return;
    }
    s_suppress_next_click = true;
    show_file_context_menu(&s_entries[idx]);
}

static void on_root_clicked(lv_event_t *e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx >= 0 && idx < FM_ROOT_COUNT) {
        save_current_scroll_pos();
        reload_directory(k_roots[idx].path, true);
    }
}

static void on_up_clicked(lv_event_t *e) {
    (void)e;
    char parent[256];
    a7_files_parent_dir(s_cur_dir, parent, sizeof(parent));
    if (strcmp(parent, s_cur_dir) != 0) {
        save_current_scroll_pos();
        reload_directory(parent, true);
    }
}

static void on_new_clicked(lv_event_t *e) {
    (void)e;
    if (!a7_files_is_writable_dir(s_cur_dir)) {
        ui_toast_show("仅支持在用户盘 / 数据区 / tmp 新建", 1800);
        return;
    }
    open_create_modal("note.txt");
}

static void on_refresh_clicked(lv_event_t *e) {
    (void)e;
    save_current_scroll_pos();
    reload_directory(s_cur_dir, true);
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

static void reload_directory(const char *path, bool restore_scroll) {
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
    sync_toolbar_buttons();
    highlight_active_root();

    lv_obj_clean(s_list);
    lv_obj_scroll_to_y(s_list, 0, LV_ANIM_OFF);

    if (s_entry_count == 0) {
        lv_obj_t *empty = lv_label_create(s_list);
        lv_label_set_text(empty, "此目录为空（可点右上角「+新建」）");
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
        lv_obj_add_event_cb(row, on_entry_pressed, LV_EVENT_PRESSED, NULL);
        lv_obj_add_event_cb(row, on_entry_clicked, LV_EVENT_CLICKED,
                            (void *)(uintptr_t)i);
        lv_obj_add_event_cb(row, on_entry_long_pressed, LV_EVENT_LONG_PRESSED,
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
        } else if (a7_files_is_image_name(e->name)) {
            sym = LV_SYMBOL_IMAGE;
            col = UI_COL_BLUE;
        } else if (a7_files_is_audio_name(e->name)) {
            sym = LV_SYMBOL_AUDIO;
            col = UI_COL_GREEN;
        } else if (a7_files_is_text_name(e->name)) {
            sym = LV_SYMBOL_EDIT;
            col = UI_COL_PURPLE;
        }
        lv_label_set_text(ico, sym);
        lv_obj_set_style_text_font(ico, UI_FONT_14, 0);
        lv_obj_set_style_text_color(ico, UI_COLOR(col), 0);

        lv_obj_t *nl = lv_label_create(left);
        lv_obj_set_width(nl, 348);
        lv_label_set_long_mode(nl, LV_LABEL_LONG_DOT);
        lv_label_set_text(nl, e->name);
        lv_obj_set_style_text_font(nl, &a7_font_ft_14, 0);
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

    if (restore_scroll) {
        int32_t target_y = lookup_saved_scroll_pos(s_cur_dir);
        if (target_y > 0) {
            lv_obj_update_layout(s_list);
            int32_t max_y = lv_obj_get_scroll_bottom(s_list);
            if (max_y < 0) max_y = 0;
            if (target_y > max_y) target_y = max_y;
            lv_obj_scroll_to_y(s_list, target_y, LV_ANIM_OFF);
        }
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
    lv_obj_set_style_pad_column(bar, 4, 0);

    lv_obj_t *up_btn = lv_button_create(bar);
    lv_obj_set_size(up_btn, 52, 22);
    ui_style_button(up_btn, UI_COL_BTN_SEC, UI_COL_TEXT, 11);
    ui_anim_bind_press_feedback(up_btn);
    lv_obj_add_event_cb(up_btn, on_up_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *up_l = lv_label_create(up_btn);
    lv_label_set_text(up_l, "↑上级");
    lv_obj_center(up_l);

    s_path_lbl = lv_label_create(bar);
    lv_obj_set_flex_grow(s_path_lbl, 1);
    lv_label_set_long_mode(s_path_lbl, LV_LABEL_LONG_DOT);
    lv_label_set_text(s_path_lbl, "/userdisk");
    lv_obj_set_style_text_font(s_path_lbl, &a7_font_ft_14, 0);
    lv_obj_set_style_text_color(s_path_lbl, UI_COLOR(UI_COL_BLUE), 0);

    s_count_lbl = lv_label_create(bar);
    lv_label_set_text(s_count_lbl, "0项");
    lv_obj_set_style_text_font(s_count_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_count_lbl, UI_COLOR(UI_COL_MUTED), 0);

    s_paste_btn = lv_button_create(bar);
    lv_obj_set_size(s_paste_btn, 46, 22);
    ui_style_button(s_paste_btn, UI_COL_GREEN, UI_COL_TEXT, 11);
    ui_anim_bind_press_feedback(s_paste_btn);
    lv_obj_add_event_cb(s_paste_btn, on_paste_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *pl = lv_label_create(s_paste_btn);
    lv_label_set_text(pl, "粘贴");
    lv_obj_center(pl);
    lv_obj_add_flag(s_paste_btn, LV_OBJ_FLAG_HIDDEN);

    s_new_btn = lv_button_create(bar);
    lv_obj_set_size(s_new_btn, 50, 22);
    ui_style_button(s_new_btn, UI_COL_BLUE, UI_COL_TEXT, 11);
    ui_anim_bind_press_feedback(s_new_btn);
    lv_obj_add_event_cb(s_new_btn, on_new_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *nl = lv_label_create(s_new_btn);
    lv_label_set_text(nl, "+新建");
    lv_obj_center(nl);

    lv_obj_t *ref_btn = lv_button_create(bar);
    lv_obj_set_size(ref_btn, 44, 22);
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
    reload_directory(s_cur_dir[0] ? s_cur_dir : "/userdisk", true);
}

void ui_files_on_hide(void) {
    save_current_scroll_pos();
    close_all_modals();
}

bool ui_files_on_back(void) {
    if (s_active_ime) {
        close_active_ime();
        return true;
    }
    if (s_name_modal) {
        close_name_modal();
        return true;
    }
    if (s_editor_modal) {
        close_editor_modal();
        return true;
    }
    if (s_preview_modal) {
        close_preview_modal();
        return true;
    }
    char parent[256];
    a7_files_parent_dir(s_cur_dir, parent, sizeof(parent));
    if (strcmp(parent, s_cur_dir) != 0) {
        save_current_scroll_pos();
        reload_directory(parent, true);
        return true;
    }
    return false;
}

void ui_files_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi) {
    (void)hw;
    (void)wifi;
    if (s_audio_thread_live && !s_audio_playing) {
        pthread_join(s_audio_th, NULL);
        s_audio_thread_live = false;
        sync_audio_btn_ui();
    }
}
