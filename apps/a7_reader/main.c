/*
 * A7-PenOS Native App: 离线阅读 (a7-reader)
 *
 * MIUIX 640x172 (UI_CONTENT_H=144) LVGL 9.2.2 E-Book & Text Reader:
 *  - Library View:
 *      * 1-level scan of /userdisk/books, /userdisk/a7os/docs, /userdisk (cap 64)
 *        for .txt and .md files; built-in bilingual welcome guide if none exist.
 *      * Displays filename, size in KB, and saved reading progress %.
 *  - Reader View:
 *      * UTF-8 safe paginated reader (streaming byte-offset index, tiny RAM).
 *      * Tap left third = previous page, right third = next page,
 *        center third = toggle bottom HUD bar (书架, 字号 14/18, 深色/护眼/浅色,
 *        查词, P.X/Y).
 *      * Atomic reading progress persistence in /userdata/a7os/reader_pos.conf.
 *  - Instant Dictionary Drawer (查词):
 *      * Triggered via a7_ime_open() or physical pen-tip scan (lazy scanner+OCR).
 *      * Offline lookup via a7_dict_lookup() with 1-tap 存生词 (a7_notes_save, tag="生词").
 *      * Exits via fflush(NULL); _exit(rc); when a7_ocr was initialized.
 *  - Zero <ctype.h> usage (inline ASCII helpers only for uClibc-ng compatibility).
 */
#include "a7os/app.h"
#include "a7os/dict.h"
#include "a7os/ime.h"
#include "a7os/notes.h"
#include "a7os/ocr.h"
#include "a7os/scan_session.h"
#include "a7os/scanner.h"
#include "ui/ui_anim.h"
#include "ui/ui_theme.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define READER_MAX_BOOKS       64u
#define READER_MAX_POS_ENTRIES 128u
#define READER_MAX_PAGES       32768u
#define READER_PAGE_BUF_SZ     2048u
#define READER_SCAN_MAX_FRM    360u
#define READER_POS_DIR         "/userdata/a7os"
#define READER_POS_PATH        "/userdata/a7os/reader_pos.conf"
#define READER_BUILTIN_NAME    "欢迎使用_离线阅读.md"

typedef enum {
    THEME_DARK  = 0, /* 深色 */
    THEME_SEPIA = 1, /* 护眼 */
    THEME_LIGHT = 2, /* 浅色 */
} reader_theme_t;

typedef struct {
    char   name[128];
    char   path[320];
    char   folder_tag[16];
    size_t size;
    bool   is_builtin;
} book_item_t;

typedef struct {
    char   name[128];
    size_t offset;
} pos_entry_t;

typedef struct {
    a7_app_t      *app;

    /* Books & persisted positions */
    book_item_t    books[READER_MAX_BOOKS];
    size_t         book_count;
    pos_entry_t    pos_list[READER_MAX_POS_ENTRIES];
    size_t         pos_count;

    /* Current reading state */
    bool           in_reader;
    int            cur_book_idx;
    bool           hud_visible;
    int            font_size;      /* 14 or 18 */
    reader_theme_t theme;
    size_t         file_size;
    size_t        *page_offsets;
    size_t         page_count;
    size_t         page_cap;
    size_t         cur_page;
    char           page_text[READER_PAGE_BUF_SZ];

    /* Topbar center widgets */
    lv_obj_t      *tb_lib_box;
    lv_obj_t      *tb_lib_info;
    lv_obj_t      *tb_read_box;
    lv_obj_t      *tb_read_title;

    /* Library view widgets */
    lv_obj_t      *page_lib;
    lv_obj_t      *lib_list;

    /* Reader view widgets */
    lv_obj_t      *page_read;
    lv_obj_t      *read_tap_area;
    lv_obj_t      *read_text_lbl;
    lv_obj_t      *hud_bar;
    lv_obj_t      *hud_btn_font;
    lv_obj_t      *hud_lbl_font;
    lv_obj_t      *hud_btn_theme;
    lv_obj_t      *hud_lbl_theme;
    lv_obj_t      *hud_lbl_prog;

    /* Instant Dictionary Drawer */
    lv_obj_t      *dict_backdrop;
    lv_obj_t      *dict_card;
    lv_obj_t      *dict_word_lbl;
    lv_obj_t      *dict_phon_lbl;
    lv_obj_t      *dict_pos_pill;
    lv_obj_t      *dict_pos_lbl;
    lv_obj_t      *dict_body_lbl;
    lv_obj_t      *dict_save_btn;
    bool           dict_has_entry;
    a7_dict_entry_t dict_entry;
    char           dict_query[96];
    char           dict_stem[64];

    /* Active IME modal */
    lv_obj_t      *ime_modal;

    /* Lazy scanner + OCR state */
    pthread_mutex_t    scan_mu;
    pthread_t          cap_thread;
    bool               cap_thread_active;
    volatile bool      cap_run;
    a7_scanner_t      *scanner;
    a7_ocr_t          *ocr;
    a7_ocr_config_t    ocr_cfg;
    a7_scan_session_t *scan_sess;
    a7_scan_options_t  scan_opt;
    bool               ocr_inited;
    bool               scan_recording;
    uint32_t           scan_frames;
    uint32_t           last_w;
    uint32_t           last_h;

    /* Worker sync */
    pthread_mutex_t    mu;
    bool               ocr_busy;
    bool               scan_done;
    char               scan_text[512];
    char               scan_err[160];
    bool               scan_ok;
} reader_ctx_t;

static reader_ctx_t g_reader;

static const char k_builtin_guide[] =
    "# 欢迎使用 A7-PenOS 离线阅读\n"
    "\n"
    "当前书架尚未发现本地电子书，已为您加载内置双语阅读指南。\n"
    "将 .txt 或 .md 电子书拷贝至以下任意目录后，点击顶部「刷新」即可阅读：\n"
    "  1. /userdisk/books/\n"
    "  2. /userdisk/a7os/docs/\n"
    "  3. /userdisk/\n"
    "\n"
    "【触控与翻页说明】\n"
    "• 轻点屏幕左侧 1/3：上一页\n"
    "• 轻点屏幕右侧 1/3：下一页\n"
    "• 轻点屏幕中央 1/3：呼出或隐藏底部控制栏\n"
    "• 底部控制栏支持切换「字号 14/18」、三种护眼主题（深色 / 护眼 / 浅色）以及「查词」\n"
    "• 阅读进度自动按文件名保存至 /userdata/a7os/reader_pos.conf，下次打开无缝续读。\n"
    "\n"
    "【即时离线查词与生词本】\n"
    "• 点击「查词」可通过软键盘输入英文单词离线查义；\n"
    "• 阅读纸质书或屏幕单词时，直接压笔扫描（笔头微动）即可自动识别并弹出离线词典卡片；\n"
    "• 词典卡片支持一键「存生词」，自动存入错题与笔记的「生词」分类，方便翻卡复习。\n"
    "\n"
    "--- English Reading Sample ---\n"
    "\n"
    "Reading is a quiet journey across time and imagination. Every page opens a new horizon "
    "where curiosity meets wisdom. Even a single sentence can inspire courage, deepen "
    "knowledge, and illuminate the universe within our minds.\n"
    "\n"
    "Try tapping the center of the screen, opening the dictionary tool, and looking up words "
    "such as journey, curiosity, wisdom, knowledge, or horizon. You can save any unfamiliar "
    "vocabulary with one tap to review later.\n";

/* ---------------- Pure ASCII & UTF-8 Helpers (Zero <ctype.h>) ---------------- */

static bool r_is_ascii_upper(char c) {
    return c >= 'A' && c <= 'Z';
}

static bool r_is_ascii_lower(char c) {
    return c >= 'a' && c <= 'z';
}

static bool r_is_ascii_alpha(char c) {
    return r_is_ascii_upper(c) || r_is_ascii_lower(c);
}

static bool r_is_ascii_digit(char c) {
    return c >= '0' && c <= '9';
}

static void r_copy_str(char *dst, size_t dst_sz, const char *src) {
    if (!dst || dst_sz == 0u) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= dst_sz) n = dst_sz - 1u;
    if (n > 0u) memcpy(dst, src, n);
    dst[n] = '\0';
}

static char r_ascii_tolower(char c) {
    return r_is_ascii_upper(c) ? (char)(c + ('a' - 'A')) : c;
}

static int r_strcasecmp_ascii(const char *a, const char *b) {
    while (*a && *b) {
        int da = (unsigned char)r_ascii_tolower(*a);
        int db = (unsigned char)r_ascii_tolower(*b);
        if (da != db) return da - db;
        a++;
        b++;
    }
    return (unsigned char)r_ascii_tolower(*a) - (unsigned char)r_ascii_tolower(*b);
}

static bool r_has_book_ext(const char *name) {
    if (!name) return false;
    size_t n = strlen(name);
    if (n > 4u) {
        const char *e4 = name + n - 4u;
        if (e4[0] == '.' &&
            r_ascii_tolower(e4[1]) == 't' &&
            r_ascii_tolower(e4[2]) == 'x' &&
            r_ascii_tolower(e4[3]) == 't') {
            return true;
        }
    }
    if (n > 3u) {
        const char *e3 = name + n - 3u;
        if (e3[0] == '.' &&
            r_ascii_tolower(e3[1]) == 'm' &&
            r_ascii_tolower(e3[2]) == 'd') {
            return true;
        }
    }
    return false;
}

static size_t r_utf8_char_len(uint8_t lead) {
    if ((lead & 0x80u) == 0u) return 1u;
    if ((lead & 0xE0u) == 0xC0u) return 2u;
    if ((lead & 0xF0u) == 0xE0u) return 3u;
    if ((lead & 0xF8u) == 0xF0u) return 4u;
    return 1u;
}

static void r_mkdir_p(const char *path) {
    char tmp[160];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p != '\0'; p++) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(tmp, 0755);
            *p = '/';
        }
    }
    (void)mkdir(tmp, 0755);
}

static bool r_parse_u64(const char *s, size_t *out) {
    if (!s || !r_is_ascii_digit(*s)) return false;
    size_t v = 0;
    while (r_is_ascii_digit(*s)) {
        size_t d = (size_t)(*s - '0');
        if (v > (SIZE_MAX - d) / 10u) return false;
        v = v * 10u + d;
        s++;
    }
    *out = v;
    return true;
}

/* Extract the first plausible English word token from OCR text */
static bool r_extract_lookup_word(const char *raw, char *out, size_t out_sz) {
    if (!raw || !out || out_sz < 2u) return false;
    out[0] = '\0';

    /* First check if the entire text is already a single English word */
    if (a7_dict_is_single_english_word(raw, out, out_sz)) {
        return true;
    }

    /* Otherwise scan for the first ASCII alphabetic word (allow internal '-' or '\'') */
    const char *p = raw;
    while (*p != '\0') {
        while (*p != '\0' && !r_is_ascii_alpha(*p)) p++;
        if (*p == '\0') break;
        size_t n = 0;
        while (*p != '\0' &&
               (r_is_ascii_alpha(*p) || *p == '-' || *p == '\'')) {
            if (n + 1u < out_sz) {
                out[n++] = *p;
            }
            p++;
        }
        while (n > 0u && (out[n - 1u] == '-' || out[n - 1u] == '\'')) {
            n--;
        }
        out[n] = '\0';
        if (n >= 2u) {
            return true;
        }
    }
    return false;
}

/* ---------------- Position Persistence (/userdata/a7os/reader_pos.conf) ---------------- */

static void pos_load_all(reader_ctx_t *r) {
    r->pos_count = 0;
    FILE *fp = fopen(READER_POS_PATH, "rb");
    if (!fp) return;

    char line[256];
    while (fgets(line, (int)sizeof(line), fp)) {
        size_t len = strlen(line);
        while (len > 0u && (line[len - 1u] == '\n' || line[len - 1u] == '\r')) {
            line[--len] = '\0';
        }
        if (len == 0u || line[0] == '#') continue;

        char *eq = strrchr(line, '=');
        if (!eq || eq == line) continue;
        *eq = '\0';
        const char *key = line;
        const char *val = eq + 1;

        size_t num = 0;
        if (!r_parse_u64(val, &num)) continue;

        if (strcmp(key, "@font_size") == 0) {
            r->font_size = (num == 18u) ? 18 : 14;
            continue;
        }
        if (strcmp(key, "@theme") == 0) {
            if (num <= (size_t)THEME_LIGHT) {
                r->theme = (reader_theme_t)num;
            }
            continue;
        }

        if (r->pos_count < READER_MAX_POS_ENTRIES) {
            snprintf(r->pos_list[r->pos_count].name,
                     sizeof(r->pos_list[r->pos_count].name), "%s", key);
            r->pos_list[r->pos_count].offset = num;
            r->pos_count++;
        }
    }
    fclose(fp);
}

static size_t pos_get(const reader_ctx_t *r, const char *filename) {
    if (!filename) return 0u;
    for (size_t i = 0; i < r->pos_count; i++) {
        if (strcmp(r->pos_list[i].name, filename) == 0) {
            return r->pos_list[i].offset;
        }
    }
    return 0u;
}

static void pos_set(reader_ctx_t *r, const char *filename, size_t offset) {
    if (!filename || filename[0] == '\0') return;
    for (size_t i = 0; i < r->pos_count; i++) {
        if (strcmp(r->pos_list[i].name, filename) == 0) {
            r->pos_list[i].offset = offset;
            return;
        }
    }
    if (r->pos_count < READER_MAX_POS_ENTRIES) {
        snprintf(r->pos_list[r->pos_count].name,
                 sizeof(r->pos_list[r->pos_count].name), "%s", filename);
        r->pos_list[r->pos_count].offset = offset;
        r->pos_count++;
    } else if (READER_MAX_POS_ENTRIES > 0u) {
        /* Overwrite oldest entry when full */
        memmove(&r->pos_list[0], &r->pos_list[1],
                (READER_MAX_POS_ENTRIES - 1u) * sizeof(r->pos_list[0]));
        snprintf(r->pos_list[READER_MAX_POS_ENTRIES - 1u].name,
                 sizeof(r->pos_list[READER_MAX_POS_ENTRIES - 1u].name), "%s", filename);
        r->pos_list[READER_MAX_POS_ENTRIES - 1u].offset = offset;
    }
}

static bool pos_save_all(const reader_ctx_t *r) {
    r_mkdir_p(READER_POS_DIR);
    char tmp_path[192];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", READER_POS_PATH);

    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;

    FILE *fp = fdopen(fd, "wb");
    if (!fp) {
        close(fd);
        (void)unlink(tmp_path);
        return false;
    }

    fprintf(fp, "# A7-PenOS Reader Positions\n");
    fprintf(fp, "@font_size=%d\n", r->font_size);
    fprintf(fp, "@theme=%d\n", (int)r->theme);
    for (size_t i = 0; i < r->pos_count; i++) {
        fprintf(fp, "%s=%zu\n", r->pos_list[i].name, r->pos_list[i].offset);
    }

    bool ok = (fflush(fp) == 0);
    if (ok) {
        (void)fsync(fileno(fp));
    }
    if (fclose(fp) != 0) ok = false;
    if (!ok) {
        (void)unlink(tmp_path);
        return false;
    }
    if (rename(tmp_path, READER_POS_PATH) != 0) {
        (void)unlink(tmp_path);
        return false;
    }
    return true;
}

/* ---------------- Source Reading & UTF-8 Safe Pagination ---------------- */

static const book_item_t *current_book(const reader_ctx_t *r) {
    if (r->cur_book_idx < 0 || (size_t)r->cur_book_idx >= r->book_count) {
        return NULL;
    }
    return &r->books[r->cur_book_idx];
}

static size_t source_read_at(const book_item_t *book, size_t offset,
                             char *dst, size_t max_bytes) {
    if (!book || !dst || max_bytes == 0u) return 0u;
    if (book->is_builtin) {
        size_t total = sizeof(k_builtin_guide) - 1u;
        if (offset >= total) return 0u;
        size_t avail = total - offset;
        size_t n = (avail < max_bytes) ? avail : max_bytes;
        memcpy(dst, k_builtin_guide + offset, n);
        return n;
    }

    if (offset > (size_t)LONG_MAX) return 0u;
    FILE *fp = fopen(book->path, "rb");
    if (!fp) return 0u;
    if (fseek(fp, (long)offset, SEEK_SET) != 0) {
        fclose(fp);
        return 0u;
    }
    size_t n = fread(dst, 1u, max_bytes, fp);
    fclose(fp);
    return n;
}

/* Measure how many bytes fit on one 612x128 viewport page for font_size (14 or 18) */
static size_t measure_page_span(const char *buf, size_t avail, int font_size) {
    /*
     * Viewport text area: ~612px wide x ~126px high.
     * In half-width "units" (ASCII=1, CJK/wide=2):
     *  - 14px font (line_h ~20px): 6 lines x 76 units/line
     *  - 18px font (line_h ~25px): 4 lines x 58 units/line
     */
    const int max_lines = (font_size >= 18) ? 4 : 6;
    const int max_cols  = (font_size >= 18) ? 58 : 76;

    int line = 0;
    int col = 0;
    size_t i = 0;
    size_t last_word_break = 0;

    while (i < avail) {
        uint8_t b = (uint8_t)buf[i];
        if (b == '\r') {
            i++;
            continue;
        }
        if (b == '\n') {
            i++;
            line++;
            col = 0;
            last_word_break = i;
            if (line >= max_lines) break;
            continue;
        }

        size_t clen = r_utf8_char_len(b);
        if (i + clen > avail) {
            /* Do not split a multi-byte UTF-8 character at buffer end */
            break;
        }

        int w = (clen > 1u) ? 2 : 1;
        if (b == '\t') w = 4;

        if (col + w > max_cols) {
            line++;
            col = 0;
            if (line >= max_lines) {
                /* If we are mid-English-word on the final line, prefer breaking at prior space */
                if (clen == 1u && r_is_ascii_alpha((char)b) &&
                    last_word_break > 0u && (i - last_word_break) <= 18u) {
                    return last_word_break;
                }
                break;
            }
        }

        col += w;
        i += clen;
        if (b == ' ' || clen > 1u) {
            last_word_break = i;
        }
    }

    /* Guarantee forward progress of at least 1 complete UTF-8 character */
    if (i == 0u && avail > 0u) {
        size_t clen = r_utf8_char_len((uint8_t)buf[0]);
        i = (clen <= avail) ? clen : avail;
    }
    return i;
}

static bool push_page_offset(reader_ctx_t *r, size_t off) {
    if (r->page_count >= READER_MAX_PAGES) return false;
    if (r->page_count >= r->page_cap) {
        size_t new_cap = r->page_cap ? (r->page_cap * 2u) : 128u;
        if (new_cap > READER_MAX_PAGES) new_cap = READER_MAX_PAGES;
        size_t *np = (size_t *)realloc(r->page_offsets, new_cap * sizeof(size_t));
        if (!np) return false;
        r->page_offsets = np;
        r->page_cap = new_cap;
    }
    r->page_offsets[r->page_count++] = off;
    return true;
}

static void build_page_index(reader_ctx_t *r, const book_item_t *book, size_t target_off) {
    r->page_count = 0;
    r->cur_page = 0;
    if (!book) return;

    r->file_size = book->is_builtin ? (sizeof(k_builtin_guide) - 1u) : book->size;
    if (r->file_size == 0u) {
        (void)push_page_offset(r, 0u);
        return;
    }

    const size_t chunk_sz = 4096u;
    char *chunk = (char *)malloc(chunk_sz);
    if (!chunk) {
        (void)push_page_offset(r, 0u);
        return;
    }
    size_t file_off = 0u;

    /* Skip UTF-8 BOM if present at byte 0 */
    size_t head_n = source_read_at(book, 0u, chunk, 3u);
    if (head_n == 3u &&
        (uint8_t)chunk[0] == 0xEFu &&
        (uint8_t)chunk[1] == 0xBBu &&
        (uint8_t)chunk[2] == 0xBFu) {
        file_off = 3u;
    }

    if (book->is_builtin) {
        const char *base = k_builtin_guide;
        size_t total = r->file_size;
        while (file_off < total && r->page_count < READER_MAX_PAGES) {
            if (!push_page_offset(r, file_off)) break;
            size_t avail = total - file_off;
            if (avail > chunk_sz) avail = chunk_sz;
            size_t span = measure_page_span(base + file_off, avail, r->font_size);
            if (span == 0u) break;
            file_off += span;
        }
    } else {
        FILE *fp = fopen(book->path, "rb");
        if (!fp) {
            free(chunk);
            (void)push_page_offset(r, 0u);
            return;
        }
        if (file_off > 0u) {
            (void)fseek(fp, (long)file_off, SEEK_SET);
        }

        size_t buf_len = 0u;
        bool eof = false;
        while (r->page_count < READER_MAX_PAGES) {
            if (!eof && buf_len < 1536u) {
                size_t want = chunk_sz - buf_len;
                size_t got = fread(chunk + buf_len, 1u, want, fp);
                buf_len += got;
                if (got < want) eof = true;
            }
            if (buf_len == 0u) break;

            if (!push_page_offset(r, file_off)) break;
            size_t span = measure_page_span(chunk, buf_len, r->font_size);
            if (span == 0u || span > buf_len) break;

            file_off += span;
            buf_len -= span;
            if (buf_len > 0u) {
                memmove(chunk, chunk + span, buf_len);
            }
        }
        fclose(fp);
    }
    free(chunk);

    if (r->page_count == 0u) {
        (void)push_page_offset(r, 0u);
    }

    /* Locate page containing target_off */
    r->cur_page = 0u;
    for (size_t i = 0; i < r->page_count; i++) {
        if (r->page_offsets[i] <= target_off) {
            r->cur_page = i;
        } else {
            break;
        }
    }
}

/* ---------------- Library Scanning ---------------- */

static bool book_path_exists(const reader_ctx_t *r, const char *path) {
    for (size_t i = 0; i < r->book_count; i++) {
        if (strcmp(r->books[i].path, path) == 0) return true;
    }
    return false;
}

static void scan_books_dir(reader_ctx_t *r, const char *dir_path, const char *tag) {
    DIR *d = opendir(dir_path);
    if (!d) return;

    struct dirent *ent;
    while (r->book_count < READER_MAX_BOOKS && (ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        if (!r_has_book_ext(ent->d_name)) continue;

        char full[320];
        snprintf(full, sizeof(full), "%s/%s", dir_path, ent->d_name);
        if (book_path_exists(r, full)) continue;

        struct stat st;
        if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;

        book_item_t *b = &r->books[r->book_count++];
        memset(b, 0, sizeof(*b));
        snprintf(b->name, sizeof(b->name), "%s", ent->d_name);
        snprintf(b->path, sizeof(b->path), "%s", full);
        snprintf(b->folder_tag, sizeof(b->folder_tag), "%s", tag);
        b->size = (st.st_size > 0) ? (size_t)st.st_size : 0u;
        b->is_builtin = false;
    }
    closedir(d);
}

static int cmp_book_items(const void *a, const void *b) {
    const book_item_t *ba = (const book_item_t *)a;
    const book_item_t *bb = (const book_item_t *)b;
    return r_strcasecmp_ascii(ba->name, bb->name);
}

static void scan_library(reader_ctx_t *r) {
    r->book_count = 0u;
    scan_books_dir(r, "/userdisk/books", "books");
    scan_books_dir(r, "/userdisk/a7os/docs", "docs");
    scan_books_dir(r, "/userdisk", "磁盘");

    if (r->book_count > 1u) {
        qsort(r->books, r->book_count, sizeof(r->books[0]), cmp_book_items);
    }

    /* Always provide built-in welcome guide if no books exist yet */
    if (r->book_count == 0u) {
        book_item_t *b = &r->books[r->book_count++];
        memset(b, 0, sizeof(*b));
        snprintf(b->name, sizeof(b->name), "%s", READER_BUILTIN_NAME);
        snprintf(b->path, sizeof(b->path), "builtin://welcome");
        snprintf(b->folder_tag, sizeof(b->folder_tag), "内置");
        b->size = sizeof(k_builtin_guide) - 1u;
        b->is_builtin = true;
    }
}

/* ---------------- UI Refresh Helpers ---------------- */

static void update_status_badge(reader_ctx_t *r) {
    pthread_mutex_lock(&r->mu);
    bool ocr_b = r->ocr_busy;
    pthread_mutex_unlock(&r->mu);

    if (ocr_b) {
        a7_app_set_status(r->app, "识别中", UI_COL_BLUE);
    } else if (r->scan_recording) {
        a7_app_set_status(r->app, "扫词中", UI_COL_GREEN);
    } else if (r->in_reader && r->page_count > 0u) {
        char st[24];
        snprintf(st, sizeof(st), "P.%u/%u",
                 (unsigned)(r->cur_page + 1u), (unsigned)r->page_count);
        a7_app_set_status(r->app, st, UI_COL_BLUE);
    } else {
        char st[24];
        snprintf(st, sizeof(st), "%u本书", (unsigned)r->book_count);
        a7_app_set_status(r->app, st, UI_COL_BLUE);
    }
}

static void apply_reader_theme(reader_ctx_t *r) {
    uint32_t bg_hex = UI_COL_BG;
    uint32_t fg_hex = 0xE5E5EAu;
    const char *tname = "深色";

    if (r->theme == THEME_SEPIA) {
        bg_hex = 0xF4ECD8u;
        fg_hex = 0x3B2E1Eu;
        tname = "护眼";
    } else if (r->theme == THEME_LIGHT) {
        bg_hex = 0xFFFFFFu;
        fg_hex = 0x1C1C1Eu;
        tname = "浅色";
    }

    lv_obj_set_style_bg_color(r->read_tap_area, UI_COLOR(bg_hex), 0);
    lv_obj_set_style_text_color(r->read_text_lbl, UI_COLOR(fg_hex), 0);
    lv_obj_set_style_text_font(r->read_text_lbl,
                               (r->font_size >= 18) ? &a7_font_cn_full_18 : UI_FONT_14, 0);

    if (r->hud_lbl_font) {
        lv_label_set_text(r->hud_lbl_font, (r->font_size >= 18) ? "字号 18" : "字号 14");
    }
    if (r->hud_lbl_theme) {
        lv_label_set_text(r->hud_lbl_theme, tname);
    }
}

static void render_current_page(reader_ctx_t *r, bool save_pos) {
    const book_item_t *b = current_book(r);
    if (!b || r->page_count == 0u) return;
    if (r->cur_page >= r->page_count) r->cur_page = r->page_count - 1u;

    size_t start_off = r->page_offsets[r->cur_page];
    size_t end_off = (r->cur_page + 1u < r->page_count)
                         ? r->page_offsets[r->cur_page + 1u]
                         : r->file_size;
    size_t span = (end_off > start_off) ? (end_off - start_off) : 0u;
    if (span >= READER_PAGE_BUF_SZ) span = READER_PAGE_BUF_SZ - 1u;

    size_t got = source_read_at(b, start_off, r->page_text, span);
    /* Strip '\r' cleanly and ensure valid NUL-terminated UTF-8 */
    size_t out_n = 0u;
    for (size_t i = 0u; i < got; i++) {
        if (r->page_text[i] == '\r') continue;
        r->page_text[out_n++] = r->page_text[i];
    }
    /* Trim trailing partial UTF-8 lead/continuation if truncated by buffer */
    while (out_n > 0u) {
        size_t pos = out_n - 1u;
        while (pos > 0u && (((uint8_t)r->page_text[pos] & 0xC0u) == 0x80u)) {
            pos--;
        }
        size_t need = r_utf8_char_len((uint8_t)r->page_text[pos]);
        if (pos + need <= out_n) break;
        out_n = pos;
    }
    /* Trim leading/trailing blank newlines for clean page presentation */
    while (out_n > 0u && r->page_text[out_n - 1u] == '\n') {
        out_n--;
    }
    r->page_text[out_n] = '\0';

    lv_label_set_text(r->read_text_lbl, out_n > 0u ? r->page_text : "（空白页）");

    unsigned pct = 100u;
    if (r->page_count > 1u) {
        pct = (unsigned)(((r->cur_page + 1u) * 100u) / r->page_count);
    }

    char tbuf[160];
    snprintf(tbuf, sizeof(tbuf), "%s · %u%%", b->name, pct);
    lv_label_set_text(r->tb_read_title, tbuf);

    char pbuf[32];
    snprintf(pbuf, sizeof(pbuf), "P.%u/%u",
             (unsigned)(r->cur_page + 1u), (unsigned)r->page_count);
    lv_label_set_text(r->hud_lbl_prog, pbuf);

    update_status_badge(r);

    if (save_pos) {
        pos_set(r, b->name, start_off);
        (void)pos_save_all(r);
    }
}

static void set_hud_visible(reader_ctx_t *r, bool visible) {
    r->hud_visible = visible;
    if (visible) {
        lv_obj_remove_flag(r->hud_bar, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(r->hud_bar, LV_OBJ_FLAG_HIDDEN);
    }
}

static void open_book_at_index(reader_ctx_t *r, int idx) {
    if (idx < 0 || (size_t)idx >= r->book_count) return;
    r->cur_book_idx = idx;
    r->in_reader = true;

    const book_item_t *b = &r->books[idx];
    size_t saved_off = pos_get(r, b->name);
    build_page_index(r, b, saved_off);

    lv_obj_add_flag(r->page_lib, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(r->tb_lib_box, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(r->page_read, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(r->tb_read_box, LV_OBJ_FLAG_HIDDEN);

    set_hud_visible(r, false);
    apply_reader_theme(r);
    render_current_page(r, false);
}

static void rebuild_library_list(reader_ctx_t *r);

static void show_library_view(reader_ctx_t *r) {
    if (r->in_reader) {
        const book_item_t *b = current_book(r);
        if (b && r->page_count > 0u && r->cur_page < r->page_count) {
            pos_set(r, b->name, r->page_offsets[r->cur_page]);
            (void)pos_save_all(r);
        }
    }
    r->in_reader = false;
    set_hud_visible(r, false);

    lv_obj_add_flag(r->page_read, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(r->tb_read_box, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(r->page_lib, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(r->tb_lib_box, LV_OBJ_FLAG_HIDDEN);

    rebuild_library_list(r);
    update_status_badge(r);
}

/* ---------------- Instant Dictionary Drawer & IME ---------------- */

static void hide_dict_drawer(reader_ctx_t *r) {
    if (r->dict_backdrop) {
        lv_obj_add_flag(r->dict_backdrop, LV_OBJ_FLAG_HIDDEN);
    }
}

static void show_dict_result(reader_ctx_t *r, const char *query) {
    if (!query || query[0] == '\0') return;
    snprintf(r->dict_query, sizeof(r->dict_query), "%s", query);
    r->dict_stem[0] = '\0';
    memset(&r->dict_entry, 0, sizeof(r->dict_entry));

    bool found = a7_dict_lookup(query, &r->dict_entry, r->dict_stem, sizeof(r->dict_stem));
    r->dict_has_entry = found;

    if (found) {
        lv_label_set_text(r->dict_word_lbl, r->dict_entry.word);

        if (r->dict_stem[0] != '\0') {
            char ph[128];
            snprintf(ph, sizeof(ph), "%.47s  (%.63s)",
                     r->dict_entry.phonetic, r->dict_stem);
            lv_label_set_text(r->dict_phon_lbl, ph);
        } else {
            lv_label_set_text(r->dict_phon_lbl, r->dict_entry.phonetic);
        }

        if (r->dict_entry.pos[0] != '\0') {
            lv_label_set_text(r->dict_pos_lbl, r->dict_entry.pos);
            lv_obj_remove_flag(r->dict_pos_pill, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(r->dict_pos_pill, LV_OBJ_FLAG_HIDDEN);
        }

        char body[384];
        if (r->dict_entry.example[0] != '\0') {
            snprintf(body, sizeof(body), "%s\n例句: %s",
                     r->dict_entry.meaning, r->dict_entry.example);
        } else {
            snprintf(body, sizeof(body), "%s", r->dict_entry.meaning);
        }
        lv_label_set_text(r->dict_body_lbl, body);
        lv_obj_set_style_text_color(r->dict_body_lbl, UI_COLOR(UI_COL_TEXT), 0);
    } else {
        lv_label_set_text(r->dict_word_lbl, query);
        lv_label_set_text(r->dict_phon_lbl, "");
        lv_obj_add_flag(r->dict_pos_pill, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(r->dict_body_lbl,
                          "离线词典未收录该词，可点击「存生词」稍后复习或重新输入。");
        lv_obj_set_style_text_color(r->dict_body_lbl, UI_COLOR(UI_COL_MUTED), 0);
    }

    lv_obj_remove_flag(r->dict_backdrop, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(r->dict_backdrop);
}

static void on_ime_lookup_done(bool confirmed, const char *text, void *ud) {
    reader_ctx_t *r = (reader_ctx_t *)ud;
    r->ime_modal = NULL;
    if (!confirmed || !text || text[0] == '\0') return;

    char clean[64];
    if (r_extract_lookup_word(text, clean, sizeof(clean))) {
        show_dict_result(r, clean);
    } else {
        show_dict_result(r, text);
    }
}

static void open_lookup_ime(reader_ctx_t *r) {
    if (r->ime_modal) return;
    hide_dict_drawer(r);
    a7_ime_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    opts.title = "查词";
    opts.placeholder = "输入英文单词或压笔扫词...";
    opts.max_len = 64u;
    opts.password_mode = false;
    opts.on_done = on_ime_lookup_done;
    opts.user_data = r;
    r->ime_modal = a7_ime_open(lv_layer_top(), &opts);
}

/* ---------------- Lazy Scanner + OCR (Pen-Tip Word Lookup) ---------------- */

static void *scanner_capture_thread(void *arg) {
    reader_ctx_t *r = (reader_ctx_t *)arg;
    while (r->cap_run) {
        a7_scanner_frame_t f;
        memset(&f, 0, sizeof(f));
        if (!a7_scanner_grab(r->scanner, &f, 30)) {
            continue;
        }
        bool is_rec = false;
        pthread_mutex_lock(&r->scan_mu);
        r->last_w = f.width;
        r->last_h = f.height;
        pthread_mutex_lock(&r->mu);
        bool busy = r->ocr_busy;
        pthread_mutex_unlock(&r->mu);
        is_rec = r->scan_recording && !busy;
        if (is_rec && r->scan_frames < READER_SCAN_MAX_FRM) {
            (void)a7_scan_session_push_y8(r->scan_sess, f.data, f.stride);
            r->scan_frames++;
        }
        pthread_mutex_unlock(&r->scan_mu);
        a7_scanner_release(r->scanner, &f);
        if (!is_rec) {
            usleep(40000);
        }
    }
    return NULL;
}

static bool ensure_ocr_and_scanner(reader_ctx_t *r) {
    if (!r->ocr_inited) {
        (void)a7_ocr_config_ensure_template(A7OS_OCR_CONF_PATH);
        (void)a7_ocr_config_load(A7OS_OCR_CONF_PATH, &r->ocr_cfg);
        r->ocr = a7_ocr_init(&r->ocr_cfg);
        r->ocr_inited = true;
        a7_scan_options_from_ocr_cfg(&r->ocr_cfg, &r->scan_opt);
        r->scan_opt.multi_line = false;
        r->scan_opt.ten_line_mode = false;
        r->scan_opt.save_images = false;
        r->scan_sess = a7_scan_session_create(r->ocr, &r->scan_opt);
    }
    if (!r->scanner) {
        r->scanner = a7_scanner_open(NULL);
        if (r->scanner && !a7_scanner_start(r->scanner)) {
            a7_scanner_close(r->scanner);
            r->scanner = NULL;
        }
        if (r->scanner) {
            r->cap_run = true;
            if (pthread_create(&r->cap_thread, NULL, scanner_capture_thread, r) == 0) {
                r->cap_thread_active = true;
            } else {
                r->cap_run = false;
            }
        }
    }
    return r->scanner != NULL && r->scan_sess != NULL;
}

static void stop_scanner(reader_ctx_t *r) {
    if (r->cap_thread_active) {
        r->cap_run = false;
        pthread_join(r->cap_thread, NULL);
        r->cap_thread_active = false;
    }
    if (r->scanner) {
        a7_scanner_close(r->scanner);
        r->scanner = NULL;
    }
    (void)a7_scanner_set_led(0);
}

static void *scan_finish_worker(void *arg) {
    reader_ctx_t *r = (reader_ctx_t *)arg;
    a7_scan_stroke_t sum;
    memset(&sum, 0, sizeof(sum));
    bool ok = a7_scan_session_end_stroke(r->scan_sess, a7_app_now_ms(), &sum);

    a7_study_payload_t *pl = (a7_study_payload_t *)calloc(1, sizeof(*pl));
    if (pl && ok) {
        (void)a7_scan_session_finalize(r->scan_sess, pl);
    }

    pthread_mutex_lock(&r->mu);
    r->scan_text[0] = '\0';
    r->scan_err[0] = '\0';
    r->scan_ok = false;
    if (ok && pl && pl->ok) {
        const char *txt = pl->plain_text[0] ? pl->plain_text : pl->formatted_text;
        if (txt && txt[0] != '\0') {
            r_copy_str(r->scan_text, sizeof(r->scan_text), txt);
            r->scan_ok = true;
        } else {
            snprintf(r->scan_err, sizeof(r->scan_err), "未识别到单词");
        }
    } else if (!pl) {
        snprintf(r->scan_err, sizeof(r->scan_err), "内存不足");
    } else {
        snprintf(r->scan_err, sizeof(r->scan_err), "%s",
                 pl->error[0] ? pl->error : "扫描帧数不足，请重试");
    }
    r->ocr_busy = false;
    r->scan_done = true;
    pthread_mutex_unlock(&r->mu);

    if (pl) {
        a7_study_payload_free(pl);
        free(pl);
    }
    return NULL;
}

static void start_pen_scan(reader_ctx_t *r) {
    pthread_mutex_lock(&r->mu);
    bool busy = r->ocr_busy;
    pthread_mutex_unlock(&r->mu);
    if (r->scan_recording || busy) return;
    (void)a7_scanner_set_led(255);

    if (!ensure_ocr_and_scanner(r)) {
        (void)a7_scanner_set_led(0);
        a7_app_toast(r->app, "扫描头未就绪", 1400);
        return;
    }

    pthread_mutex_lock(&r->scan_mu);
    uint32_t w = r->last_w ? r->last_w : 288u;
    uint32_t h = r->last_h ? r->last_h : 360u;
    bool ok = a7_scan_session_begin_stroke(r->scan_sess, w, h);
    if (ok) {
        r->scan_frames = 0u;
        r->scan_recording = true;
    }
    pthread_mutex_unlock(&r->scan_mu);

    if (!ok) {
        (void)a7_scanner_set_led(0);
        a7_app_toast(r->app, a7_ocr_last_error(r->ocr), 1500);
        return;
    }
    update_status_badge(r);
}

static void finish_pen_scan(reader_ctx_t *r) {
    pthread_mutex_lock(&r->scan_mu);
    if (!r->scan_recording) {
        pthread_mutex_unlock(&r->scan_mu);
        return;
    }
    r->scan_recording = false;
    pthread_mutex_lock(&r->mu);
    r->ocr_busy = true;
    pthread_mutex_unlock(&r->mu);
    pthread_mutex_unlock(&r->scan_mu);

    (void)a7_scanner_set_led(0);
    update_status_badge(r);

    pthread_t th;
    if (pthread_create(&th, NULL, scan_finish_worker, r) == 0) {
        pthread_detach(th);
    } else {
        pthread_mutex_lock(&r->mu);
        r->ocr_busy = false;
        pthread_mutex_unlock(&r->mu);
        update_status_badge(r);
    }
}

/* ---------------- UI Callbacks ---------------- */

static void on_book_row_clicked(lv_event_t *e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    open_book_at_index(&g_reader, idx);
}

static void on_refresh_clicked(lv_event_t *e) {
    (void)e;
    scan_library(&g_reader);
    rebuild_library_list(&g_reader);
    update_status_badge(&g_reader);
    a7_app_toast(g_reader.app, "书架已刷新", 900);
}

static void on_lookup_btn_clicked(lv_event_t *e) {
    (void)e;
    open_lookup_ime(&g_reader);
}

static void on_reader_area_clicked(lv_event_t *e) {
    (void)e;
    reader_ctx_t *r = &g_reader;
    lv_point_t pt = { UI_W / 2, UI_CONTENT_H / 2 };
    lv_indev_t *indev = lv_indev_active();
    if (indev) {
        lv_indev_get_point(indev, &pt);
    }

    if (pt.x < (UI_W / 3)) {
        if (r->cur_page > 0u) {
            r->cur_page--;
            render_current_page(r, true);
        } else {
            a7_app_toast(r->app, "已是第一页", 800);
        }
    } else if (pt.x > ((UI_W * 2) / 3)) {
        if (r->cur_page + 1u < r->page_count) {
            r->cur_page++;
            render_current_page(r, true);
        } else {
            a7_app_toast(r->app, "已是最后一页", 800);
        }
    } else {
        set_hud_visible(r, !r->hud_visible);
    }
}

static void on_hud_bookshelf_clicked(lv_event_t *e) {
    (void)e;
    show_library_view(&g_reader);
}

static void on_hud_font_clicked(lv_event_t *e) {
    (void)e;
    reader_ctx_t *r = &g_reader;
    const book_item_t *b = current_book(r);
    size_t cur_off = (r->page_count > 0u && r->cur_page < r->page_count)
                         ? r->page_offsets[r->cur_page]
                         : 0u;
    r->font_size = (r->font_size >= 18) ? 14 : 18;
    apply_reader_theme(r);
    if (b) {
        build_page_index(r, b, cur_off);
        render_current_page(r, true);
    }
}

static void on_hud_theme_clicked(lv_event_t *e) {
    (void)e;
    reader_ctx_t *r = &g_reader;
    r->theme = (reader_theme_t)(((int)r->theme + 1) % 3);
    apply_reader_theme(r);
    (void)pos_save_all(r);
}

static void on_dict_backdrop_clicked(lv_event_t *e) {
    if (lv_event_get_target(e) == g_reader.dict_backdrop) {
        hide_dict_drawer(&g_reader);
    }
}

static void on_dict_close_clicked(lv_event_t *e) {
    (void)e;
    hide_dict_drawer(&g_reader);
}

static size_t r_utf8_safe_len(const char *s, size_t max_bytes) {
    size_t n = strlen(s);
    if (n <= max_bytes) return n;
    n = max_bytes;
    while (n > 0u && ((unsigned char)s[n] & 0xC0u) == 0x80u) {
        n--;
    }
    return n;
}

static void on_dict_save_clicked(lv_event_t *e) {
    (void)e;
    reader_ctx_t *r = &g_reader;
    a7_note_t n;
    memset(&n, 0, sizeof(n));
    snprintf(n.tag, sizeof(n.tag), "%s", "生词");

    if (r->dict_has_entry) {
        r_copy_str(n.title, sizeof(n.title), r->dict_entry.word);
        if (r->dict_entry.phonetic[0] != '\0' || r->dict_entry.pos[0] != '\0') {
            snprintf(n.front, sizeof(n.front), "%.63s  %.47s  %.15s",
                     r->dict_entry.word, r->dict_entry.phonetic, r->dict_entry.pos);
        } else {
            r_copy_str(n.front, sizeof(n.front), r->dict_entry.word);
        }
        if (r->dict_entry.example[0] != '\0') {
            int mlen = (int)r_utf8_safe_len(r->dict_entry.meaning, 159u);
            int elen = (int)r_utf8_safe_len(r->dict_entry.example, 159u);
            snprintf(n.back, sizeof(n.back), "%.*s\n例句: %.*s",
                     mlen, r->dict_entry.meaning, elen, r->dict_entry.example);
        } else {
            r_copy_str(n.back, sizeof(n.back), r->dict_entry.meaning);
        }
    } else {
        r_copy_str(n.title, sizeof(n.title), r->dict_query);
        r_copy_str(n.front, sizeof(n.front), r->dict_query);
        r_copy_str(n.back, sizeof(n.back), "（离线阅读生词记录）");
    }

    if (a7_notes_save(NULL, &n)) {
        a7_app_toast(r->app, "已存入生词本", 1200);
    } else {
        a7_app_toast(r->app, "保存生词失败", 1400);
    }
}

/* ---------------- App Key & Tick Callbacks ---------------- */

static void on_app_key(a7_app_t *app, a7_key_event_t ev, void *ud) {
    reader_ctx_t *r = (reader_ctx_t *)ud;
    switch (ev) {
    case A7_KEY_SCAN_DOWN:
        start_pen_scan(r);
        break;
    case A7_KEY_SCAN_UP:
        finish_pen_scan(r);
        break;
    case A7_KEY_HOME_SHORT:
        if (r->ime_modal) {
            a7_ime_close(r->ime_modal);
            r->ime_modal = NULL;
        } else if (r->dict_backdrop && !lv_obj_has_flag(r->dict_backdrop, LV_OBJ_FLAG_HIDDEN)) {
            hide_dict_drawer(r);
        } else if (r->in_reader) {
            show_library_view(r);
        } else {
            a7_app_quit(app);
        }
        break;
    default:
        break;
    }
}

static void on_app_tick(a7_app_t *app, uint64_t now_ms, void *ud) {
    (void)app;
    (void)now_ms;
    reader_ctx_t *r = (reader_ctx_t *)ud;

    bool got_scan = false;
    bool scan_ok = false;
    char stext[512];
    char serr[160];
    stext[0] = '\0';
    serr[0] = '\0';

    pthread_mutex_lock(&r->mu);
    if (r->scan_done) {
        scan_ok = r->scan_ok;
        snprintf(stext, sizeof(stext), "%s", r->scan_text);
        snprintf(serr, sizeof(serr), "%s", r->scan_err);
        r->scan_done = false;
        got_scan = true;
    }
    pthread_mutex_unlock(&r->mu);

    if (got_scan) {
        update_status_badge(r);
        if (scan_ok && stext[0] != '\0') {
            char word[64];
            bool has_word = r_extract_lookup_word(stext, word, sizeof(word));
            const char *chosen = has_word ? word : stext;

            if (r->ime_modal) {
                a7_ime_append_text(r->ime_modal, chosen);
            } else {
                show_dict_result(r, chosen);
            }
        } else {
            a7_app_toast(r->app, serr[0] ? serr : "未识别到单词", 1400);
        }
    }
}

/* ---------------- UI Builders ---------------- */

static lv_obj_t *make_pill_btn(lv_obj_t *parent, const char *txt, int32_t w, int32_t h,
                               uint32_t bg, lv_event_cb_t cb, void *ud,
                               lv_obj_t **out_lbl) {
    lv_obj_t *btn = lv_button_create(parent);
    if (w > 0) {
        lv_obj_set_size(btn, w, h);
    } else {
        lv_obj_set_height(btn, h);
        lv_obj_set_flex_grow(btn, 1);
    }
    ui_style_button(btn, bg, UI_COL_TEXT, h / 2);
    lv_obj_set_style_pad_hor(btn, 6, 0);
    ui_anim_bind_press_feedback(btn);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, ud);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, txt);
    lv_obj_set_style_text_font(lbl, UI_FONT_14, 0);
    lv_obj_center(lbl);
    if (out_lbl) *out_lbl = lbl;
    return btn;
}

static void rebuild_library_list(reader_ctx_t *r) {
    if (!r->lib_list) return;
    lv_obj_clean(r->lib_list);

    char hdr[64];
    snprintf(hdr, sizeof(hdr), "书架 (%u)", (unsigned)r->book_count);
    lv_label_set_text(r->tb_lib_info, hdr);

    for (size_t i = 0; i < r->book_count; i++) {
        const book_item_t *b = &r->books[i];
        size_t saved_off = pos_get(r, b->name);
        unsigned pct = 0u;
        if (b->size > 0u && saved_off > 0u) {
            pct = (unsigned)((saved_off * 100u) / b->size);
            if (pct > 100u) pct = 100u;
            if (pct == 0u) pct = 1u;
        }

        lv_obj_t *row = lv_obj_create(r->lib_list);
        ui_style_card(row, 10);
        lv_obj_set_size(row, 610, 36);
        lv_obj_set_style_bg_color(row, UI_COLOR(UI_COL_SURFACE_ROW), 0);
        lv_obj_set_style_pad_hor(row, 10, 0);
        lv_obj_set_style_pad_ver(row, 4, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row, 8, 0);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        ui_anim_bind_press_feedback(row);
        lv_obj_add_event_cb(row, on_book_row_clicked, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);

        /* Folder badge */
        lv_obj_t *tag = lv_obj_create(row);
        ui_style_clear_container(tag);
        lv_obj_set_size(tag, 44, 20);
        lv_obj_set_style_bg_color(tag, UI_COLOR(b->is_builtin ? UI_COL_TINT_INDIGO : UI_COL_SURFACE_HI), 0);
        lv_obj_set_style_bg_opa(tag, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(tag, 6, 0);
        lv_obj_remove_flag(tag, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *tlbl = lv_label_create(tag);
        lv_label_set_text(tlbl, b->folder_tag);
        lv_obj_set_style_text_font(tlbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(tlbl, UI_COLOR(b->is_builtin ? UI_COL_INDIGO : UI_COL_MUTED), 0);
        lv_obj_center(tlbl);

        /* Book filename */
        lv_obj_t *name_lbl = lv_label_create(row);
        lv_obj_set_flex_grow(name_lbl, 1);
        lv_label_set_long_mode(name_lbl, LV_LABEL_LONG_DOT);
        lv_label_set_text(name_lbl, b->name);
        lv_obj_set_style_text_font(name_lbl, &a7_font_cn_full_18, 0);
        lv_obj_set_style_text_color(name_lbl, UI_COLOR(UI_COL_TEXT), 0);
        lv_obj_remove_flag(name_lbl, LV_OBJ_FLAG_CLICKABLE);

        /* File size in KB */
        char sbuf[24];
        if (b->size >= 1024u) {
            unsigned kb10 = (unsigned)((b->size * 10u) / 1024u);
            snprintf(sbuf, sizeof(sbuf), "%u.%u KB", kb10 / 10u, kb10 % 10u);
        } else {
            snprintf(sbuf, sizeof(sbuf), "%u B", (unsigned)b->size);
        }
        lv_obj_t *sz_lbl = lv_label_create(row);
        lv_label_set_text(sz_lbl, sbuf);
        lv_obj_set_style_text_font(sz_lbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(sz_lbl, UI_COLOR(UI_COL_MUTED), 0);
        lv_obj_remove_flag(sz_lbl, LV_OBJ_FLAG_CLICKABLE);

        /* Saved reading progress % pill */
        lv_obj_t *prog_pill = lv_obj_create(row);
        ui_style_clear_container(prog_pill);
        lv_obj_set_size(prog_pill, 52, 22);
        lv_obj_set_style_bg_color(prog_pill,
                                  UI_COLOR(pct > 0u ? UI_COL_TINT_GREEN : UI_COL_SURFACE_HI), 0);
        lv_obj_set_style_bg_opa(prog_pill, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(prog_pill, 11, 0);
        lv_obj_remove_flag(prog_pill, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *plbl = lv_label_create(prog_pill);
        char pbuf[16];
        snprintf(pbuf, sizeof(pbuf), "%u%%", pct);
        lv_label_set_text(plbl, pbuf);
        lv_obj_set_style_text_font(plbl, UI_FONT_14, 0);
        lv_obj_set_style_text_color(plbl,
                                    UI_COLOR(pct > 0u ? UI_COL_GREEN : UI_COL_MUTED), 0);
        lv_obj_center(plbl);
    }
}

static void build_ui(reader_ctx_t *r) {
    /* Topbar center slot */
    lv_obj_t *tc = a7_app_topbar_center(r->app);
    lv_obj_set_width(tc, 320);
    lv_obj_align(tc, LV_ALIGN_CENTER, 10, 0);

    r->tb_lib_box = lv_obj_create(tc);
    ui_style_clear_container(r->tb_lib_box);
    lv_obj_set_size(r->tb_lib_box, 320, 24);
    lv_obj_set_flex_flow(r->tb_lib_box, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r->tb_lib_box, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r->tb_lib_box, 8, 0);

    r->tb_lib_info = lv_label_create(r->tb_lib_box);
    lv_label_set_text(r->tb_lib_info, "书架");
    lv_obj_set_style_text_font(r->tb_lib_info, UI_FONT_14, 0);
    lv_obj_set_style_text_color(r->tb_lib_info, UI_COLOR(UI_COL_MUTED), 0);

    (void)make_pill_btn(r->tb_lib_box, "刷新", 54, 22, UI_COL_SURFACE,
                        on_refresh_clicked, NULL, NULL);
    (void)make_pill_btn(r->tb_lib_box, "查词", 54, 22, UI_COL_BLUE,
                        on_lookup_btn_clicked, NULL, NULL);

    r->tb_read_box = lv_obj_create(tc);
    ui_style_clear_container(r->tb_read_box);
    lv_obj_set_size(r->tb_read_box, 320, 24);
    lv_obj_add_flag(r->tb_read_box, LV_OBJ_FLAG_HIDDEN);

    r->tb_read_title = lv_label_create(r->tb_read_box);
    lv_obj_set_width(r->tb_read_title, 316);
    lv_label_set_long_mode(r->tb_read_title, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(r->tb_read_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(r->tb_read_title, UI_FONT_14, 0);
    lv_obj_set_style_text_color(r->tb_read_title, UI_COLOR(UI_COL_MUTED), 0);
    lv_obj_center(r->tb_read_title);

    lv_obj_t *body = a7_app_content(r->app);

    /* ===== Library View (640x144) ===== */
    r->page_lib = lv_obj_create(body);
    ui_style_clear_container(r->page_lib);
    lv_obj_set_pos(r->page_lib, 0, 0);
    lv_obj_set_size(r->page_lib, UI_W, UI_CONTENT_H);
    lv_obj_set_style_pad_hor(r->page_lib, 8, 0);
    lv_obj_set_style_pad_ver(r->page_lib, 4, 0);

    r->lib_list = lv_obj_create(r->page_lib);
    ui_style_card(r->lib_list, 14);
    lv_obj_set_pos(r->lib_list, 0, 0);
    lv_obj_set_size(r->lib_list, UI_W - 16, UI_CONTENT_H - 8);
    lv_obj_set_style_pad_all(r->lib_list, 6, 0);
    lv_obj_set_style_pad_row(r->lib_list, 5, 0);
    lv_obj_set_flex_flow(r->lib_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(r->lib_list, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(r->lib_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(r->lib_list, LV_DIR_VER);

    /* ===== Reader View (640x144) ===== */
    r->page_read = lv_obj_create(body);
    ui_style_clear_container(r->page_read);
    lv_obj_set_pos(r->page_read, 0, 0);
    lv_obj_set_size(r->page_read, UI_W, UI_CONTENT_H);
    lv_obj_add_flag(r->page_read, LV_OBJ_FLAG_HIDDEN);

    /* Full-width tap surface */
    r->read_tap_area = lv_obj_create(r->page_read);
    ui_style_clear_container(r->read_tap_area);
    lv_obj_set_pos(r->read_tap_area, 0, 0);
    lv_obj_set_size(r->read_tap_area, UI_W, UI_CONTENT_H);
    lv_obj_set_style_bg_color(r->read_tap_area, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(r->read_tap_area, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(r->read_tap_area, 14, 0);
    lv_obj_set_style_pad_ver(r->read_tap_area, 8, 0);
    lv_obj_add_flag(r->read_tap_area, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(r->read_tap_area, on_reader_area_clicked, LV_EVENT_CLICKED, NULL);

    r->read_text_lbl = lv_label_create(r->read_tap_area);
    lv_obj_set_width(r->read_text_lbl, UI_W - 28);
    lv_label_set_long_mode(r->read_text_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_line_space(r->read_text_lbl, 4, 0);
    lv_obj_remove_flag(r->read_text_lbl, LV_OBJ_FLAG_CLICKABLE);

    /* Bottom HUD bar (toggled by tapping center third) */
    r->hud_bar = lv_obj_create(r->page_read);
    ui_style_card(r->hud_bar, 14);
    lv_obj_set_pos(r->hud_bar, 8, UI_CONTENT_H - 42);
    lv_obj_set_size(r->hud_bar, UI_W - 16, 38);
    lv_obj_set_style_bg_color(r->hud_bar, UI_COLOR(UI_COL_MODAL), 0);
    lv_obj_set_style_bg_opa(r->hud_bar, LV_OPA_90, 0);
    lv_obj_set_style_border_color(r->hud_bar, UI_COLOR(UI_COL_BORDER), 0);
    lv_obj_set_style_border_width(r->hud_bar, 1, 0);
    lv_obj_set_style_pad_hor(r->hud_bar, 8, 0);
    lv_obj_set_style_pad_ver(r->hud_bar, 4, 0);
    lv_obj_set_flex_flow(r->hud_bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r->hud_bar, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r->hud_bar, 6, 0);
    lv_obj_add_flag(r->hud_bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(r->hud_bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(r->hud_bar, LV_OBJ_FLAG_HIDDEN);

    (void)make_pill_btn(r->hud_bar, "书架", 72, 28, UI_COL_SURFACE_HI,
                        on_hud_bookshelf_clicked, NULL, NULL);
    r->hud_btn_font = make_pill_btn(r->hud_bar, "字号 14", 84, 28, UI_COL_SURFACE_HI,
                                    on_hud_font_clicked, NULL, &r->hud_lbl_font);
    r->hud_btn_theme = make_pill_btn(r->hud_bar, "深色", 74, 28, UI_COL_SURFACE_HI,
                                     on_hud_theme_clicked, NULL, &r->hud_lbl_theme);
    (void)make_pill_btn(r->hud_bar, "查词", 74, 28, UI_COL_BLUE,
                        on_lookup_btn_clicked, NULL, NULL);

    r->hud_lbl_prog = lv_label_create(r->hud_bar);
    lv_obj_set_flex_grow(r->hud_lbl_prog, 1);
    lv_obj_set_style_text_align(r->hud_lbl_prog, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_text(r->hud_lbl_prog, "P.1/1");
    lv_obj_set_style_text_font(r->hud_lbl_prog, UI_FONT_14, 0);
    lv_obj_set_style_text_color(r->hud_lbl_prog, UI_COLOR(UI_COL_ORANGE), 0);

    /* ===== Instant Dictionary Bottom Drawer (on active screen) ===== */
    r->dict_backdrop = lv_obj_create(lv_screen_active());
    ui_style_clear_container(r->dict_backdrop);
    lv_obj_set_pos(r->dict_backdrop, 0, 0);
    lv_obj_set_size(r->dict_backdrop, UI_W, UI_H);
    lv_obj_set_style_bg_color(r->dict_backdrop, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(r->dict_backdrop, LV_OPA_60, 0);
    lv_obj_add_flag(r->dict_backdrop, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(r->dict_backdrop, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(r->dict_backdrop, on_dict_backdrop_clicked, LV_EVENT_CLICKED, NULL);

    r->dict_card = lv_obj_create(r->dict_backdrop);
    ui_style_card(r->dict_card, 16);
    lv_obj_set_style_bg_color(r->dict_card, UI_COLOR(UI_COL_MODAL), 0);
    lv_obj_set_style_border_color(r->dict_card, UI_COLOR(UI_COL_BORDER), 0);
    lv_obj_set_style_border_width(r->dict_card, 1, 0);
    lv_obj_set_size(r->dict_card, UI_W - 16, 126);
    lv_obj_align(r->dict_card, LV_ALIGN_BOTTOM_MID, 0, -6);
    lv_obj_set_style_pad_hor(r->dict_card, 10, 0);
    lv_obj_set_style_pad_ver(r->dict_card, 8, 0);
    lv_obj_set_flex_flow(r->dict_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(r->dict_card, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(r->dict_card, 6, 0);
    lv_obj_remove_flag(r->dict_card, LV_OBJ_FLAG_SCROLLABLE);

    /* Drawer header: word + phonetic + POS + actions */
    lv_obj_t *dhdr = lv_obj_create(r->dict_card);
    ui_style_clear_container(dhdr);
    lv_obj_set_size(dhdr, UI_W - 36, 28);
    lv_obj_set_flex_flow(dhdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(dhdr, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(dhdr, 6, 0);

    r->dict_word_lbl = lv_label_create(dhdr);
    lv_obj_set_style_text_font(r->dict_word_lbl, &a7_font_cn_full_18, 0);
    lv_obj_set_style_text_color(r->dict_word_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_label_set_text(r->dict_word_lbl, "");

    r->dict_pos_pill = lv_obj_create(dhdr);
    ui_style_clear_container(r->dict_pos_pill);
    lv_obj_set_size(r->dict_pos_pill, LV_SIZE_CONTENT, 20);
    lv_obj_set_style_bg_color(r->dict_pos_pill, UI_COLOR(UI_COL_TINT_INDIGO), 0);
    lv_obj_set_style_bg_opa(r->dict_pos_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(r->dict_pos_pill, 8, 0);
    lv_obj_set_style_pad_hor(r->dict_pos_pill, 6, 0);
    r->dict_pos_lbl = lv_label_create(r->dict_pos_pill);
    lv_obj_set_style_text_font(r->dict_pos_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(r->dict_pos_lbl, UI_COLOR(UI_COL_BLUE), 0);
    lv_obj_center(r->dict_pos_lbl);

    r->dict_phon_lbl = lv_label_create(dhdr);
    lv_obj_set_flex_grow(r->dict_phon_lbl, 1);
    lv_label_set_long_mode(r->dict_phon_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(r->dict_phon_lbl, UI_FONT_14, 0);
    lv_obj_set_style_text_color(r->dict_phon_lbl, UI_COLOR(UI_COL_ORANGE), 0);
    lv_label_set_text(r->dict_phon_lbl, "");

    (void)make_pill_btn(dhdr, "再查", 50, 26, UI_COL_SURFACE_HI,
                        on_lookup_btn_clicked, NULL, NULL);
    r->dict_save_btn = make_pill_btn(dhdr, "存生词", 66, 26, UI_COL_GREEN,
                                     on_dict_save_clicked, NULL, NULL);
    (void)make_pill_btn(dhdr, "关闭", 50, 26, UI_COL_BTN_SEC,
                        on_dict_close_clicked, NULL, NULL);

    /* Scrollable meaning + example body */
    lv_obj_t *dbody = lv_obj_create(r->dict_card);
    ui_style_clear_container(dbody);
    lv_obj_set_size(dbody, UI_W - 36, 76);
    lv_obj_set_style_bg_color(dbody, UI_COLOR(UI_COL_BG), 0);
    lv_obj_set_style_bg_opa(dbody, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(dbody, 10, 0);
    lv_obj_set_style_pad_all(dbody, 8, 0);
    lv_obj_add_flag(dbody, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(dbody, LV_DIR_VER);

    r->dict_body_lbl = lv_label_create(dbody);
    lv_obj_set_width(r->dict_body_lbl, UI_W - 56);
    lv_label_set_long_mode(r->dict_body_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(r->dict_body_lbl, &a7_font_cn_full_18, 0);
    lv_obj_set_style_text_color(r->dict_body_lbl, UI_COLOR(UI_COL_TEXT), 0);
    lv_label_set_text(r->dict_body_lbl, "");
}

/* ---------------- Main Entry ---------------- */

int main(int argc, char **argv) {
    memset(&g_reader, 0, sizeof(g_reader));
    g_reader.cur_book_idx = -1;
    g_reader.font_size = 14;
    g_reader.theme = THEME_DARK;

    const char *open_path = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--open") == 0 && i + 1 < argc) {
            open_path = argv[++i];
        } else if (argv[i][0] != '-' && !open_path) {
            open_path = argv[i];
        }
    }

    pthread_mutex_init(&g_reader.mu, NULL);
    pthread_mutex_init(&g_reader.scan_mu, NULL);

    pos_load_all(&g_reader);
    (void)a7_dict_load_custom(A7OS_DICT_CUSTOM_PATH);
    scan_library(&g_reader);

    a7_app_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.app_id = "a7-reader";
    cfg.title = "离线阅读";
    cfg.voice_raw_mode = false;
    cfg.idle_timeout_sec = 300;
    cfg.on_key = on_app_key;
    cfg.on_tick = on_app_tick;
    cfg.user_data = &g_reader;

    g_reader.app = a7_app_init(&cfg);
    if (!g_reader.app) {
        fprintf(stderr, "a7-reader: a7_app_init failed\n");
        pthread_mutex_destroy(&g_reader.scan_mu);
        pthread_mutex_destroy(&g_reader.mu);
        return 1;
    }

    build_ui(&g_reader);
    rebuild_library_list(&g_reader);
    update_status_badge(&g_reader);

    /* Optional CLI direct book open */
    if (open_path) {
        int found_idx = -1;
        for (size_t i = 0; i < g_reader.book_count; i++) {
            if (strcmp(g_reader.books[i].path, open_path) == 0 ||
                strcmp(g_reader.books[i].name, open_path) == 0) {
                found_idx = (int)i;
                break;
            }
        }
        if (found_idx >= 0) {
            open_book_at_index(&g_reader, found_idx);
        }
    }

    int rc = a7_app_run(g_reader.app);

    if (g_reader.in_reader) {
        const book_item_t *b = current_book(&g_reader);
        if (b && g_reader.page_count > 0u && g_reader.cur_page < g_reader.page_count) {
            pos_set(&g_reader, b->name, g_reader.page_offsets[g_reader.cur_page]);
            (void)pos_save_all(&g_reader);
        }
    }
    if (g_reader.ime_modal) {
        a7_ime_close(g_reader.ime_modal);
        g_reader.ime_modal = NULL;
    }

    stop_scanner(&g_reader);
    pthread_mutex_lock(&g_reader.mu);
    bool ocr_still_busy = g_reader.ocr_busy;
    pthread_mutex_unlock(&g_reader.mu);
    a7_app_deinit(g_reader.app);

    if (ocr_still_busy) {
        /* Detached OCR worker still active; avoid UAF / destroying locked mutex */
        fflush(NULL);
        _exit(rc);
    }

    if (g_reader.scan_sess) {
        a7_scan_session_destroy(g_reader.scan_sess);
        g_reader.scan_sess = NULL;
    }
    if (g_reader.ocr) {
        a7_ocr_deinit(g_reader.ocr);
        g_reader.ocr = NULL;
    }
    a7_dict_unload_custom();
    free(g_reader.page_offsets);
    pthread_mutex_destroy(&g_reader.scan_mu);
    pthread_mutex_destroy(&g_reader.mu);

    if (g_reader.ocr_inited) {
        /* Bypass uClibc __cxa_atexit destructors of dlopen'd proprietary C++ NPU libs */
        fflush(NULL);
        _exit(rc);
    }
    return rc;
}
