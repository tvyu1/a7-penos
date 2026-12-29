#include "sys_files.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef LV_CONF_INCLUDE_SIMPLE
#include "lvgl/lvgl.h"
#if defined(LV_USE_LODEPNG) && LV_USE_LODEPNG
#include "lvgl/src/libs/lodepng/lodepng.h"
#endif
#if defined(LV_USE_TJPGD) && LV_USE_TJPGD
#include "lvgl/src/libs/tjpgd/tjpgd.h"
#endif
#endif

static int ascii_lower(unsigned char c) {
    return (c >= 'A' && c <= 'Z') ? (int)(c + ('a' - 'A')) : (int)c;
}

static bool ascii_isspace(int c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static int cmp_str_icase(const char *a, const char *b) {
    while (*a && *b) {
        int ca = ascii_lower((unsigned char)*a);
        int cb = ascii_lower((unsigned char)*b);
        if (ca != cb) {
            return ca - cb;
        }
        a++;
        b++;
    }
    return ascii_lower((unsigned char)*a) - ascii_lower((unsigned char)*b);
}

static int cmp_entries(const void *pa, const void *pb) {
    const a7_file_entry_t *a = (const a7_file_entry_t *)pa;
    const a7_file_entry_t *b = (const a7_file_entry_t *)pb;
    if (a->is_dir != b->is_dir) {
        return a->is_dir ? -1 : 1;
    }
    return cmp_str_icase(a->name, b->name);
}

void a7_files_join_path(const char *dir, const char *name, char *out, size_t out_sz) {
    if (!out || out_sz == 0) {
        return;
    }
    if (!dir || dir[0] == '\0') {
        snprintf(out, out_sz, "/%s", name ? name : "");
        return;
    }
    size_t dlen = strlen(dir);
    while (dlen > 1 && dir[dlen - 1] == '/') {
        dlen--;
    }
    if (dlen == 1 && dir[0] == '/') {
        snprintf(out, out_sz, "/%s", name ? name : "");
    } else {
        snprintf(out, out_sz, "%.*s/%s", (int)dlen, dir, name ? name : "");
    }
}

void a7_files_parent_dir(const char *path, char *out, size_t out_sz) {
    if (!out || out_sz == 0) {
        return;
    }
    if (!path || path[0] != '/') {
        snprintf(out, out_sz, "/");
        return;
    }
    size_t len = strlen(path);
    while (len > 1 && path[len - 1] == '/') {
        len--;
    }
    if (len <= 1) {
        snprintf(out, out_sz, "/");
        return;
    }
    while (len > 1 && path[len - 1] != '/') {
        len--;
    }
    if (len <= 1) {
        snprintf(out, out_sz, "/");
        return;
    }
    len--; /* drop trailing slash */
    if (len >= out_sz) {
        len = out_sz - 1;
    }
    memcpy(out, path, len);
    out[len] = '\0';
}

void a7_files_format_size(uint64_t bytes, char *out, size_t out_sz) {
    if (!out || out_sz == 0) {
        return;
    }
    if (bytes < 1024u) {
        snprintf(out, out_sz, "%lluB", (unsigned long long)bytes);
    } else if (bytes < 1024u * 1024u) {
        unsigned tenths = (unsigned)((bytes * 10u + 512u) / 1024u);
        if (tenths >= 100u) {
            snprintf(out, out_sz, "%uK", (unsigned)((bytes + 512u) / 1024u));
        } else {
            snprintf(out, out_sz, "%u.%uK", tenths / 10u, tenths % 10u);
        }
    } else if (bytes < 1024ULL * 1024ULL * 1024ULL) {
        unsigned tenths = (unsigned)((bytes * 10u + 524288u) / (1024u * 1024u));
        if (tenths >= 100u) {
            snprintf(out, out_sz, "%uM", (unsigned)((bytes + 524288u) / (1024u * 1024u)));
        } else {
            snprintf(out, out_sz, "%u.%uM", tenths / 10u, tenths % 10u);
        }
    } else {
        unsigned tenths = (unsigned)((bytes * 10ULL) / (1024ULL * 1024ULL * 1024ULL));
        snprintf(out, out_sz, "%u.%uG", tenths / 10u, tenths % 10u);
    }
}

static bool is_protected_userdata_path(const char *path) {
    static const char *const k_prot[] = {
        "/userdata/.activation",
        "/userdata/axs_tp_fw_check_info",
        "/userdata/cfg",
        "/userdata/recovery",
        "/userdata/DictPenData",
    };
    for (size_t i = 0; i < sizeof(k_prot) / sizeof(k_prot[0]); i++) {
        size_t len = strlen(k_prot[i]);
        if (strcmp(path, k_prot[i]) == 0 ||
            (strncmp(path, k_prot[i], len) == 0 && path[len] == '/')) {
            return true;
        }
    }
    return false;
}

void a7_files_format_mode(mode_t mode, char out[12]) {
    if (!out) return;
    out[0] = S_ISDIR(mode) ? 'd' : (S_ISLNK(mode) ? 'l' : '-');
    out[1] = (mode & S_IRUSR) ? 'r' : '-';
    out[2] = (mode & S_IWUSR) ? 'w' : '-';
    out[3] = (mode & S_IXUSR) ? 'x' : '-';
    out[4] = (mode & S_IRGRP) ? 'r' : '-';
    out[5] = (mode & S_IWGRP) ? 'w' : '-';
    out[6] = (mode & S_IXGRP) ? 'x' : '-';
    out[7] = (mode & S_IROTH) ? 'r' : '-';
    out[8] = (mode & S_IWOTH) ? 'w' : '-';
    out[9] = (mode & S_IXOTH) ? 'x' : '-';
    out[10] = '\0';
}

static bool files_path_has_dotdot(const char *path) {
    const char *p = path;
    while (*p != '\0') {
        while (*p == '/') p++;
        const char *seg = p;
        while (*p != '\0' && *p != '/') p++;
        if ((size_t)(p - seg) == 2u && seg[0] == '.' && seg[1] == '.') {
            return true;
        }
    }
    return false;
}

bool a7_files_is_deletable_path(const char *path) {
    if (!path || path[0] != '/') {
        return false;
    }
    if (files_path_has_dotdot(path)) {
        return false;
    }
    /* Restrict in-UI deletion/modification strictly to safe writable user directories */
    if (strncmp(path, "/userdisk/", 10) == 0 && path[10] != '\0') {
        return true;
    }
    if (strncmp(path, "/userdata/", 10) == 0 && path[10] != '\0') {
        return !is_protected_userdata_path(path);
    }
    if (strncmp(path, "/tmp/", 5) == 0 && path[5] != '\0') {
        return true;
    }
    return false;
}

bool a7_files_is_writable_dir(const char *dir_path) {
    if (!dir_path || dir_path[0] != '/' || files_path_has_dotdot(dir_path)) {
        return false;
    }
    if (strcmp(dir_path, "/userdisk") == 0 || strncmp(dir_path, "/userdisk/", 10) == 0) {
        return true;
    }
    if (strcmp(dir_path, "/userdata") == 0 || strncmp(dir_path, "/userdata/", 10) == 0) {
        return !is_protected_userdata_path(dir_path);
    }
    if (strcmp(dir_path, "/tmp") == 0 || strncmp(dir_path, "/tmp/", 5) == 0) {
        return true;
    }
    return false;
}

bool a7_files_is_valid_name(const char *name) {
    if (!name || name[0] == '\0') {
        return false;
    }
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        return false;
    }
    size_t len = 0;
    for (const char *p = name; *p != '\0'; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '/' || c < 0x20u || c == 0x7Fu) {
            return false;
        }
        len++;
        if (len >= 120u) {
            return false;
        }
    }
    return true;
}

static bool has_ext_icase(const char *name, const char *ext) {
    if (!name || !ext) return false;
    size_t nlen = strlen(name);
    size_t elen = strlen(ext);
    if (nlen <= elen) return false;
    return cmp_str_icase(name + nlen - elen, ext) == 0;
}

bool a7_files_is_pnm_name(const char *name) {
    return has_ext_icase(name, ".ppm") || has_ext_icase(name, ".pgm");
}

bool a7_files_is_image_name(const char *name) {
    return a7_files_is_pnm_name(name) ||
           has_ext_icase(name, ".bmp") ||
           has_ext_icase(name, ".png") ||
           has_ext_icase(name, ".jpg") ||
           has_ext_icase(name, ".jpeg");
}

bool a7_files_is_audio_name(const char *name) {
    return has_ext_icase(name, ".wav");
}

bool a7_files_is_text_name(const char *name) {
    static const char *const exts[] = {
        ".txt", ".log", ".conf", ".cfg", ".ini", ".json",
        ".sh", ".md", ".c", ".h", ".py", ".csv", ".xml", ".yml", ".yaml"
    };
    for (size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); i++) {
        if (has_ext_icase(name, exts[i])) {
            return true;
        }
    }
    return false;
}

bool a7_files_create_file(const char *dir_path, const char *name, char *out_path, size_t out_sz) {
    if (!a7_files_is_writable_dir(dir_path) || !a7_files_is_valid_name(name)) {
        return false;
    }
    char full[384];
    a7_files_join_path(dir_path, name, full, sizeof(full));
    if (!a7_files_is_deletable_path(full)) {
        return false;
    }
    int fd = open(full, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) {
        return false;
    }
    close(fd);
    if (out_path && out_sz > 0) {
        snprintf(out_path, out_sz, "%s", full);
    }
    return true;
}

bool a7_files_create_dir(const char *dir_path, const char *name, char *out_path, size_t out_sz) {
    if (!a7_files_is_writable_dir(dir_path) || !a7_files_is_valid_name(name)) {
        return false;
    }
    char full[384];
    a7_files_join_path(dir_path, name, full, sizeof(full));
    if (!a7_files_is_deletable_path(full)) {
        return false;
    }
    if (mkdir(full, 0755) != 0) {
        return false;
    }
    if (out_path && out_sz > 0) {
        snprintf(out_path, out_sz, "%s", full);
    }
    return true;
}

bool a7_files_rename(const char *old_path, const char *new_name, char *out_path, size_t out_sz) {
    if (!a7_files_is_deletable_path(old_path) || !a7_files_is_valid_name(new_name)) {
        return false;
    }
    char parent[320];
    a7_files_parent_dir(old_path, parent, sizeof(parent));
    char dst[384];
    a7_files_join_path(parent, new_name, dst, sizeof(dst));
    if (!a7_files_is_deletable_path(dst)) {
        return false;
    }
    if (strcmp(old_path, dst) == 0) {
        if (out_path && out_sz > 0) snprintf(out_path, out_sz, "%s", dst);
        return true;
    }
    if (access(dst, F_OK) == 0) {
        return false; /* Prevent accidental overwrite */
    }
    if (rename(old_path, dst) != 0) {
        return false;
    }
    if (out_path && out_sz > 0) {
        snprintf(out_path, out_sz, "%s", dst);
    }
    return true;
}

bool a7_files_copy_file(const char *src_path, const char *dst_dir, char *out_path, size_t out_sz) {
    if (!src_path || src_path[0] != '/' || !a7_files_is_writable_dir(dst_dir)) {
        return false;
    }
    struct stat st;
    if (stat(src_path, &st) != 0 || !S_ISREG(st.st_mode)) {
        return false;
    }
    const char *base = strrchr(src_path, '/');
    base = base ? (base + 1) : src_path;
    if (!a7_files_is_valid_name(base)) {
        return false;
    }

    char dst[384];
    a7_files_join_path(dst_dir, base, dst, sizeof(dst));
    if (strcmp(src_path, dst) == 0 || access(dst, F_OK) == 0) {
        /* Generate non-colliding copy name: stem_copy.ext or stem_copy2.ext */
        const char *dot = strrchr(base, '.');
        char stem[96];
        const char *ext = "";
        if (dot && dot != base) {
            size_t slen = (size_t)(dot - base);
            if (slen >= sizeof(stem)) slen = sizeof(stem) - 1;
            memcpy(stem, base, slen);
            stem[slen] = '\0';
            ext = dot;
        } else {
            snprintf(stem, sizeof(stem), "%s", base);
        }
        bool found_slot = false;
        for (int n = 1; n <= 99; n++) {
            char cand[128];
            if (n == 1) {
                snprintf(cand, sizeof(cand), "%s_copy%s", stem, ext);
            } else {
                snprintf(cand, sizeof(cand), "%s_copy%d%s", stem, n, ext);
            }
            a7_files_join_path(dst_dir, cand, dst, sizeof(dst));
            if (access(dst, F_OK) != 0) {
                found_slot = true;
                break;
            }
        }
        if (!found_slot) {
            return false;
        }
    }

    if (!a7_files_is_deletable_path(dst)) {
        return false;
    }

    int sfd = open(src_path, O_RDONLY | O_CLOEXEC);
    if (sfd < 0) return false;
    int dfd = open(dst, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, (st.st_mode & 0777) ? (st.st_mode & 0777) : 0644);
    if (dfd < 0) {
        close(sfd);
        return false;
    }

    uint8_t *buf = (uint8_t *)malloc(16384u);
    if (!buf) {
        close(sfd);
        close(dfd);
        (void)unlink(dst);
        return false;
    }
    bool ok = true;
    for (;;) {
        ssize_t r = read(sfd, buf, 16384u);
        if (r < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        if (r == 0) break;
        size_t off = 0;
        while (off < (size_t)r) {
            ssize_t w = write(dfd, buf + off, (size_t)r - off);
            if (w < 0) {
                if (errno == EINTR) continue;
                ok = false;
                break;
            }
            off += (size_t)w;
        }
        if (!ok) break;
    }
    free(buf);

    close(sfd);
    if (ok) (void)fsync(dfd);
    if (close(dfd) != 0) ok = false;
    if (!ok) {
        (void)unlink(dst);
        return false;
    }
    if (out_path && out_sz > 0) {
        snprintf(out_path, out_sz, "%s", dst);
    }
    return true;
}

bool a7_files_move_path(const char *src_path, const char *dst_dir, char *out_path, size_t out_sz) {
    if (!a7_files_is_deletable_path(src_path) || !a7_files_is_writable_dir(dst_dir)) {
        return false;
    }
    const char *base = strrchr(src_path, '/');
    base = base ? (base + 1) : src_path;
    if (!a7_files_is_valid_name(base)) {
        return false;
    }
    char dst[384];
    a7_files_join_path(dst_dir, base, dst, sizeof(dst));
    if (!a7_files_is_deletable_path(dst)) {
        return false;
    }
    if (strcmp(src_path, dst) == 0) {
        if (out_path && out_sz > 0) snprintf(out_path, out_sz, "%s", dst);
        return true;
    }
    if (access(dst, F_OK) == 0) {
        return false; /* Prevent accidental overwrite */
    }
    if (rename(src_path, dst) == 0) {
        if (out_path && out_sz > 0) snprintf(out_path, out_sz, "%s", dst);
        return true;
    }
    if (errno == EXDEV) {
        /* Cross-partition move for regular files: copy then unlink */
        char copied[384];
        if (a7_files_copy_file(src_path, dst_dir, copied, sizeof(copied))) {
            if (unlink(src_path) == 0) {
                if (out_path && out_sz > 0) snprintf(out_path, out_sz, "%s", copied);
                return true;
            }
            (void)unlink(copied);
        }
    }
    return false;
}

bool a7_files_delete(const char *path) {
    if (!a7_files_is_deletable_path(path)) {
        return false;
    }
    struct stat st;
    if (lstat(path, &st) != 0) {
        return false;
    }
    if (S_ISDIR(st.st_mode)) {
        return rmdir(path) == 0;
    }
    return unlink(path) == 0;
}

size_t a7_files_list(const char *dir_path, a7_file_entry_t *out, size_t cap) {
    if (!dir_path || !out || cap == 0) {
        return 0;
    }
    DIR *dp = opendir(dir_path);
    if (!dp) {
        return 0;
    }

    size_t count = 0;
    struct dirent *de = NULL;
    while ((de = readdir(dp)) != NULL && count < cap) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }
        char full[512];
        a7_files_join_path(dir_path, de->d_name, full, sizeof(full));

        struct stat lst;
        struct stat st;
        memset(&lst, 0, sizeof(lst));
        memset(&st, 0, sizeof(st));
        bool has_lstat = (lstat(full, &lst) == 0);
        bool has_stat = (stat(full, &st) == 0);

        a7_file_entry_t *e = &out[count];
        memset(e, 0, sizeof(*e));
        snprintf(e->name, sizeof(e->name), "%.*s", (int)(sizeof(e->name) - 1), de->d_name);
        e->is_symlink = has_lstat && S_ISLNK(lst.st_mode);
        if (has_stat) {
            e->is_dir = S_ISDIR(st.st_mode);
            e->size = e->is_dir ? 0u : (uint64_t)st.st_size;
            e->mtime = st.st_mtime;
        } else if (has_lstat) {
            e->is_dir = S_ISDIR(lst.st_mode);
            e->size = (uint64_t)lst.st_size;
            e->mtime = lst.st_mtime;
        }
        count++;
    }
    closedir(dp);

    if (count > 1) {
        qsort(out, count, sizeof(out[0]), cmp_entries);
    }
    return count;
}

size_t a7_files_read_text_preview(const char *path, char *out, size_t out_sz) {
    if (!path || !out || out_sz < 2) {
        return 0;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        out[0] = '\0';
        return 0;
    }
    size_t n = fread(out, 1, out_sz - 1, fp);
    fclose(fp);

    /* Sanitize non-printable bytes (keep UTF-8 high bytes, \n, \t) */
    size_t w = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)out[i];
        if (c == '\r') {
            continue;
        }
        if (c == '\n' || c == '\t' || c >= 0x20u) {
            out[w++] = (char)c;
        } else {
            out[w++] = '.';
        }
    }
    out[w] = '\0';
    return w;
}

bool a7_files_write_text(const char *path, const char *text, size_t len) {
    if (!a7_files_is_deletable_path(path) || (!text && len > 0)) {
        return false;
    }
    char tmp[400];
    int tn = snprintf(tmp, sizeof(tmp), "%s.a7tmp", path);
    if (tn <= 0 || (size_t)tn >= sizeof(tmp)) {
        return false;
    }
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        return false;
    }
    size_t written = 0;
    while (written < len) {
        ssize_t w = write(fd, text + written, len - written);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd);
            (void)unlink(tmp);
            return false;
        }
        written += (size_t)w;
    }
    (void)fsync(fd);
    if (close(fd) != 0) {
        (void)unlink(tmp);
        return false;
    }
    if (rename(tmp, path) != 0) {
        (void)unlink(tmp);
        return false;
    }
    return true;
}

/* ---------------- Image Thumbnail Decoders (PNM, BMP, PNG, JPEG) ---------------- */

static uint16_t pack_rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)(((uint16_t)(r & 0xF8u) << 8) |
                      ((uint16_t)(g & 0xFCu) << 3) |
                      ((uint16_t)(b >> 3)));
}

static void fill_thumb_bg(uint16_t *dst_rgb565, int dst_w, int dst_h) {
    uint16_t bg = pack_rgb565(0x12, 0x12, 0x14);
    for (int i = 0; i < dst_w * dst_h; i++) {
        dst_rgb565[i] = bg;
    }
}

static void compute_aspect_fit(int sw, int sh, int dst_w, int dst_h,
                               int *out_dw, int *out_dh, int *out_ox, int *out_oy) {
    int draw_w = dst_w;
    int draw_h = (int)(((int64_t)sh * dst_w) / sw);
    if (draw_h > dst_h) {
        draw_h = dst_h;
        draw_w = (int)(((int64_t)sw * dst_h) / sh);
    }
    if (draw_w < 1) draw_w = 1;
    if (draw_h < 1) draw_h = 1;
    *out_dw = draw_w;
    *out_dh = draw_h;
    *out_ox = (dst_w - draw_w) / 2;
    *out_oy = (dst_h - draw_h) / 2;
}

static void blit_packed_to_thumb(const uint8_t *raw, int sw, int sh, int bpp,
                                 bool bgr_order, bool flip_y,
                                 uint16_t *dst_rgb565, int dst_w, int dst_h) {
    fill_thumb_bg(dst_rgb565, dst_w, dst_h);
    int draw_w, draw_h, off_x, off_y;
    compute_aspect_fit(sw, sh, dst_w, dst_h, &draw_w, &draw_h, &off_x, &off_y);

    for (int dy = 0; dy < draw_h; dy++) {
        int sy = (int)(((int64_t)dy * sh) / draw_h);
        if (sy >= sh) sy = sh - 1;
        int src_row_idx = flip_y ? (sh - 1 - sy) : sy;
        uint16_t *drow = dst_rgb565 + (size_t)(off_y + dy) * (size_t)dst_w + (size_t)off_x;
        const uint8_t *srow = raw + (size_t)src_row_idx * (size_t)sw * (size_t)bpp;
        for (int dx = 0; dx < draw_w; dx++) {
            int sx = (int)(((int64_t)dx * sw) / draw_w);
            if (sx >= sw) sx = sw - 1;
            if (bpp == 1) {
                uint8_t yv = srow[sx];
                drow[dx] = pack_rgb565(yv, yv, yv);
            } else {
                const uint8_t *p = srow + (size_t)sx * (size_t)bpp;
                uint8_t r = bgr_order ? p[2] : p[0];
                uint8_t g = p[1];
                uint8_t b = bgr_order ? p[0] : p[2];
                drow[dx] = pack_rgb565(r, g, b);
            }
        }
    }
}

static bool pnm_next_token(FILE *fp, char *tok, size_t tok_sz) {
    int c;
    for (;;) {
        c = fgetc(fp);
        if (c == EOF) return false;
        if (c == '#') {
            while ((c = fgetc(fp)) != EOF && c != '\n') {}
            continue;
        }
        if (!ascii_isspace(c)) break;
    }
    size_t len = 0;
    while (c != EOF && !ascii_isspace(c)) {
        if (c == '#') {
            while ((c = fgetc(fp)) != EOF && c != '\n') {}
            break;
        }
        if (len + 1 < tok_sz) {
            tok[len++] = (char)c;
        }
        c = fgetc(fp);
    }
    tok[len] = '\0';
    return len > 0;
}

bool a7_files_load_pnm_thumb(const char *path,
                             uint16_t *dst_rgb565, int dst_w, int dst_h,
                             int *out_src_w, int *out_src_h) {
    if (!path || !dst_rgb565 || dst_w <= 0 || dst_h <= 0) {
        return false;
    }

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return false;
    }

    char magic[16], w_tok[32], h_tok[32], max_tok[32];
    if (!pnm_next_token(fp, magic, sizeof(magic)) ||
        !pnm_next_token(fp, w_tok, sizeof(w_tok)) ||
        !pnm_next_token(fp, h_tok, sizeof(h_tok)) ||
        !pnm_next_token(fp, max_tok, sizeof(max_tok))) {
        fclose(fp);
        return false;
    }

    int bpp = 0;
    if (strcmp(magic, "P5") == 0) {
        bpp = 1;
    } else if (strcmp(magic, "P6") == 0) {
        bpp = 3;
    } else {
        fclose(fp);
        return false;
    }

    int sw = atoi(w_tok);
    int sh = atoi(h_tok);
    int maxv = atoi(max_tok);
    if (sw <= 0 || sh <= 0 || sw > 2048 || sh > 2048 ||
        (uint64_t)sw * (uint64_t)sh > 2000000ULL || maxv <= 0 || maxv > 255) {
        fclose(fp);
        return false;
    }

    size_t img_bytes = (size_t)sw * (size_t)sh * (size_t)bpp;
    uint8_t *raw = (uint8_t *)malloc(img_bytes);
    if (!raw) {
        fclose(fp);
        return false;
    }
    size_t got = fread(raw, 1, img_bytes, fp);
    fclose(fp);
    if (got < img_bytes) {
        free(raw);
        return false;
    }

    blit_packed_to_thumb(raw, sw, sh, bpp, false, false, dst_rgb565, dst_w, dst_h);
    free(raw);
    if (out_src_w) *out_src_w = sw;
    if (out_src_h) *out_src_h = sh;
    return true;
}

static uint16_t bmp_le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t bmp_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool load_bmp_thumb(const char *path,
                           uint16_t *dst_rgb565, int dst_w, int dst_h,
                           int *out_src_w, int *out_src_h) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    uint8_t hdr[54];
    if (fread(hdr, 1, sizeof(hdr), fp) != sizeof(hdr) || hdr[0] != 'B' || hdr[1] != 'M') {
        fclose(fp);
        return false;
    }
    uint32_t data_off = bmp_le32(hdr + 10);
    int32_t w = (int32_t)bmp_le32(hdr + 18);
    int32_t h_raw = (int32_t)bmp_le32(hdr + 22);
    uint16_t bpp_bits = bmp_le16(hdr + 28);
    uint32_t comp = bmp_le32(hdr + 30);
    if (h_raw == 0 || h_raw == INT32_MIN || data_off < 54u || data_off > 0x10000000u) {
        fclose(fp);
        return false;
    }
    bool bottom_up = (h_raw > 0);
    int32_t h = bottom_up ? h_raw : -h_raw;

    if (w <= 0 || h <= 0 || w > 2048 || h > 2048 ||
        (uint64_t)w * (uint64_t)h > 2000000ULL ||
        (bpp_bits != 24 && bpp_bits != 32) || comp != 0) {
        fclose(fp);
        return false;
    }

    int bpp = bpp_bits / 8;
    size_t row_stride = ((size_t)w * (size_t)bpp + 3u) & ~3u;
    uint8_t *row = (uint8_t *)malloc(row_stride);
    uint8_t *raw = (uint8_t *)malloc((size_t)w * (size_t)h * (size_t)bpp);
    if (!row || !raw) {
        free(row);
        free(raw);
        fclose(fp);
        return false;
    }

    if (fseek(fp, (long)data_off, SEEK_SET) != 0) {
        free(row);
        free(raw);
        fclose(fp);
        return false;
    }

    for (int32_t y = 0; y < h; y++) {
        if (fread(row, 1, row_stride, fp) != row_stride) {
            free(row);
            free(raw);
            fclose(fp);
            return false;
        }
        memcpy(raw + (size_t)y * (size_t)w * (size_t)bpp, row, (size_t)w * (size_t)bpp);
    }
    free(row);
    fclose(fp);

    blit_packed_to_thumb(raw, (int)w, (int)h, bpp, true, bottom_up, dst_rgb565, dst_w, dst_h);
    free(raw);
    if (out_src_w) *out_src_w = (int)w;
    if (out_src_h) *out_src_h = (int)h;
    return true;
}

#if defined(LV_CONF_INCLUDE_SIMPLE) && defined(LV_USE_LODEPNG) && LV_USE_LODEPNG
static bool load_png_thumb(const char *path,
                           uint16_t *dst_rgb565, int dst_w, int dst_h,
                           int *out_src_w, int *out_src_h) {
    struct stat st;
    if (stat(path, &st) != 0 || st.st_size <= 0 || st.st_size > 2 * 1024 * 1024) {
        return false;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    size_t sz = (size_t)st.st_size;
    uint8_t *fbuf = (uint8_t *)malloc(sz);
    if (!fbuf) {
        fclose(fp);
        return false;
    }
    size_t got = fread(fbuf, 1, sz, fp);
    fclose(fp);
    if (got != sz || sz < 24u) {
        free(fbuf);
        return false;
    }

    /* Guard 90 MiB RAM: validate PNG signature + IHDR dimensions before full RGBA decode */
    static const uint8_t k_png_sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (memcmp(fbuf, k_png_sig, 8) != 0 || memcmp(fbuf + 12, "IHDR", 4) != 0) {
        free(fbuf);
        return false;
    }
    uint32_t ihdr_w = ((uint32_t)fbuf[16] << 24) | ((uint32_t)fbuf[17] << 16) |
                      ((uint32_t)fbuf[18] << 8)  | (uint32_t)fbuf[19];
    uint32_t ihdr_h = ((uint32_t)fbuf[20] << 24) | ((uint32_t)fbuf[21] << 16) |
                      ((uint32_t)fbuf[22] << 8)  | (uint32_t)fbuf[23];
    if (ihdr_w == 0 || ihdr_h == 0 || ihdr_w > 2400u || ihdr_h > 2400u ||
        (uint64_t)ihdr_w * (uint64_t)ihdr_h > 2000000ULL) {
        free(fbuf);
        return false;
    }

    unsigned pw = 0, ph = 0;
    lv_draw_buf_t *decoded = NULL;
    unsigned err = lodepng_decode32((unsigned char **)&decoded, &pw, &ph, fbuf, sz);
    free(fbuf);
    if (err != 0 || !decoded || pw == 0 || ph == 0) {
        if (decoded) lv_draw_buf_destroy(decoded);
        return false;
    }

    blit_packed_to_thumb(decoded->data, (int)pw, (int)ph, 4, false, false,
                         dst_rgb565, dst_w, dst_h);
    lv_draw_buf_destroy(decoded);
    if (out_src_w) *out_src_w = (int)pw;
    if (out_src_h) *out_src_h = (int)ph;
    return true;
}
#endif

#if defined(LV_CONF_INCLUDE_SIMPLE) && defined(LV_USE_TJPGD) && LV_USE_TJPGD
typedef struct {
    FILE     *fp;
    uint16_t *dst;
    int       dst_w;
    int       dst_h;
    int       src_w;
    int       src_h;
    int       draw_w;
    int       draw_h;
    int       off_x;
    int       off_y;
} jpg_stream_ctx_t;

static size_t jpg_in_cb(JDEC *jd, uint8_t *buff, size_t nbyte) {
    jpg_stream_ctx_t *ctx = (jpg_stream_ctx_t *)jd->device;
    if (buff) {
        return fread(buff, 1, nbyte, ctx->fp);
    }
    return (fseek(ctx->fp, (long)nbyte, SEEK_CUR) == 0) ? nbyte : 0;
}

static int jpg_out_cb(JDEC *jd, void *bitmap, JRECT *rect) {
    jpg_stream_ctx_t *ctx = (jpg_stream_ctx_t *)jd->device;
    const uint8_t *src = (const uint8_t *)bitmap;
    int bw = (int)rect->right - (int)rect->left + 1;

    int dy0 = (int)(((int64_t)rect->top * ctx->draw_h) / ctx->src_h);
    int dy1 = (int)(((int64_t)(rect->bottom + 1) * ctx->draw_h + ctx->src_h - 1) / ctx->src_h);
    if (dy0 < 0) dy0 = 0;
    if (dy1 > ctx->draw_h) dy1 = ctx->draw_h;

    int dx0 = (int)(((int64_t)rect->left * ctx->draw_w) / ctx->src_w);
    int dx1 = (int)(((int64_t)(rect->right + 1) * ctx->draw_w + ctx->src_w - 1) / ctx->src_w);
    if (dx0 < 0) dx0 = 0;
    if (dx1 > ctx->draw_w) dx1 = ctx->draw_w;

    for (int dy = dy0; dy < dy1; dy++) {
        int sy = (int)(((int64_t)dy * ctx->src_h) / ctx->draw_h);
        if (sy < (int)rect->top || sy > (int)rect->bottom) continue;
        int ly = sy - (int)rect->top;
        uint16_t *drow = ctx->dst + (size_t)(ctx->off_y + dy) * (size_t)ctx->dst_w + (size_t)ctx->off_x;
        for (int dx = dx0; dx < dx1; dx++) {
            int sx = (int)(((int64_t)dx * ctx->src_w) / ctx->draw_w);
            if (sx < (int)rect->left || sx > (int)rect->right) continue;
            int lx = sx - (int)rect->left;
            const uint8_t *p = src + ((size_t)ly * (size_t)bw + (size_t)lx) * 3u;
            drow[dx] = pack_rgb565(p[0], p[1], p[2]);
        }
    }
    return 1;
}

static bool load_jpg_thumb(const char *path,
                           uint16_t *dst_rgb565, int dst_w, int dst_h,
                           int *out_src_w, int *out_src_h) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;

    void *work = malloc(8192);
    if (!work) {
        fclose(fp);
        return false;
    }

    jpg_stream_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.fp = fp;
    ctx.dst = dst_rgb565;
    ctx.dst_w = dst_w;
    ctx.dst_h = dst_h;

    JDEC jdec;
    if (jd_prepare(&jdec, jpg_in_cb, work, 8192, &ctx) != JDR_OK ||
        jdec.width == 0 || jdec.height == 0) {
        free(work);
        fclose(fp);
        return false;
    }

    ctx.src_w = (int)jdec.width;
    ctx.src_h = (int)jdec.height;
    fill_thumb_bg(dst_rgb565, dst_w, dst_h);
    compute_aspect_fit(ctx.src_w, ctx.src_h, dst_w, dst_h,
                       &ctx.draw_w, &ctx.draw_h, &ctx.off_x, &ctx.off_y);

    bool ok = (jd_decomp(&jdec, jpg_out_cb, 0) == JDR_OK);
    free(work);
    fclose(fp);
    if (ok) {
        if (out_src_w) *out_src_w = ctx.src_w;
        if (out_src_h) *out_src_h = ctx.src_h;
    }
    return ok;
}
#endif

bool a7_files_load_image_thumb(const char *path,
                               uint16_t *dst_rgb565, int dst_w, int dst_h,
                               int *out_src_w, int *out_src_h) {
    if (!path || !dst_rgb565 || dst_w <= 0 || dst_h <= 0) {
        return false;
    }
    if (a7_files_is_pnm_name(path)) {
        return a7_files_load_pnm_thumb(path, dst_rgb565, dst_w, dst_h, out_src_w, out_src_h);
    }
    if (has_ext_icase(path, ".bmp")) {
        return load_bmp_thumb(path, dst_rgb565, dst_w, dst_h, out_src_w, out_src_h);
    }
#if defined(LV_CONF_INCLUDE_SIMPLE) && defined(LV_USE_LODEPNG) && LV_USE_LODEPNG
    if (has_ext_icase(path, ".png")) {
        return load_png_thumb(path, dst_rgb565, dst_w, dst_h, out_src_w, out_src_h);
    }
#endif
#if defined(LV_CONF_INCLUDE_SIMPLE) && defined(LV_USE_TJPGD) && LV_USE_TJPGD
    if (has_ext_icase(path, ".jpg") || has_ext_icase(path, ".jpeg")) {
        return load_jpg_thumb(path, dst_rgb565, dst_w, dst_h, out_src_w, out_src_h);
    }
#endif
    return false;
}
