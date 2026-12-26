#ifndef A7_SYS_FILES_H
#define A7_SYS_FILES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

#define A7_FILES_MAX_ENTRIES 160

typedef struct {
    char     name[128];
    bool     is_dir;
    bool     is_symlink;
    uint64_t size;
    time_t   mtime;
} a7_file_entry_t;

size_t a7_files_list(const char *dir_path, a7_file_entry_t *out, size_t cap);
void   a7_files_parent_dir(const char *path, char *out, size_t out_sz);
void   a7_files_join_path(const char *dir, const char *name, char *out, size_t out_sz);
void   a7_files_format_size(uint64_t bytes, char *out, size_t out_sz);
void   a7_files_format_mode(mode_t mode, char out[12]);

/* Safety & classification helpers */
bool   a7_files_is_deletable_path(const char *path);
bool   a7_files_is_writable_dir(const char *dir_path);
bool   a7_files_is_valid_name(const char *name);

bool   a7_files_is_pnm_name(const char *name);
bool   a7_files_is_image_name(const char *name);
bool   a7_files_is_audio_name(const char *name);
bool   a7_files_is_text_name(const char *name);

/* File CRUD (strictly bounded to safe writable user paths) */
bool   a7_files_create_file(const char *dir_path, const char *name, char *out_path, size_t out_sz);
bool   a7_files_create_dir(const char *dir_path, const char *name, char *out_path, size_t out_sz);
bool   a7_files_rename(const char *old_path, const char *new_name, char *out_path, size_t out_sz);
bool   a7_files_copy_file(const char *src_path, const char *dst_dir, char *out_path, size_t out_sz);
bool   a7_files_move_path(const char *src_path, const char *dst_dir, char *out_path, size_t out_sz);
bool   a7_files_delete(const char *path);

size_t a7_files_read_text_preview(const char *path, char *out, size_t out_sz);
bool   a7_files_write_text(const char *path, const char *text, size_t len);

/* Load binary PGM (P5) or PPM (P6) and aspect-fit into dst_rgb565 (dst_w x dst_h). */
bool   a7_files_load_pnm_thumb(const char *path,
                               uint16_t *dst_rgb565, int dst_w, int dst_h,
                               int *out_src_w, int *out_src_h);

/* Unified image thumbnail loader: PPM/PGM/BMP/PNG/JPG -> aspect-fit RGB565 */
bool   a7_files_load_image_thumb(const char *path,
                                 uint16_t *dst_rgb565, int dst_w, int dst_h,
                                 int *out_src_w, int *out_src_h);

#endif /* A7_SYS_FILES_H */
