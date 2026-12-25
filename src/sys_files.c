#include "sys_files.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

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

bool a7_files_is_deletable_path(const char *path) {
    if (!path || path[0] != '/') {
        return false;
    }
    if (strstr(path, "..") != NULL) {
        return false;
    }
    /* Restrict in-UI deletion strictly to safe writable user directories */
    if (strncmp(path, "/userdisk/", 10) == 0 && path[10] != '\0') {
        return true;
    }
    if (strncmp(path, "/userdata/a7os/", 15) == 0 && path[15] != '\0') {
        return true;
    }
    if (strncmp(path, "/tmp/", 5) == 0 && path[5] != '\0') {
        return true;
    }
    return false;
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

static uint16_t pack_rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)(((uint16_t)(r & 0xF8u) << 8) |
                      ((uint16_t)(g & 0xFCu) << 3) |
                      ((uint16_t)(b >> 3)));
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
    if (sw <= 0 || sh <= 0 || sw > 2048 || sh > 2048 || maxv <= 0 || maxv > 255) {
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

    /* Dark surface background (#121214 -> RGB565 0x1082) */
    uint16_t bg = pack_rgb565(0x12, 0x12, 0x14);
    for (int i = 0; i < dst_w * dst_h; i++) {
        dst_rgb565[i] = bg;
    }

    /* Aspect-preserving fit inside dst_w x dst_h */
    int draw_w = dst_w;
    int draw_h = (int)(((int64_t)sh * dst_w) / sw);
    if (draw_h > dst_h) {
        draw_h = dst_h;
        draw_w = (int)(((int64_t)sw * dst_h) / sh);
    }
    if (draw_w < 1) draw_w = 1;
    if (draw_h < 1) draw_h = 1;
    int off_x = (dst_w - draw_w) / 2;
    int off_y = (dst_h - draw_h) / 2;

    for (int dy = 0; dy < draw_h; dy++) {
        int sy = (int)(((int64_t)dy * sh) / draw_h);
        if (sy >= sh) sy = sh - 1;
        uint16_t *drow = dst_rgb565 + (size_t)(off_y + dy) * (size_t)dst_w + (size_t)off_x;
        const uint8_t *srow = raw + (size_t)sy * (size_t)sw * (size_t)bpp;
        for (int dx = 0; dx < draw_w; dx++) {
            int sx = (int)(((int64_t)dx * sw) / draw_w);
            if (sx >= sw) sx = sw - 1;
            if (bpp == 1) {
                uint8_t yv = srow[sx];
                drow[dx] = pack_rgb565(yv, yv, yv);
            } else {
                const uint8_t *p = srow + (size_t)sx * 3u;
                drow[dx] = pack_rgb565(p[0], p[1], p[2]);
            }
        }
    }

    free(raw);
    if (out_src_w) *out_src_w = sw;
    if (out_src_h) *out_src_h = sh;
    return true;
}
