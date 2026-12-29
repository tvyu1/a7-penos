/*
 * A7-PenOS System Settings Center (MIUIX Dark, 640x172)
 *
 * 5 categories on left navigation rail:
 *  0. 显示省电: auto-sleep timeout, MIUIX animations, perf overlay, brightness presets
 *  1. 扫描与AI: persistent ocr.conf (multi_line, ten_line, math/format), asr.conf provider,
 *              and masked /userdata/a7os/ai.conf status summary
 *  2. 应用管理: lists built-in & user apps, refresh desktop cards, safe uninstall of user apps
 *  3. 时间存储: live clock + one-tap NTP/HTTP sync, /userdata & /userdisk bars, cache cleanup
 *  4. 关于本机: A7-PenOS v2.1.0, slot, kernel, hardware capabilities & device SN
 */
#include "ui/ui_manager.h"
#include "ui/ui_anim.h"
#include "ui/ui_perf_overlay.h"
#include "ui/ui_theme.h"
#include "a7os/ime.h"
#include "a7os/system.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SETTINGS_TAB_COUNT 5

static a7_ui_ctx_t *s_ctx = NULL;
static int s_active_tab = 0;

static lv_obj_t *s_tab_btns[SETTINGS_TAB_COUNT];
static lv_obj_t *s_tab_views[SETTINGS_TAB_COUNT];

/* Tab 0: Display & Power */
static lv_obj_t *s_sleep_btns[4];
static const int s_sleep_vals[4] = { 30, 60, 180, 0 };
static lv_obj_t *s_anim_btn = NULL;
static lv_obj_t *s_anim_lbl = NULL;
static lv_obj_t *s_ov_btn = NULL;
static lv_obj_t *s_ov_lbl = NULL;
static lv_obj_t *s_lock_btn = NULL;
static lv_obj_t *s_lock_lbl = NULL;

/* Tab 1: Scan & AI */
static bool s_ocr_multi = true;
static bool s_ocr_tenline = true;
static bool s_ocr_math = false;
static char s_ocr_fmt[16] = "plain";
static char s_asr_prov[24] = "youdao_ws";
static lv_obj_t *s_btn_multi = NULL;
static lv_obj_t *s_lbl_multi = NULL;
static lv_obj_t *s_btn_ten = NULL;
static lv_obj_t *s_lbl_ten = NULL;
static lv_obj_t *s_btn_math = NULL;
static lv_obj_t *s_lbl_math = NULL;
static lv_obj_t *s_btn_asr = NULL;
static lv_obj_t *s_lbl_asr = NULL;
static lv_obj_t *s_ai_info_lbl = NULL;

/* Tab 2: App Manager */
static lv_obj_t *s_apps_hdr_lbl = NULL;
static lv_obj_t *s_apps_list = NULL;
static a7_app_manifest_t s_apps_cache[A7_MAX_EXTERNAL_APPS];
static size_t s_apps_cnt = 0;
static char s_pending_uninstall_id[64] = {0};

/* Tab 3: Time & Storage */
static lv_obj_t *s_time_lbl = NULL;
static lv_obj_t *s_ud_bar = NULL;
static lv_obj_t *s_ud_lbl = NULL;
static lv_obj_t *s_dk_bar = NULL;
static lv_obj_t *s_dk_lbl = NULL;

/* Tab 4: About */
static lv_obj_t *s_about_lbl = NULL;

/* ---------------- Lightweight KV Conf Helpers (Pure C, zero libstdc++) ---------------- */

static void trim_line(char *s) {
    char *p = s;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (p != s) memmove(s, p, strlen(p) + 1u);
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) {
        s[--n] = '\0';
    }
}

static bool kv_read_val(const char *path, const char *key, char *out, size_t out_sz) {
    if (out && out_sz > 0) out[0] = '\0';
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    char line[512];
    bool found = false;
    while (fgets(line, sizeof(line), fp) != NULL) {
        trim_line(line);
        if (line[0] == '\0' || line[0] == '#') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = line;
        char *v = eq + 1;
        trim_line(k);
        trim_line(v);
        if (strcmp(k, key) == 0) {
            snprintf(out, out_sz, "%s", v);
            found = true;
            break;
        }
    }
    fclose(fp);
    return found;
}

static bool kv_set_val(const char *path, const char *key, const char *val) {
    FILE *fp = fopen(path, "rb");
    char *buf = (char *)calloc(1, 8192u);
    if (!buf) { if (fp) fclose(fp); return false; }

    /* Strip CR/LF from value to prevent KV config injection */
    char clean_val[512];
    size_t cv = 0;
    for (const char *p = val; p && *p && cv + 1 < sizeof(clean_val); p++) {
        if (*p != '\r' && *p != '\n') clean_val[cv++] = *p;
    }
    clean_val[cv] = '\0';

    bool replaced = false;
    size_t pos = 0;
    if (fp) {
        char line[512];
        while (fgets(line, sizeof(line), fp) != NULL) {
            char copy[512];
            snprintf(copy, sizeof(copy), "%s", line);
            trim_line(copy);
            char *eq = (copy[0] && copy[0] != '#') ? strchr(copy, '=') : NULL;
            if (eq) {
                *eq = '\0';
                trim_line(copy);
                if (strcmp(copy, key) == 0) {
                    if (pos + 2u < 8192u) {
                        int wn = snprintf(buf + pos, 8192u - pos, "%s=%s\n", key, clean_val);
                        if (wn > 0) {
                            pos += ((size_t)wn < 8192u - pos) ? (size_t)wn : (8192u - pos - 1u);
                        }
                    }
                    replaced = true;
                    continue;
                }
            }
            size_t l = strlen(line);
            if (pos + l + 2u < 8192u) {
                memcpy(buf + pos, line, l);
                pos += l;
                if (l == 0 || line[l - 1] != '\n') buf[pos++] = '\n';
                buf[pos] = '\0';
            }
        }
        fclose(fp);
    }
    if (!replaced && pos + 2u < 8192u) {
        int wn = snprintf(buf + pos, 8192u - pos, "%s=%s\n", key, clean_val);
        if (wn > 0) {
            pos += ((size_t)wn < 8192u - pos) ? (size_t)wn : (8192u - pos - 1u);
        }
    }

    (void)mkdir("/userdata/a7os", 0755);
    mode_t mode = (strstr(path, "ai.conf") != NULL) ? 0600 : 0644;
    char tmp_path[192];
    int tpn = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    if (tpn <= 0 || (size_t)tpn >= sizeof(tmp_path)) { free(buf); return false; }
    int wfd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (wfd < 0) { free(buf); return false; }
    bool ok = true;
    size_t sent = 0;
    while (sent < pos) {
        ssize_t w = write(wfd, buf + sent, pos - sent);
        if (w < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        if (w == 0) {
            ok = false;
            break;
        }
        sent += (size_t)w;
    }
    if (ok) (void)fsync(wfd);
    if (close(wfd) != 0) ok = false;
    if (!ok || rename(tmp_path, path) != 0) {
        (void)unlink(tmp_path);
        ok = false;
    }
    free(buf);
    return ok;
}

static void mask_secret(const char *key, char *out, size_t sz) {
    if (!key || key[0] == '\0') { snprintf(out, sz, "未配置"); return; }
    size_t n = strlen(key);
    if (n <= 8u) { snprintf(out, sz, "已配置"); return; }
    snprintf(out, sz, "%.3s****%.4s", key, key + (n - 4u));
}

static void save_shell_prefs(void) {
    if (!s_ctx) return;
    a7_prefs_t p;
    a7_prefs_defaults(&p);
    (void)a7_prefs_load(s_ctx->hw.is_stage2, &p);
    p.idle_timeout_sec = s_ctx->idle_timeout_sec;
    p.anim_enabled = ui_anim_is_enabled();
    p.perf_overlay_enabled = ui_perf_overlay_is_enabled();
    p.last_brightness = sys_hw_get_brightness();
    p.lockscreen_enabled = s_ctx->lockscreen_enabled;
    p.power_profile = s_ctx->power_profile;
    (void)a7_prefs_save(s_ctx->hw.is_stage2, &p);
}

static bool run_bg_cmd(const char *exe, const char *arg1, const char *arg2) {
    if (!exe || access(exe, X_OK) != 0) return false;
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        pid_t pid2 = fork();
        if (pid2 == 0) {
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) { (void)dup2(dn, 0); (void)dup2(dn, 1); (void)dup2(dn, 2); if (dn > 2) close(dn); }
            char *argv[4] = { (char *)exe, (char *)arg1, (char *)arg2, NULL };
            execv(exe, argv);
            _exit(127);
        }
        _exit(0);
    }
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    return true;
}

static bool run_sync_cmd(const char *exe, const char *arg1, const char *arg2) {
    if (!exe || access(exe, X_OK) != 0) return false;
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { (void)dup2(dn, 0); (void)dup2(dn, 1); (void)dup2(dn, 2); if (dn > 2) close(dn); }
        char *argv[4] = { (char *)exe, (char *)arg1, (char *)arg2, NULL };
        execv(exe, argv);
        _exit(127);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

/* ---------------- Tab Refresh Helpers ---------------- */

static void refresh_tab_display(void) {
    int cur = s_ctx ? s_ctx->idle_timeout_sec : 60;
    for (int i = 0; i < 4; i++) {
        if (!s_sleep_btns[i]) continue;
        bool act = (s_sleep_vals[i] == cur);
        lv_obj_set_style_bg_color(s_sleep_btns[i],
                                  UI_COLOR(act ? UI_COL_BLUE : UI_COL_SURFACE_HI), 0);
    }
    bool anim = ui_anim_is_enabled();
    if (s_anim_btn && s_anim_lbl) {
        lv_obj_set_style_bg_color(s_anim_btn, UI_COLOR(anim ? UI_COL_GREEN : UI_COL_SURFACE_HI), 0);
        lv_label_set_text(s_anim_lbl, anim ? "动效: 开" : "动效: 关");
    }
    bool ov = ui_perf_overlay_is_enabled();
    if (s_ov_btn && s_ov_lbl) {
        lv_obj_set_style_bg_color(s_ov_btn, UI_COLOR(ov ? UI_COL_INDIGO : UI_COL_SURFACE_HI), 0);
        lv_label_set_text(s_ov_lbl, ov ? "悬浮监控: 开" : "悬浮监控: 关");
    }
    bool lk = s_ctx && s_ctx->lockscreen_enabled;
    if (s_lock_btn && s_lock_lbl) {
        lv_obj_set_style_bg_color(s_lock_btn, UI_COLOR(lk ? UI_COL_BLUE : UI_COL_SURFACE_HI), 0);
        lv_label_set_text(s_lock_lbl, lk ? "锁屏: 开" : "锁屏: 关");
    }
}

static void refresh_tab_scan_ai(void) {
    char v[192] = {0};
    if (kv_read_val("/userdata/a7os/ocr.conf", "multi_line", v, sizeof(v))) s_ocr_multi = (v[0] == '1');
    if (kv_read_val("/userdata/a7os/ocr.conf", "ten_line", v, sizeof(v)))   s_ocr_tenline = (v[0] == '1');
    if (kv_read_val("/userdata/a7os/ocr.conf", "math_mode", v, sizeof(v)))  s_ocr_math = (v[0] == '1');
    if (kv_read_val("/userdata/a7os/ocr.conf", "format", v, sizeof(v)) && v[0]) {
        snprintf(s_ocr_fmt, sizeof(s_ocr_fmt), "%s", v);
    }
    if (kv_read_val("/userdata/a7os/asr.conf", "provider", v, sizeof(v)) && v[0]) {
        snprintf(s_asr_prov, sizeof(s_asr_prov), "%s", v);
    }

    if (s_btn_multi && s_lbl_multi) {
        lv_obj_set_style_bg_color(s_btn_multi, UI_COLOR(s_ocr_multi ? UI_COL_BLUE : UI_COL_SURFACE_HI), 0);
        lv_label_set_text(s_lbl_multi, s_ocr_multi ? "多行: 开" : "多行: 关");
    }
    if (s_btn_ten && s_lbl_ten) {
        lv_obj_set_style_bg_color(s_btn_ten, UI_COLOR(s_ocr_tenline ? UI_COL_GREEN : UI_COL_SURFACE_HI), 0);
        lv_label_set_text(s_lbl_ten, s_ocr_tenline ? "十行: 开" : "十行: 关");
    }
    if (s_btn_math && s_lbl_math) {
        lv_obj_set_style_bg_color(s_btn_math, UI_COLOR(s_ocr_math ? UI_COL_INDIGO : UI_COL_SURFACE_HI), 0);
        if (!s_ocr_math) lv_label_set_text(s_lbl_math, "数学: 关");
        else if (strcmp(s_ocr_fmt, "latex") == 0) lv_label_set_text(s_lbl_math, "数学: TeX");
        else if (strcmp(s_ocr_fmt, "markdown") == 0) lv_label_set_text(s_lbl_math, "数学: MD");
        else lv_label_set_text(s_lbl_math, "数学: 纯");
    }
    if (s_btn_asr && s_lbl_asr) {
        const char *an = (strcmp(s_asr_prov, "youdao_ws") == 0) ? "语音: 有道云"
                         : ((strcmp(s_asr_prov, "openai_compat") == 0) ? "语音: OpenAI" : "语音: 仅录音");
        lv_obj_set_style_bg_color(s_btn_asr, UI_COLOR(UI_COL_SURFACE_HI), 0);
        lv_label_set_text(s_lbl_asr, an);
    }

    if (s_ai_info_lbl) {
        char url[160] = {0}, key[128] = {0}, model[64] = {0}, vmodel[64] = {0}, mkey[32] = {0};
        (void)kv_read_val("/userdata/a7os/ai.conf", "base_url", url, sizeof(url));
        (void)kv_read_val("/userdata/a7os/ai.conf", "api_key", key, sizeof(key));
        (void)kv_read_val("/userdata/a7os/ai.conf", "model", model, sizeof(model));
        (void)kv_read_val("/userdata/a7os/ai.conf", "vision_model", vmodel, sizeof(vmodel));
        mask_secret(key, mkey, sizeof(mkey));
        lv_label_set_text_fmt(s_ai_info_lbl,
                              "OpenAI 接口: %s\n模型: %s  视觉: %s  密钥: %s",
                              url[0] ? url : "未配置 (/userdata/a7os/ai.conf)",
                              model[0] ? model : "-",
                              vmodel[0] ? vmodel : "同主模型",
                              mkey);
    }
}

static char s_ime_ai_key[32];

static void on_ai_ime_done(bool confirmed, const char *text, void *ud) {
    (void)ud;
    if (!confirmed || !s_ime_ai_key[0]) return;
    (void)mkdir("/userdata/a7os", 0755);
    bool ok = kv_set_val("/userdata/a7os/ai.conf", s_ime_ai_key, text ? text : "");
    (void)chmod("/userdata/a7os/ai.conf", 0600);
    refresh_tab_scan_ai();
    ui_manager_toast(ok ? "AI 配置已加密权限(0600)保存" : "保存失败", 1600);
}

static void on_edit_ai_field_clicked(lv_event_t *e) {
    int field = (int)(intptr_t)lv_event_get_user_data(e);
    const char *key = "base_url";
    const char *title = "AI 接口地址";
    const char *ph = "https://api.openai.com/v1";
    bool pwd = false;
    if (field == 1) {
        key = "model";
        title = "默认 AI 模型";
        ph = "gpt-4o-mini / deepseek-chat";
    } else if (field == 2) {
        key = "api_key";
        title = "API 密钥";
        ph = "sk-...";
        pwd = true;
    }
    snprintf(s_ime_ai_key, sizeof(s_ime_ai_key), "%s", key);
    char cur[192] = {0};
    (void)kv_read_val("/userdata/a7os/ai.conf", key, cur, sizeof(cur));

    a7_ime_opts_t opt;
    memset(&opt, 0, sizeof(opt));
    opt.title = title;
    opt.initial_text = cur;
    opt.placeholder = ph;
    opt.max_len = 191;
    opt.password_mode = pwd;
    opt.on_done = on_ai_ime_done;
    (void)a7_ime_open(lv_layer_top(), &opt);
}

static void refresh_tab_apps(void);

static void do_confirm_uninstall(void *ud) {
    (void)ud;
    if (s_pending_uninstall_id[0] == '\0') return;
    bool ok = run_sync_cmd("/usr/bin/a7-pkg", "remove", s_pending_uninstall_id);
    if (!ok) {
        /* Fallback direct rm -rf only inside /userdisk/a7os/apps/<id> */
        if (strchr(s_pending_uninstall_id, '/') == NULL &&
            strstr(s_pending_uninstall_id, "..") == NULL) {
            char p[192];
            snprintf(p, sizeof(p), "/userdisk/a7os/apps/%s", s_pending_uninstall_id);
            ok = run_sync_cmd("/bin/rm", "-rf", p);
        }
    }
    s_pending_uninstall_id[0] = '\0';
    (void)ui_home_reload_apps();
    refresh_tab_apps();
    ui_manager_toast(ok ? "已卸载应用并刷新桌面" : "卸载失败", 1600);
}

static void on_uninstall_app_clicked(lv_event_t *e) {
    size_t idx = (size_t)(uintptr_t)lv_event_get_user_data(e);
    if (idx >= s_apps_cnt) return;
    snprintf(s_pending_uninstall_id, sizeof(s_pending_uninstall_id), "%s", s_apps_cache[idx].id);
    char body[160];
    snprintf(body, sizeof(body), "确定卸载第三方应用「%s」(%s)？",
             s_apps_cache[idx].name[0] ? s_apps_cache[idx].name : s_apps_cache[idx].id,
             s_apps_cache[idx].id);
    ui_manager_confirm("卸载应用", body, "确认卸载", true, do_confirm_uninstall, NULL);
}

static void refresh_tab_apps(void) {
    if (!s_apps_list) return;
    lv_obj_clean(s_apps_list);
    s_apps_cnt = app_runner_scan_all(s_apps_cache, A7_MAX_EXTERNAL_APPS);
    if (s_apps_hdr_lbl) {
        lv_label_set_text_fmt(s_apps_hdr_lbl, "已安装应用 (%u)", (unsigned)s_apps_cnt);
    }

    if (s_apps_cnt == 0) {
        lv_obj_t *empty = lv_label_create(s_apps_list);
        lv_label_set_text(empty, "暂无应用，可通过 a7-pkg install 安装 .a7pkg 应用包");
        lv_obj_set_style_text_font(empty, UI_FONT_14, 0);
        lv_obj_set_style_text_color(empty, UI_COLOR(UI_COL_MUTED), 0);
        return;
    }

    for (size_t i = 0; i < s_apps_cnt; i++) {
        bool is_user = (strncmp(s_apps_cache[i].exec_path, "/userdisk/", 10) == 0);
        lv_obj_t *row = lv_obj_create(s_apps_list);
        ui_style_clear_container(row);
        lv_obj_set_size(row, 472, 30);
        lv_obj_set_style_bg_color(row, UI_COLOR(UI_COL_SURFACE_ROW), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(row, 10, 0);
        lv_obj_set_style_pad_hor(row, 10, 0);
        lv_obj_set_style_pad_right(row, 14, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

        lv_obj_t *lbl = lv_label_create(row);
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
        lv_obj_set_width(lbl, is_user ? 350 : 390);
        lv_label_set_text_fmt(lbl, "%s  v%s  [%s]",
                              s_apps_cache[i].name[0] ? s_apps_cache[i].name : s_apps_cache[i].id,
                              s_apps_cache[i].version[0] ? s_apps_cache[i].version : "1.0",
                              is_user ? "用户" : "内置");
        lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(lbl, UI_COLOR(UI_COL_TEXT), 0);

        if (is_user) {
            lv_obj_t *ubtn = lv_button_create(row);
            lv_obj_set_size(ubtn, 56, 22);
            ui_style_button(ubtn, UI_COL_RED, UI_COL_TEXT, 10);
            ui_anim_bind_press_feedback(ubtn);
            lv_obj_add_event_cb(ubtn, on_uninstall_app_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
            lv_obj_t *ul = lv_label_create(ubtn);
            lv_label_set_text(ul, "卸载");
            lv_obj_set_style_text_font(ul, UI_FONT_14, 0);
            lv_obj_center(ul);
        } else {
            lv_obj_t *tag = lv_label_create(row);
            lv_label_set_text(tag, "系统保护");
            lv_obj_set_style_text_font(tag, UI_FONT_14, 0);
            lv_obj_set_style_text_color(tag, UI_COLOR(UI_COL_MUTED), 0);
        }
    }
}

static void refresh_tab_storage(void) {
    if (s_time_lbl) {
        time_t now_t = time(NULL);
        struct tm tm_now;
        if (localtime_r(&now_t, &tm_now) != NULL) {
            lv_label_set_text_fmt(s_time_lbl, "系统时间: %04d-%02d-%02d %02d:%02d:%02d",
                                  tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday,
                                  tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec);
        }
    }
    struct statvfs st;
    if (s_ud_bar && s_ud_lbl) {
        if (statvfs("/userdata", &st) == 0 && st.f_blocks > 0) {
            unsigned long tot = (unsigned long)(((uint64_t)st.f_blocks * st.f_frsize) / (1024ULL * 1024ULL));
            unsigned long avail = (unsigned long)(((uint64_t)st.f_bavail * st.f_frsize) / (1024ULL * 1024ULL));
            unsigned long used = (tot > avail) ? (tot - avail) : 0;
            int pct = tot ? (int)((used * 100UL) / tot) : 0;
            lv_bar_set_value(s_ud_bar, pct, LV_ANIM_OFF);
            lv_label_set_text_fmt(s_ud_lbl, "/userdata  已用 %luM / %luM (余 %luM)", used, tot, avail);
        } else {
            lv_bar_set_value(s_ud_bar, 0, LV_ANIM_OFF);
            lv_label_set_text(s_ud_lbl, "/userdata  未挂载");
        }
    }
    if (s_dk_bar && s_dk_lbl) {
        if (statvfs("/userdisk", &st) == 0 && st.f_blocks > 0) {
            unsigned long tot = (unsigned long)(((uint64_t)st.f_blocks * st.f_frsize) / (1024ULL * 1024ULL));
            unsigned long avail = (unsigned long)(((uint64_t)st.f_bavail * st.f_frsize) / (1024ULL * 1024ULL));
            unsigned long used = (tot > avail) ? (tot - avail) : 0;
            int pct = tot ? (int)((used * 100UL) / tot) : 0;
            lv_bar_set_value(s_dk_bar, pct, LV_ANIM_OFF);
            lv_label_set_text_fmt(s_dk_lbl, "/userdisk  已用 %luM / %luM (余 %.1fG)",
                                  used, tot, (double)avail / 1024.0);
        } else {
            lv_bar_set_value(s_dk_bar, 0, LV_ANIM_OFF);
            lv_label_set_text(s_dk_lbl, "/userdisk  未挂载");
        }
    }
}

static void refresh_tab_about(void) {
    if (!s_about_lbl) return;
    a7_hw_caps_t caps;
    a7_sys_probe_caps(&caps);
    struct utsname uts;
    memset(&uts, 0, sizeof(uts));
    (void)uname(&uts);
    const char *slot_str = (s_ctx && s_ctx->hw.is_stage2) ? "B槽 独立双系统" : "A槽 安全试用";
    lv_label_set_text_fmt(s_about_lbl,
                          "系统版本: A7-PenOS v2.1.0 (%s)\n"
                          "内核架构: %s %s (RV1106G NEON)\n"
                          "设备序号: %s\n"
                          "硬件能力: 扫描头[%s] NPU[%s] RGA[%s] 音频[%s] RTC[%s]\n"
                          "开源底座: LVGL 9.2.2 · 纯C 100fps拼图 · 原生ASR · OpenAI SDK",
                          slot_str,
                          uts.sysname[0] ? uts.sysname : "Linux",
                          uts.release[0] ? uts.release : "5.10",
                          caps.device_sn,
                          caps.has_scanner ? "就绪" : "无",
                          caps.has_npu ? "就绪" : "无",
                          caps.has_rga ? "就绪" : "无",
                          (caps.has_audio_out && caps.has_audio_in) ? "录播" : "部分",
                          caps.has_rtc ? "就绪" : "无");
}

static void show_tab(int idx) {
    if (idx < 0 || idx >= SETTINGS_TAB_COUNT) return;
    s_active_tab = idx;
    for (int i = 0; i < SETTINGS_TAB_COUNT; i++) {
        if (s_tab_btns[i]) {
            lv_obj_set_style_bg_color(s_tab_btns[i],
                                      UI_COLOR(i == idx ? UI_COL_BLUE : UI_COL_SURFACE_HI), 0);
        }
        if (s_tab_views[i]) {
            if (i == idx) lv_obj_remove_flag(s_tab_views[i], LV_OBJ_FLAG_HIDDEN);
            else lv_obj_add_flag(s_tab_views[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
    switch (idx) {
    case 0: refresh_tab_display(); break;
    case 1: refresh_tab_scan_ai(); break;
    case 2: refresh_tab_apps(); break;
    case 3: refresh_tab_storage(); break;
    case 4: refresh_tab_about(); break;
    default: break;
    }
}

/* ---------------- Callbacks ---------------- */

static void on_tab_clicked(lv_event_t *e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    show_tab(idx);
}

static void on_sleep_clicked(lv_event_t *e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (!s_ctx || idx < 0 || idx >= 4) return;
    s_ctx->idle_timeout_sec = s_sleep_vals[idx];
    save_shell_prefs();
    refresh_tab_display();
    ui_manager_toast("已更新自动息屏时间", 1200);
}

static void on_anim_clicked(lv_event_t *e) {
    (void)e;
    bool next = !ui_anim_is_enabled();
    ui_anim_set_enabled(next);
    save_shell_prefs();
    refresh_tab_display();
}

static void on_overlay_clicked(lv_event_t *e) {
    (void)e;
    ui_perf_overlay_set_enabled(!ui_perf_overlay_is_enabled(), true);
    refresh_tab_display();
}

static void on_br_preset_clicked(lv_event_t *e) {
    int br = (int)(intptr_t)lv_event_get_user_data(e);
    (void)sys_hw_set_brightness(br);
    save_shell_prefs();
    ui_manager_toast("已调整屏幕亮度", 1000);
}

static void on_lock_clicked(lv_event_t *e) {
    (void)e;
    if (!s_ctx) return;
    s_ctx->lockscreen_enabled = !s_ctx->lockscreen_enabled;
    save_shell_prefs();
    refresh_tab_display();
    ui_manager_toast(s_ctx->lockscreen_enabled ? "唤醒锁屏已开启" : "唤醒锁屏已关闭", 1300);
}

static void on_powersave_clicked(lv_event_t *e) {
    (void)e;
    if (!s_ctx) return;
    s_ctx->idle_timeout_sec = 30;
    s_ctx->power_profile = 1;
    ui_anim_set_enabled(false);
    (void)sys_hw_set_brightness(64);
    save_shell_prefs();
    refresh_tab_display();
    ui_manager_refresh_now();
    ui_manager_toast("已启用省电模式 (30秒息屏 · 25%亮度 · 关动效)", 1800);
}

static void on_ocr_multi_clicked(lv_event_t *e) {
    (void)e;
    s_ocr_multi = !s_ocr_multi;
    (void)kv_set_val("/userdata/a7os/ocr.conf", "multi_line", s_ocr_multi ? "1" : "0");
    refresh_tab_scan_ai();
}

static void on_ocr_ten_clicked(lv_event_t *e) {
    (void)e;
    s_ocr_tenline = !s_ocr_tenline;
    (void)kv_set_val("/userdata/a7os/ocr.conf", "ten_line", s_ocr_tenline ? "1" : "0");
    refresh_tab_scan_ai();
}

static void on_ocr_math_clicked(lv_event_t *e) {
    (void)e;
    if (!s_ocr_math) {
        s_ocr_math = true;
        snprintf(s_ocr_fmt, sizeof(s_ocr_fmt), "plain");
    } else if (strcmp(s_ocr_fmt, "plain") == 0) {
        snprintf(s_ocr_fmt, sizeof(s_ocr_fmt), "latex");
    } else if (strcmp(s_ocr_fmt, "latex") == 0) {
        snprintf(s_ocr_fmt, sizeof(s_ocr_fmt), "markdown");
    } else {
        s_ocr_math = false;
        snprintf(s_ocr_fmt, sizeof(s_ocr_fmt), "plain");
    }
    (void)kv_set_val("/userdata/a7os/ocr.conf", "math_mode", s_ocr_math ? "1" : "0");
    (void)kv_set_val("/userdata/a7os/ocr.conf", "format", s_ocr_fmt);
    refresh_tab_scan_ai();
}

static void on_asr_cycle_clicked(lv_event_t *e) {
    (void)e;
    if (strcmp(s_asr_prov, "youdao_ws") == 0) {
        snprintf(s_asr_prov, sizeof(s_asr_prov), "openai_compat");
    } else if (strcmp(s_asr_prov, "openai_compat") == 0) {
        snprintf(s_asr_prov, sizeof(s_asr_prov), "local_only");
    } else {
        snprintf(s_asr_prov, sizeof(s_asr_prov), "youdao_ws");
    }
    (void)kv_set_val("/userdata/a7os/asr.conf", "provider", s_asr_prov);
    refresh_tab_scan_ai();
}

static void on_apps_refresh_clicked(lv_event_t *e) {
    (void)e;
    size_t n = ui_home_reload_apps();
    refresh_tab_apps();
    char msg[48];
    snprintf(msg, sizeof(msg), "已重新扫描，共 %u 个应用", (unsigned)n);
    ui_manager_toast(msg, 1400);
}

static void on_timesync_clicked(lv_event_t *e) {
    (void)e;
    if (run_bg_cmd("/usr/bin/a7-timesync.sh", "--once", NULL)) {
        ui_manager_toast("正在后台联网校时...", 1600);
    } else {
        ui_manager_toast("未找到校时脚本 /usr/bin/a7-timesync.sh", 1600);
    }
}

static void on_clean_tmp_clicked(lv_event_t *e) {
    (void)e;
    const char *files[] = {
        "/tmp/a7_scan.pgm", "/tmp/a7_ocr_cap.pgm", "/tmp/a7_ocr_last.png",
        "/tmp/a7_ocr_last.pgm", "/tmp/a7_capture.ppm", "/tmp/a7_app_capture.ppm",
        "/tmp/a7_demo_voice.wav", "/tmp/a7_notes_voice.wav",
        "/tmp/a7_study_voice.wav", "/tmp/a7_asr_rec.wav", NULL
    };
    int cnt = 0;
    for (int i = 0; files[i]; i++) {
        if (unlink(files[i]) == 0) cnt++;
    }
    refresh_tab_storage();
    char msg[64];
    snprintf(msg, sizeof(msg), "已清理 %d 个临时缓存文件", cnt);
    ui_manager_toast(msg, 1400);
}

static void do_clean_scans(void *ud) {
    (void)ud;
    DIR *dir = opendir("/userdisk/a7os/scans");
    int cnt = 0;
    if (dir) {
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            if (ent->d_name[0] == '.') continue;
            char p[320];
            snprintf(p, sizeof(p), "/userdisk/a7os/scans/%s", ent->d_name);
            if (unlink(p) == 0) cnt++;
        }
        closedir(dir);
    }
    refresh_tab_storage();
    char msg[64];
    snprintf(msg, sizeof(msg), "已清理 %d 个历史扫描文件", cnt);
    ui_manager_toast(msg, 1500);
}

static void on_clean_scans_clicked(lv_event_t *e) {
    (void)e;
    ui_manager_confirm("清理扫描历史", "确定删除 /userdisk/a7os/scans 下全部拼接图片与记录？",
                       "确认清理", true, do_clean_scans, NULL);
}

/* ---------------- UI Construction ---------------- */

static lv_obj_t *make_pill_btn(lv_obj_t *parent, const char *txt, uint32_t bg,
                               int32_t h, lv_event_cb_t cb, void *ud, lv_obj_t **out_lbl) {
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_height(b, h);
    lv_obj_set_flex_grow(b, 1);
    ui_style_button(b, bg, UI_COL_TEXT, 12);
    ui_anim_bind_press_feedback(b);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, UI_FONT_14, 0);
    lv_obj_center(l);
    if (out_lbl) *out_lbl = l;
    return b;
}

lv_obj_t *ui_settings_create(lv_obj_t *parent, a7_ui_ctx_t *ctx) {
    s_ctx = ctx;
    s_active_tab = 0;

    lv_obj_t *page = lv_obj_create(parent);
    ui_style_clear_container(page);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_set_size(page, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_hor(page, 8, 0);
    lv_obj_set_style_pad_ver(page, 6, 0);
    lv_obj_set_style_pad_column(page, 8, 0);
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    /* Left Category Rail (114x132) */
    lv_obj_t *rail = lv_obj_create(page);
    ui_style_card(rail, 16);
    lv_obj_remove_flag(rail, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(rail, 114, 132);
    lv_obj_set_style_pad_all(rail, 5, 0);
    lv_obj_set_style_pad_row(rail, 4, 0);
    lv_obj_set_flex_flow(rail, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(rail, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    const char *tab_names[SETTINGS_TAB_COUNT] = {
        "显示省电", "扫描与AI", "应用管理", "时间存储", "关于本机"
    };
    for (int i = 0; i < SETTINGS_TAB_COUNT; i++) {
        lv_obj_t *tb = lv_button_create(rail);
        lv_obj_set_size(tb, 104, 21);
        ui_style_button(tb, i == 0 ? UI_COL_BLUE : UI_COL_SURFACE_HI, UI_COL_TEXT, 10);
        ui_anim_bind_press_feedback(tb);
        lv_obj_add_event_cb(tb, on_tab_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *tl = lv_label_create(tb);
        lv_label_set_text(tl, tab_names[i]);
        lv_obj_set_style_text_font(tl, UI_FONT_14, 0);
        lv_obj_center(tl);
        s_tab_btns[i] = tb;
    }

    /* Right Detail Card (502x132) */
    lv_obj_t *panel = lv_obj_create(page);
    ui_style_card(panel, 16);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(panel, 502, 132);
    lv_obj_set_style_pad_all(panel, 0, 0);

    /* ===== Tab 0: Display & Power ===== */
    lv_obj_t *v0 = lv_obj_create(panel);
    s_tab_views[0] = v0;
    ui_style_clear_container(v0);
    lv_obj_set_size(v0, 502, 132);
    lv_obj_set_style_pad_hor(v0, 12, 0);
    lv_obj_set_style_pad_ver(v0, 8, 0);
    lv_obj_set_flex_flow(v0, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(v0, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    lv_obj_t *r0a = lv_obj_create(v0);
    ui_style_clear_container(r0a);
    lv_obj_set_size(r0a, 478, 32);
    lv_obj_set_flex_flow(r0a, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r0a, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r0a, 6, 0);
    lv_obj_t *sl_lbl = lv_label_create(r0a);
    lv_label_set_text(sl_lbl, "自动息屏:");
    lv_obj_set_style_text_font(sl_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(sl_lbl, UI_COLOR(UI_COL_MUTED), 0);
    const char *sl_txt[4] = { "30秒", "60秒", "3分钟", "永不" };
    for (int i = 0; i < 4; i++) {
        s_sleep_btns[i] = make_pill_btn(r0a, sl_txt[i], UI_COL_SURFACE_HI, 28,
                                        on_sleep_clicked, (void *)(intptr_t)i, NULL);
    }

    lv_obj_t *r0b = lv_obj_create(v0);
    ui_style_clear_container(r0b);
    lv_obj_set_size(r0b, 478, 34);
    lv_obj_set_flex_flow(r0b, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(r0b, 8, 0);
    s_anim_btn = make_pill_btn(r0b, "动效: 开", UI_COL_GREEN, 32, on_anim_clicked, NULL, &s_anim_lbl);
    s_ov_btn = make_pill_btn(r0b, "悬浮监控: 关", UI_COL_SURFACE_HI, 32, on_overlay_clicked, NULL, &s_ov_lbl);
    s_lock_btn = make_pill_btn(r0b, "锁屏: 关", UI_COL_SURFACE_HI, 32, on_lock_clicked, NULL, &s_lock_lbl);

    lv_obj_t *r0c = lv_obj_create(v0);
    ui_style_clear_container(r0c);
    lv_obj_set_size(r0c, 478, 32);
    lv_obj_set_flex_flow(r0c, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r0c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r0c, 6, 0);
    lv_obj_t *br_lbl = lv_label_create(r0c);
    lv_label_set_text(br_lbl, "快捷亮度:");
    lv_obj_set_style_text_font(br_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(br_lbl, UI_COLOR(UI_COL_MUTED), 0);
    (void)make_pill_btn(r0c, "夜间 25%", UI_COL_SURFACE_HI, 28, on_br_preset_clicked, (void *)(intptr_t)64, NULL);
    (void)make_pill_btn(r0c, "舒适 55%", UI_COL_SURFACE_HI, 28, on_br_preset_clicked, (void *)(intptr_t)140, NULL);
    (void)make_pill_btn(r0c, "明亮 90%", UI_COL_SURFACE_HI, 28, on_br_preset_clicked, (void *)(intptr_t)230, NULL);
    (void)make_pill_btn(r0c, "一键省电", UI_COL_ORANGE,     28, on_powersave_clicked, NULL, NULL);

    /* ===== Tab 1: Scan & AI ===== */
    lv_obj_t *v1 = lv_obj_create(panel);
    s_tab_views[1] = v1;
    ui_style_clear_container(v1);
    lv_obj_set_size(v1, 502, 132);
    lv_obj_set_style_pad_hor(v1, 12, 0);
    lv_obj_set_style_pad_ver(v1, 8, 0);
    lv_obj_set_flex_flow(v1, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(v1, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    lv_obj_t *r1a = lv_obj_create(v1);
    ui_style_clear_container(r1a);
    lv_obj_set_size(r1a, 478, 32);
    lv_obj_set_flex_flow(r1a, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(r1a, 6, 0);
    s_btn_multi = make_pill_btn(r1a, "多行: 开", UI_COL_BLUE, 30, on_ocr_multi_clicked, NULL, &s_lbl_multi);
    s_btn_ten = make_pill_btn(r1a, "十行: 开", UI_COL_GREEN, 30, on_ocr_ten_clicked, NULL, &s_lbl_ten);
    s_btn_math = make_pill_btn(r1a, "数学: 关", UI_COL_SURFACE_HI, 30, on_ocr_math_clicked, NULL, &s_lbl_math);
    s_btn_asr = make_pill_btn(r1a, "语音: 有道云", UI_COL_SURFACE_HI, 30, on_asr_cycle_clicked, NULL, &s_lbl_asr);

    lv_obj_t *ai_box = lv_obj_create(v1);
    ui_style_clear_container(ai_box);
    lv_obj_set_size(ai_box, 478, 48);
    lv_obj_set_style_bg_color(ai_box, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(ai_box, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(ai_box, 10, 0);
    lv_obj_set_style_pad_hor(ai_box, 8, 0);
    lv_obj_set_style_pad_ver(ai_box, 5, 0);
    s_ai_info_lbl = lv_label_create(ai_box);
    lv_obj_set_width(s_ai_info_lbl, 462);
    lv_label_set_long_mode(s_ai_info_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_ai_info_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_ai_info_lbl, UI_COLOR(UI_COL_TEXT), 0);

    lv_obj_t *r1b = lv_obj_create(v1);
    ui_style_clear_container(r1b);
    lv_obj_set_size(r1b, 478, 28);
    lv_obj_set_flex_flow(r1b, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(r1b, 6, 0);
    (void)make_pill_btn(r1b, "改接口 URL", UI_COL_BLUE,   26, on_edit_ai_field_clicked, (void *)(intptr_t)0, NULL);
    (void)make_pill_btn(r1b, "改模型名",   UI_COL_INDIGO, 26, on_edit_ai_field_clicked, (void *)(intptr_t)1, NULL);
    (void)make_pill_btn(r1b, "改 API 密钥", UI_COL_ORANGE, 26, on_edit_ai_field_clicked, (void *)(intptr_t)2, NULL);

    /* ===== Tab 2: App Manager ===== */
    lv_obj_t *v2 = lv_obj_create(panel);
    s_tab_views[2] = v2;
    ui_style_clear_container(v2);
    lv_obj_set_size(v2, 502, 132);
    lv_obj_set_style_pad_hor(v2, 12, 0);
    lv_obj_set_style_pad_ver(v2, 6, 0);
    lv_obj_set_flex_flow(v2, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(v2, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    lv_obj_t *r2hdr = lv_obj_create(v2);
    ui_style_clear_container(r2hdr);
    lv_obj_set_size(r2hdr, 478, 24);
    lv_obj_set_flex_flow(r2hdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r2hdr, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    s_apps_hdr_lbl = lv_label_create(r2hdr);
    lv_label_set_text(s_apps_hdr_lbl, "已安装应用");
    lv_obj_set_style_text_font(s_apps_hdr_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_apps_hdr_lbl, UI_COLOR(UI_COL_BLUE), 0);

    lv_obj_t *rbtn = lv_button_create(r2hdr);
    lv_obj_set_size(rbtn, 76, 22);
    ui_style_button(rbtn, UI_COL_BLUE, UI_COL_TEXT, 10);
    ui_anim_bind_press_feedback(rbtn);
    lv_obj_add_event_cb(rbtn, on_apps_refresh_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *rlbl = lv_label_create(rbtn);
    lv_label_set_text(rlbl, "刷新列表");
    lv_obj_set_style_text_font(rlbl, UI_FONT_14, 0);
    lv_obj_center(rlbl);

    s_apps_list = lv_obj_create(v2);
    ui_style_clear_container(s_apps_list);
    lv_obj_set_size(s_apps_list, 478, 92);
    lv_obj_add_flag(s_apps_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s_apps_list, LV_DIR_VER);
    lv_obj_set_flex_flow(s_apps_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_apps_list, 4, 0);

    /* ===== Tab 3: Time & Storage ===== */
    lv_obj_t *v3 = lv_obj_create(panel);
    s_tab_views[3] = v3;
    ui_style_clear_container(v3);
    lv_obj_set_size(v3, 502, 132);
    lv_obj_set_style_pad_hor(v3, 12, 0);
    lv_obj_set_style_pad_ver(v3, 8, 0);
    lv_obj_set_flex_flow(v3, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(v3, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    lv_obj_t *r3t = lv_obj_create(v3);
    ui_style_clear_container(r3t);
    lv_obj_set_size(r3t, 478, 26);
    lv_obj_set_flex_flow(r3t, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r3t, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    s_time_lbl = lv_label_create(r3t);
    lv_label_set_text(s_time_lbl, "系统时间: --");
    lv_obj_set_style_text_font(s_time_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_time_lbl, UI_COLOR(UI_COL_TEXT), 0);

    lv_obj_t *tbtn = lv_button_create(r3t);
    lv_obj_set_size(tbtn, 108, 24);
    ui_style_button(tbtn, UI_COL_GREEN, UI_COL_TEXT, 10);
    ui_anim_bind_press_feedback(tbtn);
    lv_obj_add_event_cb(tbtn, on_timesync_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *tlbl = lv_label_create(tbtn);
    lv_label_set_text(tlbl, "立即联网校时");
    lv_obj_set_style_text_font(tlbl, UI_FONT_14, 0);
    lv_obj_center(tlbl);

    s_ud_lbl = lv_label_create(v3);
    lv_obj_set_style_text_font(s_ud_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_ud_lbl, UI_COLOR(UI_COL_MUTED), 0);
    s_ud_bar = lv_bar_create(v3);
    lv_obj_set_size(s_ud_bar, 478, 7);
    lv_bar_set_range(s_ud_bar, 0, 100);
    ui_style_bar(s_ud_bar, UI_COL_BLUE, 4);

    s_dk_lbl = lv_label_create(v3);
    lv_obj_set_style_text_font(s_dk_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_dk_lbl, UI_COLOR(UI_COL_MUTED), 0);
    s_dk_bar = lv_bar_create(v3);
    lv_obj_set_size(s_dk_bar, 478, 7);
    lv_bar_set_range(s_dk_bar, 0, 100);
    ui_style_bar(s_dk_bar, UI_COL_GREEN, 4);

    lv_obj_t *r3b = lv_obj_create(v3);
    ui_style_clear_container(r3b);
    lv_obj_set_size(r3b, 478, 28);
    lv_obj_set_flex_flow(r3b, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(r3b, 8, 0);
    (void)make_pill_btn(r3b, "清理临时缓存", UI_COL_SURFACE_HI, 26, on_clean_tmp_clicked, NULL, NULL);
    (void)make_pill_btn(r3b, "清理扫描历史", UI_COL_RED, 26, on_clean_scans_clicked, NULL, NULL);

    /* ===== Tab 4: About Device ===== */
    lv_obj_t *v4 = lv_obj_create(panel);
    s_tab_views[4] = v4;
    ui_style_clear_container(v4);
    lv_obj_set_size(v4, 502, 132);
    lv_obj_set_style_pad_all(v4, 12, 0);
    s_about_lbl = lv_label_create(v4);
    lv_obj_set_width(s_about_lbl, 478);
    lv_label_set_long_mode(s_about_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_about_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(s_about_lbl, UI_COLOR(UI_COL_TEXT), 0);

    show_tab(0);
    return page;
}

void ui_settings_on_show(void) {
    show_tab(s_active_tab);
}

void ui_settings_update(const a7_hw_state_t *hw, const a7_wifi_snapshot_t *wifi) {
    (void)hw;
    (void)wifi;
    if (s_active_tab == 3) {
        refresh_tab_storage();
    }
}
