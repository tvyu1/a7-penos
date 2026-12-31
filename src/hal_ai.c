/*
 * A7-PenOS Standard OpenAI-Compatible AI Transport, Image Prep, Multi-Turn Chat & Study Bridge
 *
 * Security & Embedded RAM Discipline:
 *  - Uses /usr/bin/curl via fork+execv (zero shell invocation) with a 0600 temp curl config
 *    file (-K) so Authorization Bearer tokens and proxy credentials never appear in ps / cmdline.
 *  - Supports real-time SSE streaming (-N --no-buffer) with instant SIGTERM cancellation.
 *  - Automatically decodes/downscales large 8-bit grayscale scan PNGs & PGMs and re-encodes
 *    with libz.so.1 (loaded via dlopen) before Base64 embedding into Vision image_url payloads.
 */
#include "a7os/ai.h"
#include "a7os/scan_session.h"
#include "sys_ipc_parse.h"

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define A7_CA_CERT_PATH       "/etc/ssl/certs/ca-certificates.crt"
#define A7_HTTP_MARKER        "__A7_HTTP_CODE__:"
#define A7_AI_MAX_RAW_IMG_SZ  (4u * 1024u * 1024u) /* 4 MiB hard cap for raw image read */
#define A7_AI_IMG_CACHE_DIR   "/tmp/a7_ai_imgcache"
#define A7_AI_IMG_CACHE_MAX   8u

static bool read_file_bytes(const char *path, size_t max_bytes, uint8_t **out_buf, size_t *out_len);

static uint64_t ai_fnv1a64(const void *data, size_t n) {
    uint64_t h = 14695981039346656037ULL;
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < n; i++) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static bool build_img_cache_path(const char *path, uint32_t max_dim,
                                 char *out_path, size_t out_sz) {
    struct stat st;
    if (stat(path, &st) != 0 || st.st_size <= 0) return false;
    char key[384];
    int kn = snprintf(key, sizeof(key), "%s|%lld|%lld|%u",
                      path, (long long)st.st_mtime, (long long)st.st_size, (unsigned)max_dim);
    if (kn <= 0 || (size_t)kn >= sizeof(key)) return false;
    uint64_t h = ai_fnv1a64(key, (size_t)kn);
    int pn = snprintf(out_path, out_sz, "%s/%016llx.uri",
                      A7_AI_IMG_CACHE_DIR, (unsigned long long)h);
    return pn > 0 && (size_t)pn < out_sz;
}

static void prune_img_cache_dir(void) {
    DIR *dp = opendir(A7_AI_IMG_CACHE_DIR);
    if (!dp) return;
    char oldest[160] = {0};
    time_t oldest_m = (time_t)0x7FFFFFFF;
    size_t count = 0;
    struct dirent *ent;
    while ((ent = readdir(dp)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        size_t nl = strlen(ent->d_name);
        if (nl < 5u || strcmp(ent->d_name + nl - 4u, ".uri") != 0) continue;
        char fp[160];
        if (snprintf(fp, sizeof(fp), "%s/%s", A7_AI_IMG_CACHE_DIR, ent->d_name) >= (int)sizeof(fp)) continue;
        struct stat st;
        if (stat(fp, &st) == 0) {
            count++;
            if (st.st_mtime <= oldest_m) {
                oldest_m = st.st_mtime;
                snprintf(oldest, sizeof(oldest), "%s", fp);
            }
        }
    }
    closedir(dp);
    if (count > A7_AI_IMG_CACHE_MAX && oldest[0]) {
        (void)unlink(oldest);
    }
}

static char *read_img_cache_uri(const char *cache_path) {
    uint8_t *buf = NULL;
    size_t len = 0;
    if (!read_file_bytes(cache_path, 6u * 1024u * 1024u, &buf, &len)) return NULL;
    if (len < 16u || memcmp(buf, "data:image/", 11u) != 0) {
        free(buf);
        return NULL;
    }
    char *s = (char *)realloc(buf, len + 1u);
    if (!s) {
        free(buf);
        return NULL;
    }
    s[len] = '\0';
    return s;
}

static void save_img_cache_uri(const char *cache_path, const char *uri, size_t len) {
    if (!cache_path || !cache_path[0] || !uri || len == 0) return;
    (void)mkdir(A7_AI_IMG_CACHE_DIR, 0700);
    char tmp[160];
    int tn = snprintf(tmp, sizeof(tmp), "%s.tmp.%d", cache_path, (int)getpid());
    if (tn <= 0 || (size_t)tn >= sizeof(tmp)) return;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return;
    size_t written = 0;
    bool ok = true;
    while (written < len) {
        ssize_t n = write(fd, uri + written, len - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        written += (size_t)n;
    }
    if (close(fd) != 0) ok = false;
    if (!ok || rename(tmp, cache_path) != 0) {
        (void)unlink(tmp);
    } else {
        prune_img_cache_dir();
    }
}

static uint64_t ai_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

/* ---------------- Config File Persistence ---------------- */

bool a7_ai_config_load(const char *path, a7_ai_config_t *out) {
    if (!out) return false;
    a7_ai_config_defaults(out);
    const char *p = (path && path[0]) ? path : A7OS_AI_CONF_PATH;
    FILE *fp = fopen(p, "rb");
    if (!fp) return false;
    char *buf = (char *)malloc(4096u);
    if (!buf) {
        fclose(fp);
        return false;
    }
    size_t n = fread(buf, 1, 4095u, fp);
    fclose(fp);
    buf[n] = '\0';
    bool ok = a7_ai_config_parse(buf, out);
    free(buf);
    return ok;
}

bool a7_ai_config_save(const char *path, const a7_ai_config_t *cfg) {
    if (!cfg) return false;
    const char *p = (path && path[0]) ? path : A7OS_AI_CONF_PATH;
    (void)mkdir("/userdata/a7os", 0755);
    char tmp_path[288];
    int tn = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", p);
    if (tn <= 0 || (size_t)tn >= sizeof(tmp_path)) return false;
    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    FILE *fp = fdopen(fd, "wb");
    if (!fp) {
        close(fd);
        (void)unlink(tmp_path);
        return false;
    }
    fprintf(fp,
            "# A7-PenOS Standard OpenAI-Compatible AI Configuration\n"
            "# Presets for base_url:\n"
            "#   OpenAI      : https://api.openai.com/v1\n"
            "#   DeepSeek    : https://api.deepseek.com/v1\n"
            "#   Qwen/Aliyun : https://dashscope.aliyuncs.com/compatible-mode/v1\n"
            "#   SiliconFlow : https://api.siliconflow.cn/v1\n"
            "#   Gemini      : https://generativelanguage.googleapis.com/v1beta/openai\n"
            "#   Ollama LAN  : http://192.168.1.10:11434/v1\n"
            "base_url=%s\n"
            "api_key=%s\n"
            "model=%s\n"
            "# Optional VLM model for scan-image / geometry questions (defaults to model if empty)\n"
            "vision_model=%s\n"
            "tts_model=%s\n"
            "tts_voice=%s\n"
            "system_prompt=%s\n"
            "temperature=%.3g\n"
            "max_tokens=%d\n"
            "stream=%d\n"
            "timeout_sec=%d\n"
            "connect_timeout_sec=%d\n"
            "insecure_tls=%d\n"
            "proxy=%s\n"
            "extra_header=%s\n"
            "reasoning_effort=%s\n"
            "web_search=%d\n"
            "web_fetch=%d\n"
            "cloud_ocr=%d\n"
            "cloud_asr=%d\n",
            cfg->base_url,
            cfg->api_key,
            cfg->model,
            cfg->vision_model,
            cfg->tts_model[0] ? cfg->tts_model : "tts-1",
            cfg->tts_voice[0] ? cfg->tts_voice : "alloy",
            cfg->system_prompt,
            (double)cfg->temperature,
            cfg->max_tokens,
            cfg->stream ? 1 : 0,
            cfg->timeout_sec > 0 ? cfg->timeout_sec : 45,
            cfg->connect_timeout_sec > 0 ? cfg->connect_timeout_sec : 10,
            cfg->insecure_tls ? 1 : 0,
            cfg->proxy,
            cfg->extra_header,
            cfg->reasoning_effort,
            cfg->web_search ? 1 : 0,
            cfg->web_fetch ? 1 : 0,
            cfg->cloud_ocr ? 1 : 0,
            cfg->cloud_asr ? 1 : 0);
    bool ok = (fflush(fp) == 0);
    if (ok) (void)fsync(fileno(fp));
    if (fclose(fp) != 0) ok = false;
    if (!ok || rename(tmp_path, p) != 0) {
        (void)unlink(tmp_path);
        return false;
    }
    return true;
}

bool a7_ai_config_ensure_template(const char *path) {
    const char *p = (path && path[0]) ? path : A7OS_AI_CONF_PATH;
    if (access(p, F_OK) == 0) return true;
    a7_ai_config_t def;
    a7_ai_config_defaults(&def);
    return a7_ai_config_save(p, &def);
}

/* ---------------- Optional libz.so.1 PNG Compress / Downscale for Vision ---------------- */

typedef int (*zlib_compress2_fn)(unsigned char *dest, unsigned long *destLen,
                                 const unsigned char *source, unsigned long sourceLen, int level);
typedef int (*zlib_uncompress_fn)(unsigned char *dest, unsigned long *destLen,
                                  const unsigned char *source, unsigned long sourceLen);

static pthread_once_t g_ai_zlib_once = PTHREAD_ONCE_INIT;
static zlib_compress2_fn g_ai_z_comp = NULL;
static zlib_uncompress_fn g_ai_z_uncomp = NULL;

static void init_ai_zlib_syms(void) {
    void *h = dlopen("libz.so.1", RTLD_LAZY);
    if (!h) h = dlopen("/usr/lib/libz.so.1", RTLD_LAZY);
    if (h) {
        g_ai_z_comp = (zlib_compress2_fn)dlsym(h, "compress2");
        g_ai_z_uncomp = (zlib_uncompress_fn)dlsym(h, "uncompress");
    }
}

static bool load_zlib_syms(zlib_compress2_fn *out_comp, zlib_uncompress_fn *out_uncomp) {
    (void)pthread_once(&g_ai_zlib_once, init_ai_zlib_syms);
    if (out_comp) *out_comp = g_ai_z_comp;
    if (out_uncomp) *out_uncomp = g_ai_z_uncomp;
    return g_ai_z_comp != NULL && g_ai_z_uncomp != NULL;
}

static uint32_t read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void write_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static uint32_t png_crc32(const uint8_t *type4, const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < 4; i++) {
        crc ^= type4[i];
        for (int b = 0; b < 8; b++) crc = (crc & 1u) ? (0xEDB88320u ^ (crc >> 1)) : (crc >> 1);
    }
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) crc = (crc & 1u) ? (0xEDB88320u ^ (crc >> 1)) : (crc >> 1);
    }
    return crc ^ 0xFFFFFFFFu;
}

static int paeth_pred(int a, int b, int c) {
    int p = a + b - c;
    int pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

/* Decode 8-bit grayscale (color_type=0) PNG into raw Y8 pixels using libz.so.1 */
static bool decode_gray_png(const uint8_t *png, size_t len,
                            uint8_t **out_y8, uint32_t *out_w, uint32_t *out_h) {
    zlib_uncompress_fn z_uncomp = NULL;
    if (!load_zlib_syms(NULL, &z_uncomp) || len < 33u) return false;
    static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (memcmp(png, sig, 8) != 0) return false;

    uint32_t w = 0, h = 0;
    uint8_t depth = 0, ctype = 0, interlace = 0;
    uint8_t *idat = NULL;
    size_t idat_len = 0, idat_cap = 0;

    size_t off = 8u;
    while (off + 12u <= len) {
        uint32_t clen = read_be32(png + off);
        const uint8_t *ctype_p = png + off + 4u;
        const uint8_t *cdata = png + off + 8u;
        if (clen > len - off - 12u) break;

        if (memcmp(ctype_p, "IHDR", 4) == 0 && clen >= 13u) {
            w = read_be32(cdata);
            h = read_be32(cdata + 4);
            depth = cdata[8];
            ctype = cdata[9];
            interlace = cdata[12];
            if (depth != 8u || ctype != 0u || interlace != 0u ||
                w == 0 || h == 0 || w > 6000u || h > 6000u) {
                free(idat);
                return false;
            }
        } else if (memcmp(ctype_p, "IDAT", 4) == 0 && clen > 0) {
            if (idat_len + clen > idat_cap) {
                size_t ncap = idat_cap ? idat_cap * 2u : (clen + 4096u);
                while (ncap < idat_len + clen) ncap *= 2u;
                if (ncap > 24u * 1024u * 1024u) { free(idat); return false; }
                uint8_t *nb = (uint8_t *)realloc(idat, ncap);
                if (!nb) { free(idat); return false; }
                idat = nb;
                idat_cap = ncap;
            }
            memcpy(idat + idat_len, cdata, clen);
            idat_len += clen;
        } else if (memcmp(ctype_p, "IEND", 4) == 0) {
            break;
        }
        off += 12u + clen;
    }

    if (w == 0 || h == 0 || !idat || idat_len == 0) {
        free(idat);
        return false;
    }

    size_t raw_sz = (size_t)h * ((size_t)w + 1u);
    uint8_t *raw = (uint8_t *)malloc(raw_sz);
    if (!raw) { free(idat); return false; }
    unsigned long dest_len = (unsigned long)raw_sz;
    int rc = z_uncomp(raw, &dest_len, idat, (unsigned long)idat_len);
    free(idat);
    if (rc != 0 || dest_len < raw_sz) {
        free(raw);
        return false;
    }

    uint8_t *y8 = (uint8_t *)malloc((size_t)w * (size_t)h);
    if (!y8) { free(raw); return false; }

    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *sr = raw + (size_t)y * ((size_t)w + 1u);
        uint8_t filt = sr[0];
        uint8_t *dr = y8 + (size_t)y * (size_t)w;
        const uint8_t *pr = (y > 0) ? (y8 + (size_t)(y - 1u) * (size_t)w) : NULL;
        for (uint32_t x = 0; x < w; x++) {
            int v = sr[x + 1u];
            int a = (x > 0) ? dr[x - 1u] : 0;
            int b = pr ? pr[x] : 0;
            int c = (x > 0 && pr) ? pr[x - 1u] : 0;
            switch (filt) {
            case 0: dr[x] = (uint8_t)v; break;
            case 1: dr[x] = (uint8_t)((v + a) & 0xFF); break;
            case 2: dr[x] = (uint8_t)((v + b) & 0xFF); break;
            case 3: dr[x] = (uint8_t)((v + ((a + b) >> 1)) & 0xFF); break;
            case 4: dr[x] = (uint8_t)((v + paeth_pred(a, b, c)) & 0xFF); break;
            default: free(raw); free(y8); return false;
            }
        }
    }
    free(raw);
    *out_y8 = y8;
    *out_w = w;
    *out_h = h;
    return true;
}

/* Encode Y8 pixels into compact zlib-deflated 8-bit grayscale PNG in memory */
static bool encode_gray_png_zlib(const uint8_t *y8, uint32_t w, uint32_t h,
                                 uint8_t **out_png, size_t *out_len) {
    zlib_compress2_fn z_comp = NULL;
    if (!load_zlib_syms(&z_comp, NULL) || !y8 || w == 0 || h == 0) return false;

    size_t raw_sz = (size_t)h * ((size_t)w + 1u);
    uint8_t *raw = (uint8_t *)malloc(raw_sz);
    if (!raw) return false;
    for (uint32_t y = 0; y < h; y++) {
        uint8_t *dr = raw + (size_t)y * ((size_t)w + 1u);
        const uint8_t *sr = y8 + (size_t)y * (size_t)w;
        /* Sub filter (type 1) significantly improves compression on text scans */
        dr[0] = 1u;
        dr[1] = sr[0];
        for (uint32_t x = 1u; x < w; x++) {
            dr[x + 1u] = (uint8_t)(sr[x] - sr[x - 1u]);
        }
    }

    unsigned long zcap = (unsigned long)(raw_sz + (raw_sz >> 9) + 64u);
    uint8_t *zbuf = (uint8_t *)malloc((size_t)zcap);
    if (!zbuf) { free(raw); return false; }
    int rc = z_comp(zbuf, &zcap, raw, (unsigned long)raw_sz, 6);
    free(raw);
    if (rc != 0) { free(zbuf); return false; }

    /* Signature(8) + IHDR(25) + IDAT(12+zcap) + IEND(12) */
    size_t total = 8u + 25u + 12u + (size_t)zcap + 12u;
    uint8_t *png = (uint8_t *)malloc(total);
    if (!png) { free(zbuf); return false; }

    static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    size_t pos = 0;
    memcpy(png + pos, sig, 8); pos += 8;

    uint8_t ihdr[13];
    write_be32(ihdr, w);
    write_be32(ihdr + 4, h);
    ihdr[8] = 8u; ihdr[9] = 0u; ihdr[10] = 0u; ihdr[11] = 0u; ihdr[12] = 0u;
    write_be32(png + pos, 13u); pos += 4;
    memcpy(png + pos, "IHDR", 4); pos += 4;
    memcpy(png + pos, ihdr, 13); pos += 13;
    write_be32(png + pos, png_crc32((const uint8_t *)"IHDR", ihdr, 13)); pos += 4;

    write_be32(png + pos, (uint32_t)zcap); pos += 4;
    memcpy(png + pos, "IDAT", 4); pos += 4;
    memcpy(png + pos, zbuf, (size_t)zcap); pos += (size_t)zcap;
    write_be32(png + pos, png_crc32((const uint8_t *)"IDAT", zbuf, (size_t)zcap)); pos += 4;
    free(zbuf);

    write_be32(png + pos, 0u); pos += 4;
    memcpy(png + pos, "IEND", 4); pos += 4;
    write_be32(png + pos, png_crc32((const uint8_t *)"IEND", NULL, 0)); pos += 4;

    *out_png = png;
    *out_len = pos;
    return true;
}

static uint8_t *downscale_gray_box(const uint8_t *src, uint32_t sw, uint32_t sh,
                                   uint32_t max_dim, uint32_t *out_w, uint32_t *out_h) {
    uint32_t dw = sw, dh = sh;
    if (max_dim >= 128u && (sw > max_dim || sh > max_dim)) {
        if (sw >= sh) {
            dw = max_dim;
            dh = (uint32_t)(((uint64_t)sh * max_dim + sw / 2u) / sw);
        } else {
            dh = max_dim;
            dw = (uint32_t)(((uint64_t)sw * max_dim + sh / 2u) / sh);
        }
        if (dw < 16u) dw = 16u;
        if (dh < 16u) dh = 16u;
    }
    uint8_t *dst = (uint8_t *)malloc((size_t)dw * (size_t)dh);
    if (!dst) return NULL;
    if (dw == sw && dh == sh) {
        memcpy(dst, src, (size_t)sw * (size_t)sh);
        *out_w = dw; *out_h = dh;
        return dst;
    }
    for (uint32_t y = 0; y < dh; y++) {
        uint32_t sy0 = (uint32_t)(((uint64_t)y * sh) / dh);
        uint32_t sy1 = (uint32_t)(((uint64_t)(y + 1u) * sh) / dh);
        if (sy1 <= sy0) sy1 = sy0 + 1u;
        if (sy1 > sh) sy1 = sh;
        for (uint32_t x = 0; x < dw; x++) {
            uint32_t sx0 = (uint32_t)(((uint64_t)x * sw) / dw);
            uint32_t sx1 = (uint32_t)(((uint64_t)(x + 1u) * sw) / dw);
            if (sx1 <= sx0) sx1 = sx0 + 1u;
            if (sx1 > sw) sx1 = sw;
            uint32_t sum = 0, cnt = 0;
            for (uint32_t sy = sy0; sy < sy1; sy++) {
                const uint8_t *sr = src + (size_t)sy * sw;
                for (uint32_t sx = sx0; sx < sx1; sx++) {
                    sum += sr[sx];
                    cnt++;
                }
            }
            dst[(size_t)y * dw + x] = (uint8_t)(cnt ? (sum / cnt) : 240u);
        }
    }
    *out_w = dw;
    *out_h = dh;
    return dst;
}

static bool read_file_bytes(const char *path, size_t max_bytes, uint8_t **out_buf, size_t *out_len) {
    struct stat st;
    if (stat(path, &st) != 0 || st.st_size <= 0 || (size_t)st.st_size > max_bytes) {
        return false;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    size_t sz = (size_t)st.st_size;
    uint8_t *buf = (uint8_t *)malloc(sz);
    if (!buf) { fclose(fp); return false; }
    if (fread(buf, 1, sz, fp) != sz) {
        free(buf);
        fclose(fp);
        return false;
    }
    fclose(fp);
    *out_buf = buf;
    *out_len = sz;
    return true;
}

static const char *detect_mime(const uint8_t *b, size_t n) {
    if (n >= 8u && b[0] == 137 && b[1] == 'P' && b[2] == 'N' && b[3] == 'G') return "image/png";
    if (n >= 3u && b[0] == 0xFF && b[1] == 0xD8 && b[2] == 0xFF) return "image/jpeg";
    if (n >= 12u && memcmp(b, "RIFF", 4) == 0 && memcmp(b + 8, "WEBP", 4) == 0) return "image/webp";
    if (n >= 2u && b[0] == 'P' && b[1] == '5') return "image/x-portable-graymap";
    return NULL;
}

/* Convert a local image file (.png/.jpg/.webp/.pgm) into a compact data:image/...;base64,... URI.
 * Automatically downscales & zlib-compresses large 8-bit grayscale scans so 9MB scans shrink to ~150KB.
 * Caches deterministic encoded URIs in /tmp/a7_ai_imgcache for 0ms multi-turn KV Cache replay. */
static char *prepare_image_data_uri(const char *path, uint32_t max_dim, char *err, size_t err_sz) {
    if (!path || path[0] == '\0') return NULL;
    uint32_t eff_dim = max_dim ? max_dim : A7_AI_DEFAULT_MAX_IMG;

    char cache_path[128] = {0};
    bool has_cache_key = build_img_cache_path(path, eff_dim, cache_path, sizeof(cache_path));
    if (has_cache_key) {
        char *cached = read_img_cache_uri(cache_path);
        if (cached) return cached;
    }

    /* Allow up to 16 MiB on disk for uncompressed scan PNGs before downscaling */
    uint8_t *raw = NULL;
    size_t raw_len = 0;
    if (!read_file_bytes(path, 16u * 1024u * 1024u, &raw, &raw_len)) {
        if (err) snprintf(err, err_sz, "无法读取图片文件: %.120s", path);
        return NULL;
    }

    const char *mime = detect_mime(raw, raw_len);
    if (!mime) {
        free(raw);
        if (err) snprintf(err, err_sz, "不支持的图片格式（仅支持 PNG/JPG/WebP/PGM）");
        return NULL;
    }

    uint8_t *enc_bytes = raw;
    size_t enc_len = raw_len;
    bool enc_owned = false;

    if (strcmp(mime, "image/png") == 0) {
        uint8_t *y8 = NULL;
        uint32_t iw = 0, ih = 0;
        /* If 8-bit grayscale PNG is oversized in pixels or uncompressed bytes, optimize it */
        if ((raw_len > 300u * 1024u || max_dim > 0) &&
            decode_gray_png(raw, raw_len, &y8, &iw, &ih)) {
            uint32_t dw = iw, dh = ih;
            uint8_t *scaled = downscale_gray_box(y8, iw, ih,
                                                 max_dim ? max_dim : A7_AI_DEFAULT_MAX_IMG,
                                                 &dw, &dh);
            free(y8);
            if (scaled) {
                uint8_t *zpng = NULL;
                size_t zlen = 0;
                if (encode_gray_png_zlib(scaled, dw, dh, &zpng, &zlen) && zlen < raw_len) {
                    enc_bytes = zpng;
                    enc_len = zlen;
                    enc_owned = true;
                } else {
                    free(zpng);
                }
                free(scaled);
            }
        }
    } else if (strcmp(mime, "image/x-portable-graymap") == 0) {
        /* Parse P5 PGM header and convert to compact zlib PNG */
        size_t pos = 2u;
        int vals[3] = {0, 0, 0};
        for (int vi = 0; vi < 3; vi++) {
            while (pos < raw_len) {
                if (raw[pos] == '#') {
                    while (pos < raw_len && raw[pos] != '\n') pos++;
                } else if (raw[pos] == ' ' || raw[pos] == '\t' || raw[pos] == '\r' || raw[pos] == '\n') {
                    pos++;
                } else {
                    break;
                }
            }
            unsigned int v = 0;
            while (pos < raw_len && raw[pos] >= '0' && raw[pos] <= '9') {
                if (v <= 65535u) {
                    v = v * 10u + (unsigned int)(raw[pos] - '0');
                }
                pos++;
            }
            if (v > 65535u) v = 65535u;
            vals[vi] = (int)v;
        }
        if (pos < raw_len) pos++; /* single whitespace byte */
        uint32_t pw = (uint32_t)vals[0], ph = (uint32_t)vals[1];
        if (pw > 0 && ph > 0 && pw <= 6000u && ph <= 6000u &&
            pos < raw_len && (uint64_t)pw * (uint64_t)ph <= (uint64_t)(raw_len - pos)) {
            uint32_t dw = pw, dh = ph;
            uint8_t *scaled = downscale_gray_box(raw + pos, pw, ph,
                                                 max_dim ? max_dim : A7_AI_DEFAULT_MAX_IMG,
                                                 &dw, &dh);
            if (scaled) {
                uint8_t *zpng = NULL;
                size_t zlen = 0;
                if (encode_gray_png_zlib(scaled, dw, dh, &zpng, &zlen)) {
                    enc_bytes = zpng;
                    enc_len = zlen;
                    enc_owned = true;
                    mime = "image/png";
                }
                free(scaled);
            }
        }
        if (strcmp(mime, "image/png") != 0) {
            free(raw);
            if (err) snprintf(err, err_sz, "PGM 转 PNG 失败");
            return NULL;
        }
    }

    if (enc_len > A7_AI_MAX_RAW_IMG_SZ) {
        if (enc_owned) free(enc_bytes);
        free(raw);
        if (err) snprintf(err, err_sz, "图片体积超过 4MB 上限");
        return NULL;
    }

    size_t b64_len = 0;
    char *b64 = a7_ai_base64_encode(enc_bytes, enc_len, &b64_len);
    if (enc_owned) free(enc_bytes);
    free(raw);
    if (!b64) {
        if (err) snprintf(err, err_sz, "图片 Base64 编码内存不足");
        return NULL;
    }

    size_t uri_sz = strlen("data:;base64,") + strlen(mime) + b64_len + 1u;
    char *uri = (char *)malloc(uri_sz);
    if (!uri) {
        free(b64);
        return NULL;
    }
    snprintf(uri, uri_sz, "data:%s;base64,%s", mime, b64);
    free(b64);
    if (has_cache_key) {
        save_img_cache_uri(cache_path, uri, strlen(uri));
    }
    return uri;
}

/* ---------------- Secure /usr/bin/curl Subprocess Helpers ---------------- */

static void write_curl_escaped(FILE *fp, const char *s) {
    fputc('"', fp);
    for (const char *p = s; p && *p; p++) {
        if (*p == '\\' || *p == '"') fputc('\\', fp);
        if (*p == '\r' || *p == '\n') continue;
        fputc(*p, fp);
    }
    fputc('"', fp);
}

static bool write_curl_cfg_file(char *path_buf, size_t path_sz,
                                const a7_ai_config_t *cfg,
                                const char *url,
                                const char *method,
                                const char *body_file,
                                const char *out_file,
                                bool is_stream) {
    const char *tmpl = "/tmp/.a7ai_cfg_XXXXXX";
    if (!path_buf || strlen(tmpl) + 1u > path_sz) return false;
    strcpy(path_buf, tmpl);
    int fd = mkstemp(path_buf);
    if (fd < 0) return false;
    if (fchmod(fd, 0600) != 0) {
        close(fd);
        unlink(path_buf);
        return false;
    }
    FILE *fp = fdopen(fd, "wb");
    if (!fp) { close(fd); unlink(path_buf); return false; }

    fprintf(fp, "silent\nshow-error\n");
    if (is_stream) fprintf(fp, "no-buffer\n");
    fprintf(fp, "connect-timeout = %d\n", cfg->connect_timeout_sec > 0 ? cfg->connect_timeout_sec : 10);
    fprintf(fp, "max-time = %d\n", cfg->timeout_sec > 0 ? cfg->timeout_sec : 45);

    if (cfg->insecure_tls) {
        fprintf(fp, "insecure\n");
    } else if (strncmp(url, "https://", 8) == 0 && access(A7_CA_CERT_PATH, R_OK) == 0) {
        fprintf(fp, "cacert = \"%s\"\n", A7_CA_CERT_PATH);
    }

    if (cfg->proxy[0] != '\0') {
        fprintf(fp, "proxy = ");
        write_curl_escaped(fp, cfg->proxy);
        fputc('\n', fp);
    }

    if (cfg->api_key[0] != '\0') {
        char auth[240];
        snprintf(auth, sizeof(auth), "Authorization: Bearer %s", cfg->api_key);
        fprintf(fp, "header = ");
        write_curl_escaped(fp, auth);
        fputc('\n', fp);
    }

    if (body_file && body_file[0] != '\0') {
        fprintf(fp, "header = \"Content-Type: application/json\"\n");
        if (is_stream) {
            fprintf(fp, "header = \"Accept: text/event-stream\"\n");
        }
        fprintf(fp, "data-binary = \"@%s\"\n", body_file);
    }

    if (cfg->extra_header[0] != '\0') {
        fprintf(fp, "header = ");
        write_curl_escaped(fp, cfg->extra_header);
        fputc('\n', fp);
    }

    if (method && method[0] != '\0') {
        fprintf(fp, "request = \"%s\"\n", method);
    }
    if (out_file && out_file[0] != '\0') {
        fprintf(fp, "output = ");
        write_curl_escaped(fp, out_file);
        fputc('\n', fp);
    }

    fprintf(fp, "write-out = \"\\n%s%%{http_code}\\n\"\n", A7_HTTP_MARKER);
    fprintf(fp, "url = ");
    write_curl_escaped(fp, url);
    fputc('\n', fp);

    if (fclose(fp) != 0) {
        unlink(path_buf);
        return false;
    }
    return true;
}

static bool write_temp_body(char *path_buf, size_t path_sz, const char *body, size_t len) {
    const char *tmpl = "/tmp/.a7ai_req_XXXXXX";
    if (!path_buf || strlen(tmpl) + 1u > path_sz) return false;
    strcpy(path_buf, tmpl);
    int fd = mkstemp(path_buf);
    if (fd < 0) return false;
    if (fchmod(fd, 0600) != 0) {
        close(fd);
        unlink(path_buf);
        return false;
    }
    size_t written = 0;
    while (written < len) {
        ssize_t n = write(fd, body + written, len - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            unlink(path_buf);
            return false;
        }
        written += (size_t)n;
    }
    if (close(fd) != 0) {
        unlink(path_buf);
        return false;
    }
    return true;
}

static void format_http_error(int http_status, const char *api_err, char *out, size_t out_sz) {
    if (api_err && api_err[0] != '\0') {
        if (http_status > 0) {
            snprintf(out, out_sz, "HTTP %d: %s", http_status, api_err);
        } else {
            snprintf(out, out_sz, "%s", api_err);
        }
        return;
    }
    switch (http_status) {
    case 401: snprintf(out, out_sz, "HTTP 401: API Key 无效或未授权"); break;
    case 403: snprintf(out, out_sz, "HTTP 403: 拒绝访问，请检查账号权限或地区限制"); break;
    case 404: snprintf(out, out_sz, "HTTP 404: 接口路径或模型名不存在"); break;
    case 429: snprintf(out, out_sz, "HTTP 429: 请求过于频繁或额度不足"); break;
    default:
        if (http_status >= 500) {
            snprintf(out, out_sz, "HTTP %d: 远端 AI 服务暂时不可用", http_status);
        } else if (http_status > 0) {
            snprintf(out, out_sz, "HTTP %d: 请求失败", http_status);
        } else {
            snprintf(out, out_sz, "网络请求失败");
        }
        break;
    }
}

typedef struct {
    a7_ai_stream_cb user_cb;
    void           *user_ud;
    uint64_t        t0_ms;
    uint32_t       *first_token_ms;
} stream_wrap_t;

static bool stream_timing_cb(const a7_ai_delta_t *d, void *ud) {
    stream_wrap_t *w = (stream_wrap_t *)ud;
    if (w->first_token_ms && *w->first_token_ms == 0 &&
        ((d->content && d->content[0]) || (d->reasoning_content && d->reasoning_content[0]))) {
        uint64_t dt = ai_now_ms() - w->t0_ms;
        *w->first_token_ms = (dt > 0) ? (uint32_t)dt : 1u;
    }
    if (w->user_cb) return w->user_cb(d, w->user_ud);
    return true;
}

/* ---------------- Core Endpoint: POST /chat/completions ---------------- */

bool a7_ai_chat_complete(const a7_ai_config_t *cfg,
                         const a7_ai_request_t *req,
                         a7_ai_stream_cb stream_cb,
                         void *ud,
                         a7_ai_result_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));

    a7_ai_config_t *local_cfg = (a7_ai_config_t *)malloc(sizeof(*local_cfg));
    if (!local_cfg) {
        snprintf(out->error, sizeof(out->error), "内存不足");
        return false;
    }
    if (cfg) {
        *local_cfg = *cfg;
    } else {
        (void)a7_ai_config_load(A7OS_AI_CONF_PATH, local_cfg);
    }

    if (!a7_ai_config_is_ready(local_cfg)) {
        free(local_cfg);
        snprintf(out->error, sizeof(out->error),
                 "AI 未配置：请编辑 /userdata/a7os/ai.conf 或运行 a7-ai --set-config");
        return false;
    }
    if (!req || !req->messages || req->message_count == 0) {
        free(local_cfg);
        snprintf(out->error, sizeof(out->error), "请求消息为空");
        return false;
    }
    if (access("/usr/bin/curl", X_OK) != 0) {
        free(local_cfg);
        snprintf(out->error, sizeof(out->error), "系统缺少 /usr/bin/curl");
        return false;
    }

    char url[320];
    if (!a7_ai_build_endpoint_url(local_cfg->base_url, "chat/completions", url, sizeof(url))) {
        free(local_cfg);
        snprintf(out->error, sizeof(out->error), "无效的 base_url");
        return false;
    }

    /* Resolve any local image_path fields into compact Base64 data URIs */
    a7_ai_message_t *msgs = (a7_ai_message_t *)calloc(req->message_count, sizeof(a7_ai_message_t));
    char **owned_uris = (char **)calloc(req->message_count, sizeof(char *));
    if (!msgs || !owned_uris) {
        free(msgs);
        free(owned_uris);
        free(local_cfg);
        snprintf(out->error, sizeof(out->error), "内存不足");
        return false;
    }

    uint32_t max_dim = req->max_image_dim ? req->max_image_dim : A7_AI_DEFAULT_MAX_IMG;
    for (size_t i = 0; i < req->message_count; i++) {
        msgs[i] = req->messages[i];
        if ((!msgs[i].image_url || msgs[i].image_url[0] == '\0') &&
            msgs[i].image_path && msgs[i].image_path[0] != '\0') {
            owned_uris[i] = prepare_image_data_uri(msgs[i].image_path, max_dim,
                                                   out->error, sizeof(out->error));
            if (!owned_uris[i]) {
                for (size_t k = 0; k < i; k++) free(owned_uris[k]);
                free(owned_uris);
                free(msgs);
                free(local_cfg);
                return false;
            }
            msgs[i].image_url = owned_uris[i];
        }
    }

    a7_ai_request_t eff_req = *req;
    eff_req.messages = msgs;
    char *json_body = a7_ai_build_chat_json(local_cfg, &eff_req);

    for (size_t i = 0; i < req->message_count; i++) free(owned_uris[i]);
    free(owned_uris);
    free(msgs);

    if (!json_body) {
        free(local_cfg);
        snprintf(out->error, sizeof(out->error), "构造请求 JSON 失败");
        return false;
    }

    bool use_stream = (req->stream < 0) ? local_cfg->stream : (req->stream != 0);
    char req_path[96] = {0}, cfg_path[96] = {0};
    if (!write_temp_body(req_path, sizeof(req_path), json_body, strlen(json_body))) {
        free(json_body);
        free(local_cfg);
        snprintf(out->error, sizeof(out->error), "写入临时请求文件失败");
        return false;
    }
    free(json_body);

    bool cfg_written = write_curl_cfg_file(cfg_path, sizeof(cfg_path), local_cfg, url, "POST",
                                           req_path, NULL, use_stream);
    free(local_cfg);
    if (!cfg_written) {
        unlink(req_path);
        snprintf(out->error, sizeof(out->error), "写入 curl 配置文件失败");
        return false;
    }

    int out_pipe[2], err_pipe[2];
    if (pipe(out_pipe) != 0) {
        unlink(req_path); unlink(cfg_path);
        snprintf(out->error, sizeof(out->error), "pipe 失败");
        return false;
    }
    if (pipe(err_pipe) != 0) {
        close(out_pipe[0]); close(out_pipe[1]);
        unlink(req_path); unlink(cfg_path);
        snprintf(out->error, sizeof(out->error), "pipe 失败");
        return false;
    }

    uint64_t t0 = ai_now_ms();
    pid_t pid = fork();
    if (pid < 0) {
        close(out_pipe[0]); close(out_pipe[1]);
        close(err_pipe[0]); close(err_pipe[1]);
        unlink(req_path); unlink(cfg_path);
        snprintf(out->error, sizeof(out->error), "fork 失败");
        return false;
    }

    if (pid == 0) {
        close(out_pipe[0]);
        close(err_pipe[0]);
        (void)dup2(out_pipe[1], STDOUT_FILENO);
        (void)dup2(err_pipe[1], STDERR_FILENO);
        int dn = open("/dev/null", O_RDONLY);
        if (dn >= 0) {
            (void)dup2(dn, STDIN_FILENO);
            if (dn > STDERR_FILENO) close(dn);
        }
        if (out_pipe[1] > STDERR_FILENO) close(out_pipe[1]);
        if (err_pipe[1] > STDERR_FILENO) close(err_pipe[1]);
        char *argv[] = { (char *)"/usr/bin/curl", (char *)"-K", cfg_path, NULL };
        execv(argv[0], argv);
        _exit(127);
    }

    close(out_pipe[1]);
    close(err_pipe[1]);

    stream_wrap_t sw = { stream_cb, ud, t0, &out->first_token_ms };
    a7_ai_sse_t *sse = use_stream ? a7_ai_sse_create(stream_timing_cb, &sw) : NULL;

    size_t resp_cap = use_stream ? 0u : 4096u;
    size_t resp_len = 0;
    char *resp_buf = use_stream ? NULL : (char *)malloc(resp_cap);
    if (resp_buf) resp_buf[0] = '\0';

    char tail_buf[128] = {0};
    const size_t rbuf_sz = 2048u;
    char *rbuf = (char *)malloc(rbuf_sz);
    bool cancelled = false;
    if (!rbuf) {
        kill(pid, SIGTERM);
        close(out_pipe[0]);
        close(err_pipe[0]);
        int st_oom = 0;
        while (waitpid(pid, &st_oom, 0) < 0 && errno == EINTR) {}
        unlink(req_path);
        unlink(cfg_path);
        if (sse) a7_ai_sse_destroy(sse);
        free(resp_buf);
        snprintf(out->error, sizeof(out->error), "内存不足");
        return false;
    }

    for (;;) {
        ssize_t n = read(out_pipe[0], rbuf, rbuf_sz);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;

        /* Keep last 120 bytes for extracting __A7_HTTP_CODE__:NNN marker */
        size_t tlen = strlen(tail_buf);
        size_t take = (size_t)n;
        if (take >= sizeof(tail_buf) - 1u) {
            memcpy(tail_buf, rbuf + (take - (sizeof(tail_buf) - 1u)), sizeof(tail_buf) - 1u);
            tail_buf[sizeof(tail_buf) - 1u] = '\0';
        } else {
            if (tlen + take >= sizeof(tail_buf)) {
                size_t drop = (tlen + take) - (sizeof(tail_buf) - 1u);
                memmove(tail_buf, tail_buf + drop, tlen - drop);
                tlen -= drop;
            }
            memcpy(tail_buf + tlen, rbuf, take);
            tail_buf[tlen + take] = '\0';
        }

        if (use_stream && sse) {
            if (!a7_ai_sse_feed(sse, rbuf, (size_t)n)) {
                cancelled = true;
                kill(pid, SIGTERM);
                break;
            }
        } else if (resp_buf) {
            if (resp_len + (size_t)n + 1u > resp_cap) {
                size_t ncap = resp_cap * 2u;
                while (ncap < resp_len + (size_t)n + 1u) ncap *= 2u;
                if (ncap <= 4u * 1024u * 1024u) {
                    char *nb = (char *)realloc(resp_buf, ncap);
                    if (nb) { resp_buf = nb; resp_cap = ncap; }
                }
            }
            if (resp_len + (size_t)n + 1u <= resp_cap) {
                memcpy(resp_buf + resp_len, rbuf, (size_t)n);
                resp_len += (size_t)n;
                resp_buf[resp_len] = '\0';
            }
        }
    }
    free(rbuf);
    close(out_pipe[0]);

    char curl_err[256] = {0};
    ssize_t en = read(err_pipe[0], curl_err, sizeof(curl_err) - 1u);
    if (en > 0) {
        curl_err[en] = '\0';
        while (en > 0 && (curl_err[en - 1] == '\n' || curl_err[en - 1] == '\r')) curl_err[--en] = '\0';
    }
    close(err_pipe[0]);

    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    unlink(req_path);
    unlink(cfg_path);

    out->elapsed_ms = (uint32_t)(ai_now_ms() - t0);
    int exit_code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;

    /* Extract HTTP status code from trailing marker */
    char *mk = strstr(tail_buf, A7_HTTP_MARKER);
    if (mk) {
        out->http_status = (int)strtol(mk + strlen(A7_HTTP_MARKER), NULL, 10);
    }

    if (cancelled) {
        if (sse) {
            (void)a7_ai_sse_finish(sse, out);
            a7_ai_sse_destroy(sse);
        }
        free(resp_buf);
        out->cancelled = true;
        out->ok = false;
        snprintf(out->error, sizeof(out->error), "已取消请求");
        return false;
    }

    if (use_stream && sse) {
        bool ok = a7_ai_sse_finish(sse, out);
        a7_ai_sse_destroy(sse);
        if (!ok || (out->http_status >= 400)) {
            out->ok = false;
            if (out->error[0] == '\0') {
                if (out->http_status >= 400) {
                    format_http_error(out->http_status, NULL, out->error, sizeof(out->error));
                } else if (curl_err[0] != '\0') {
                    snprintf(out->error, sizeof(out->error), "网络错误 (curl=%d): %.180s", exit_code, curl_err);
                } else {
                    format_http_error(out->http_status, NULL, out->error, sizeof(out->error));
                }
            }
            return false;
        }
        return true;
    }

    /* Non-streaming path: strip trailing HTTP marker before parsing JSON */
    if (resp_buf) {
        char *rmk = strstr(resp_buf, "\n" A7_HTTP_MARKER);
        if (rmk) *rmk = '\0';
        else if ((rmk = strstr(resp_buf, A7_HTTP_MARKER)) != NULL) *rmk = '\0';
    }

    if (exit_code != 0 && (!resp_buf || resp_buf[0] == '\0')) {
        free(resp_buf);
        snprintf(out->error, sizeof(out->error), "网络错误 (curl=%d): %.180s",
                 exit_code, curl_err[0] ? curl_err : "连接失败");
        return false;
    }

    bool ok = resp_buf && a7_ai_parse_chat_json(resp_buf, out);
    if (!ok || out->http_status >= 400) {
        char api_err[256] = {0};
        if (resp_buf) (void)a7_ai_parse_error_json(resp_buf, api_err, sizeof(api_err));
        if (api_err[0] || out->http_status >= 400) {
            format_http_error(out->http_status, api_err[0] ? api_err : out->error,
                              out->error, sizeof(out->error));
        }
        out->ok = false;
        free(resp_buf);
        return false;
    }
    free(resp_buf);
    return true;
}

bool a7_ai_ask(const a7_ai_config_t *cfg,
               const char *system_prompt,
               const char *user_prompt,
               const char *image_path,
               a7_ai_stream_cb stream_cb,
               void *ud,
               a7_ai_result_t *out) {
    a7_ai_config_t local_cfg;
    if (cfg) local_cfg = *cfg;
    else (void)a7_ai_config_load(A7OS_AI_CONF_PATH, &local_cfg);

    a7_ai_message_t msgs[2];
    memset(msgs, 0, sizeof(msgs));
    size_t mc = 0;

    const char *sys = (system_prompt && system_prompt[0]) ? system_prompt : local_cfg.system_prompt;
    if (sys && sys[0]) {
        msgs[mc].role = A7_AI_ROLE_SYSTEM;
        msgs[mc].content = sys;
        mc++;
    }
    msgs[mc].role = A7_AI_ROLE_USER;
    msgs[mc].content = user_prompt ? user_prompt : "";
    msgs[mc].image_path = image_path;
    mc++;

    a7_ai_request_t req;
    a7_ai_request_init(&req);
    req.messages = msgs;
    req.message_count = mc;
    return a7_ai_chat_complete(&local_cfg, &req, stream_cb, ud, out);
}

/* ---------------- GET /models ---------------- */

bool a7_ai_list_models(const a7_ai_config_t *cfg, a7_ai_model_list_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));

    a7_ai_config_t local_cfg;
    if (cfg) local_cfg = *cfg;
    else (void)a7_ai_config_load(A7OS_AI_CONF_PATH, &local_cfg);

    if (!a7_ai_config_is_ready(&local_cfg)) {
        snprintf(out->error, sizeof(out->error), "AI 未配置：请先设置 base_url 和 api_key");
        return false;
    }

    char url[320];
    if (!a7_ai_build_endpoint_url(local_cfg.base_url, "models", url, sizeof(url))) {
        snprintf(out->error, sizeof(out->error), "无效的 base_url");
        return false;
    }

    char cfg_path[96] = {0};
    if (!write_curl_cfg_file(cfg_path, sizeof(cfg_path), &local_cfg, url, "GET",
                             NULL, NULL, false)) {
        snprintf(out->error, sizeof(out->error), "写入 curl 配置失败");
        return false;
    }

    int pfd[2];
    if (pipe(pfd) != 0) { unlink(cfg_path); return false; }

    uint64_t t0 = ai_now_ms();
    pid_t pid = fork();
    if (pid < 0) { close(pfd[0]); close(pfd[1]); unlink(cfg_path); return false; }
    if (pid == 0) {
        close(pfd[0]);
        (void)dup2(pfd[1], STDOUT_FILENO);
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { (void)dup2(dn, STDIN_FILENO); (void)dup2(dn, STDERR_FILENO); if (dn > 2) close(dn); }
        if (pfd[1] > 2) close(pfd[1]);
        char *argv[] = { (char *)"/usr/bin/curl", (char *)"-K", cfg_path, NULL };
        execv(argv[0], argv);
        _exit(127);
    }
    close(pfd[1]);

    size_t cap = 8192u, len = 0;
    char *buf = (char *)malloc(cap);
    if (buf) {
        buf[0] = '\0';
        for (;;) {
            if (len + 1024u >= cap && cap < 512u * 1024u) {
                char *nb = (char *)realloc(buf, cap * 2u);
                if (nb) { buf = nb; cap *= 2u; }
            }
            if (len + 1u >= cap) break;
            ssize_t n = read(pfd[0], buf + len, cap - 1u - len);
            if (n < 0) { if (errno == EINTR) continue; break; }
            if (n == 0) break;
            len += (size_t)n;
            buf[len] = '\0';
        }
    }
    close(pfd[0]);

    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    unlink(cfg_path);
    out->elapsed_ms = (uint32_t)(ai_now_ms() - t0);

    if (buf) {
        char *mk = strstr(buf, A7_HTTP_MARKER);
        if (mk) {
            out->http_status = (int)strtol(mk + strlen(A7_HTTP_MARKER), NULL, 10);
            if (mk > buf && mk[-1] == '\n') mk[-1] = '\0';
            else *mk = '\0';
        }
    }

    if (!buf || buf[0] == '\0') {
        free(buf);
        format_http_error(out->http_status, NULL, out->error, sizeof(out->error));
        return false;
    }

    bool ok = a7_ai_parse_models_json(buf, out);
    if (!ok || out->http_status >= 400) {
        char api_err[256] = {0};
        (void)a7_ai_parse_error_json(buf, api_err, sizeof(api_err));
        format_http_error(out->http_status, api_err[0] ? api_err : out->error,
                          out->error, sizeof(out->error));
        out->ok = false;
        free(buf);
        return false;
    }
    free(buf);
    return true;
}

/* ---------------- POST /audio/speech or DeepSeek /v1/tools/tts (TTS) ---------------- */

static const char *normalize_deepseek_tts_voice(const char *raw) {
    if (!raw || raw[0] == '\0') return "stella";
    if ((raw[0] == 't' || raw[0] == 'T') &&
        (raw[1] == 'i' || raw[1] == 'I') &&
        (raw[2] == 'd' || raw[2] == 'D') &&
        (raw[3] == 'e' || raw[3] == 'E') &&
        raw[4] == '\0') {
        return "tide";
    }
    return "stella";
}

bool a7_ai_tts_to_file(const a7_ai_config_t *cfg,
                       const char *text,
                       const char *voice_override,
                       const char *response_format,
                       const char *out_path,
                       char *out_err,
                       size_t err_sz) {
    if (out_err && err_sz > 0) out_err[0] = '\0';
    if (!text || text[0] == '\0' || !out_path || out_path[0] == '\0') {
        if (out_err) snprintf(out_err, err_sz, "TTS 文本或输出路径为空");
        return false;
    }

    a7_ai_config_t *local_cfg = (a7_ai_config_t *)malloc(sizeof(*local_cfg));
    if (!local_cfg) {
        if (out_err) snprintf(out_err, err_sz, "内存不足");
        return false;
    }
    if (cfg) *local_cfg = *cfg;
    else (void)a7_ai_config_load(A7OS_AI_CONF_PATH, local_cfg);

    if (!a7_ai_config_is_ready(local_cfg)) {
        free(local_cfg);
        if (out_err) snprintf(out_err, err_sz, "AI 未配置");
        return false;
    }
    if (access("/usr/bin/curl", X_OK) != 0) {
        free(local_cfg);
        if (out_err) snprintf(out_err, err_sz, "系统缺少 /usr/bin/curl");
        return false;
    }

    bool is_deepseek = a7_ai_is_deepseek_url(local_cfg->base_url);
    char url[320];
    bool url_ok = is_deepseek
                      ? a7_ai_build_origin_url(local_cfg->base_url, "/v1/tools/tts", url, sizeof(url))
                      : a7_ai_build_endpoint_url(local_cfg->base_url, "audio/speech", url, sizeof(url));
    if (!url_ok) {
        free(local_cfg);
        if (out_err) snprintf(out_err, err_sz, "无效的 base_url");
        return false;
    }

    size_t tlen = strlen(text);
    size_t bcap = tlen * 6u + 512u;
    char *body = (char *)malloc(bcap);
    if (!body) {
        free(local_cfg);
        if (out_err) snprintf(out_err, err_sz, "内存不足");
        return false;
    }

    size_t pos = 0;
    if (is_deepseek) {
        const char *cand = (voice_override && voice_override[0]) ? voice_override : local_cfg->tts_voice;
        const char *ds_voice = normalize_deepseek_tts_voice(cand);
        int hdr_n = snprintf(body, bcap, "{\"text\":\"");
        if (hdr_n < 0 || (size_t)hdr_n + 128u >= bcap) {
            free(body);
            free(local_cfg);
            return false;
        }
        pos = (size_t)hdr_n;
        for (const unsigned char *p = (const unsigned char *)text; *p && pos + 128u < bcap; p++) {
            unsigned char c = *p;
            if (c == '"' || c == '\\') { body[pos++] = '\\'; body[pos++] = (char)c; }
            else if (c == '\b') { body[pos++] = '\\'; body[pos++] = 'b'; }
            else if (c == '\f') { body[pos++] = '\\'; body[pos++] = 'f'; }
            else if (c == '\n') { body[pos++] = '\\'; body[pos++] = 'n'; }
            else if (c == '\r') { body[pos++] = '\\'; body[pos++] = 'r'; }
            else if (c == '\t') { body[pos++] = '\\'; body[pos++] = 't'; }
            else if (c < 0x20u) {
                int en = snprintf(body + pos, bcap - pos, "\\u%04x", (unsigned)c);
                if (en > 0) pos += (size_t)en;
            } else if (c != 0x7Fu) {
                body[pos++] = (char)c;
            }
        }
        int tail_n = snprintf(body + pos, bcap - pos,
                              "\",\"voice_id\":\"%s\",\"format\":\"wav\",\"filter_markdown\":true}",
                              ds_voice);
        if (tail_n < 0 || pos + (size_t)tail_n >= bcap) {
            free(body);
            free(local_cfg);
            return false;
        }
        pos += (size_t)tail_n;
    } else {
        const char *model = local_cfg->tts_model[0] ? local_cfg->tts_model : "tts-1";
        const char *voice = (voice_override && voice_override[0]) ? voice_override
                            : (local_cfg->tts_voice[0] ? local_cfg->tts_voice : "alloy");
        const char *fmt = (response_format && response_format[0]) ? response_format : "wav";

        char esc_m[160], esc_v[160], esc_f[64];
        a7_json_escape(model, esc_m, sizeof(esc_m));
        a7_json_escape(voice, esc_v, sizeof(esc_v));
        a7_json_escape(fmt, esc_f, sizeof(esc_f));

        int hdr_n = snprintf(body, bcap, "{\"model\":\"%s\",\"voice\":\"%s\",\"response_format\":\"%s\",\"input\":\"",
                             esc_m, esc_v, esc_f);
        if (hdr_n < 0 || (size_t)hdr_n + 8u >= bcap) {
            free(body);
            free(local_cfg);
            return false;
        }
        pos = (size_t)hdr_n;
        for (const unsigned char *p = (const unsigned char *)text; *p && pos + 8u < bcap; p++) {
            if (*p == '"' || *p == '\\') { body[pos++] = '\\'; body[pos++] = (char)*p; }
            else if (*p == '\n') { body[pos++] = '\\'; body[pos++] = 'n'; }
            else if (*p == '\r') { body[pos++] = '\\'; body[pos++] = 'r'; }
            else if (*p == '\t') { body[pos++] = '\\'; body[pos++] = 't'; }
            else if (*p >= 0x20u && *p != 0x7Fu) { body[pos++] = (char)*p; }
        }
        if (pos + 3u <= bcap) {
            body[pos++] = '"';
            body[pos++] = '}';
            body[pos] = '\0';
        }
    }

    char req_path[96] = {0}, cfg_path[96] = {0};
    if (!write_temp_body(req_path, sizeof(req_path), body, pos)) {
        free(body);
        free(local_cfg);
        return false;
    }
    free(body);

    bool cfg_ok = write_curl_cfg_file(cfg_path, sizeof(cfg_path), local_cfg, url, "POST",
                                      req_path, out_path, false);
    free(local_cfg);
    if (!cfg_ok) {
        unlink(req_path);
        return false;
    }

    int pfd[2];
    if (pipe(pfd) != 0) { unlink(req_path); unlink(cfg_path); return false; }

    pid_t pid = fork();
    if (pid < 0) { close(pfd[0]); close(pfd[1]); unlink(req_path); unlink(cfg_path); return false; }
    if (pid == 0) {
        close(pfd[0]);
        (void)dup2(pfd[1], STDOUT_FILENO);
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { (void)dup2(dn, STDIN_FILENO); (void)dup2(dn, STDERR_FILENO); if (dn > 2) close(dn); }
        if (pfd[1] > 2) close(pfd[1]);
        char *argv[] = { (char *)"/usr/bin/curl", (char *)"-K", cfg_path, NULL };
        execv(argv[0], argv);
        _exit(127);
    }
    close(pfd[1]);

    char mbuf[128] = {0};
    ssize_t n = read(pfd[0], mbuf, sizeof(mbuf) - 1u);
    if (n > 0) mbuf[n] = '\0';
    close(pfd[0]);

    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    unlink(req_path);
    unlink(cfg_path);

    int http_code = 0;
    char *mk = strstr(mbuf, A7_HTTP_MARKER);
    if (mk) http_code = (int)strtol(mk + strlen(A7_HTTP_MARKER), NULL, 10);

    bool status_ok = is_deepseek ? (http_code == 200) : (http_code >= 200 && http_code < 300);
    if (!status_ok) {
        /* If API returned JSON error into out_path, extract error and remove bad audio file */
        uint8_t *eb = NULL;
        size_t el = 0;
        char api_err[256] = {0};
        if (read_file_bytes(out_path, 8192u, &eb, &el)) {
            char *tmp = (char *)malloc(el + 1u);
            if (tmp) {
                memcpy(tmp, eb, el);
                tmp[el] = '\0';
                (void)a7_ai_parse_error_json(tmp, api_err, sizeof(api_err));
                free(tmp);
            }
            free(eb);
        }
        unlink(out_path);
        if (out_err) format_http_error(http_code, api_err, out_err, err_sz);
        return false;
    }

    if (is_deepseek) {
        /* Validate RIFF WAV header for DeepSeek /v1/tools/tts */
        FILE *wfp = fopen(out_path, "rb");
        uint8_t hdr[12] = {0};
        size_t rn = wfp ? fread(hdr, 1, sizeof(hdr), wfp) : 0u;
        if (wfp) fclose(wfp);
        if (rn < 12u || memcmp(hdr, "RIFF", 4u) != 0) {
            uint8_t *eb = NULL;
            size_t el = 0;
            char api_err[256] = {0};
            if (read_file_bytes(out_path, 8192u, &eb, &el)) {
                char *tmp = (char *)malloc(el + 1u);
                if (tmp) {
                    memcpy(tmp, eb, el);
                    tmp[el] = '\0';
                    (void)a7_ai_parse_error_json(tmp, api_err, sizeof(api_err));
                    free(tmp);
                }
                free(eb);
            }
            unlink(out_path);
            if (out_err) {
                if (api_err[0]) snprintf(out_err, err_sz, "TTS 错误: %s", api_err);
                else snprintf(out_err, err_sz, "TTS 返回无效 WAV 音频");
            }
            return false;
        }
    }
    return true;
}

/* ---------------- DeepSeek Official Standalone Tool APIs ---------------- */

static char *run_curl_sync_collect(const a7_ai_config_t *cfg,
                                   const char *url,
                                   const char *method,
                                   const char *const *form_args,
                                   size_t form_count,
                                   size_t max_resp_bytes,
                                   int *out_http_status,
                                   uint32_t *out_elapsed_ms,
                                   char *out_err,
                                   size_t err_sz) {
    if (out_http_status) *out_http_status = 0;
    if (out_elapsed_ms) *out_elapsed_ms = 0;
    if (access("/usr/bin/curl", X_OK) != 0) {
        if (out_err) snprintf(out_err, err_sz, "系统缺少 /usr/bin/curl");
        return NULL;
    }

    char cfg_path[96] = {0};
    if (!write_curl_cfg_file(cfg_path, sizeof(cfg_path), cfg, url, method,
                             NULL, NULL, false)) {
        if (out_err) snprintf(out_err, err_sz, "写入 curl 配置失败");
        return NULL;
    }

    int out_pipe[2], err_pipe[2];
    if (pipe(out_pipe) != 0) {
        unlink(cfg_path);
        if (out_err) snprintf(out_err, err_sz, "pipe 失败");
        return NULL;
    }
    if (pipe(err_pipe) != 0) {
        close(out_pipe[0]); close(out_pipe[1]);
        unlink(cfg_path);
        if (out_err) snprintf(out_err, err_sz, "pipe 失败");
        return NULL;
    }

    uint64_t t0 = ai_now_ms();
    pid_t pid = fork();
    if (pid < 0) {
        close(out_pipe[0]); close(out_pipe[1]);
        close(err_pipe[0]); close(err_pipe[1]);
        unlink(cfg_path);
        if (out_err) snprintf(out_err, err_sz, "fork 失败");
        return NULL;
    }

    if (pid == 0) {
        close(out_pipe[0]);
        close(err_pipe[0]);
        (void)dup2(out_pipe[1], STDOUT_FILENO);
        (void)dup2(err_pipe[1], STDERR_FILENO);
        int dn = open("/dev/null", O_RDONLY);
        if (dn >= 0) {
            (void)dup2(dn, STDIN_FILENO);
            if (dn > STDERR_FILENO) close(dn);
        }
        if (out_pipe[1] > STDERR_FILENO) close(out_pipe[1]);
        if (err_pipe[1] > STDERR_FILENO) close(err_pipe[1]);

        char *argv[12];
        size_t ac = 0;
        argv[ac++] = (char *)"/usr/bin/curl";
        argv[ac++] = (char *)"-K";
        argv[ac++] = cfg_path;
        for (size_t i = 0; i < form_count && i < 4u && ac + 2u < 12u; i++) {
            argv[ac++] = (char *)"-F";
            argv[ac++] = (char *)form_args[i];
        }
        argv[ac] = NULL;
        execv(argv[0], argv);
        _exit(127);
    }

    close(out_pipe[1]);
    close(err_pipe[1]);

    size_t cap = 4096u, len = 0;
    char *buf = (char *)malloc(cap);
    if (buf) {
        buf[0] = '\0';
        for (;;) {
            if (len + 1024u >= cap && cap < max_resp_bytes) {
                size_t ncap = cap * 2u;
                if (ncap > max_resp_bytes) ncap = max_resp_bytes;
                char *nb = (char *)realloc(buf, ncap);
                if (nb) { buf = nb; cap = ncap; }
            }
            if (len + 1u >= cap) break;
            ssize_t n = read(out_pipe[0], buf + len, cap - 1u - len);
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (n == 0) break;
            len += (size_t)n;
            buf[len] = '\0';
        }
    }
    close(out_pipe[0]);

    char curl_err[256] = {0};
    ssize_t en = read(err_pipe[0], curl_err, sizeof(curl_err) - 1u);
    if (en > 0) {
        curl_err[en] = '\0';
        while (en > 0 && (curl_err[en - 1] == '\n' || curl_err[en - 1] == '\r')) curl_err[--en] = '\0';
    }
    close(err_pipe[0]);

    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    unlink(cfg_path);

    if (out_elapsed_ms) *out_elapsed_ms = (uint32_t)(ai_now_ms() - t0);
    int exit_code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;

    int http_code = 0;
    if (buf) {
        char *mk = strstr(buf, "\n" A7_HTTP_MARKER);
        if (mk) {
            http_code = (int)strtol(mk + 1u + strlen(A7_HTTP_MARKER), NULL, 10);
            *mk = '\0';
        } else if ((mk = strstr(buf, A7_HTTP_MARKER)) != NULL) {
            http_code = (int)strtol(mk + strlen(A7_HTTP_MARKER), NULL, 10);
            *mk = '\0';
        }
    }
    if (out_http_status) *out_http_status = http_code;

    if (!buf || (exit_code != 0 && buf[0] == '\0')) {
        free(buf);
        if (out_err) {
            if (curl_err[0] != '\0') {
                snprintf(out_err, err_sz, "网络错误 (curl=%d): %.180s", exit_code, curl_err);
            } else {
                format_http_error(http_code, NULL, out_err, err_sz);
            }
        }
        return NULL;
    }
    return buf;
}

bool a7_ai_deepseek_ocr(const a7_ai_config_t *cfg,
                        const char *image_path,
                        const char *purpose,
                        a7_ai_ocr_result_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!image_path || image_path[0] == '\0' || access(image_path, R_OK) != 0) {
        snprintf(out->error, sizeof(out->error), "OCR 图片文件不存在");
        return false;
    }

    a7_ai_config_t *local_cfg = (a7_ai_config_t *)malloc(sizeof(*local_cfg));
    if (!local_cfg) {
        snprintf(out->error, sizeof(out->error), "内存不足");
        return false;
    }
    if (cfg) *local_cfg = *cfg;
    else (void)a7_ai_config_load(A7OS_AI_CONF_PATH, local_cfg);

    if (!a7_ai_config_is_ready(local_cfg)) {
        free(local_cfg);
        snprintf(out->error, sizeof(out->error), "AI 未配置：请先设置 API Key");
        return false;
    }

    char url[320];
    if (!a7_ai_build_origin_url(local_cfg->base_url, "/v1/tools/ocr", url, sizeof(url))) {
        free(local_cfg);
        snprintf(out->error, sizeof(out->error), "无效的 base_url");
        return false;
    }

    const char *eff_purpose = (purpose && purpose[0]) ? purpose : "text_recognition";
    char f_purpose[64];
    char f_file[300];
    snprintf(f_purpose, sizeof(f_purpose), "purpose=%s", eff_purpose);
    snprintf(f_file, sizeof(f_file), "file=@%s", image_path);
    const char *forms[2] = { f_purpose, f_file };

    char *resp = run_curl_sync_collect(local_cfg, url, "POST", forms, 2u,
                                       2u * 1024u * 1024u,
                                       &out->http_status, &out->elapsed_ms,
                                       out->error, sizeof(out->error));
    free(local_cfg);
    if (!resp) return false;

    bool ok = a7_ai_parse_deepseek_ocr_json(resp, out);
    if (!ok || out->http_status >= 400) {
        char api_err[256] = {0};
        (void)a7_ai_parse_error_json(resp, api_err, sizeof(api_err));
        format_http_error(out->http_status, api_err[0] ? api_err : out->error,
                          out->error, sizeof(out->error));
        a7_ai_ocr_result_free(out);
        out->ok = false;
        free(resp);
        return false;
    }
    free(resp);
    return true;
}

bool a7_ai_deepseek_asr(const a7_ai_config_t *cfg,
                        const char *audio_path,
                        a7_ai_asr_result_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!audio_path || audio_path[0] == '\0') {
        snprintf(out->error, sizeof(out->error), "音频路径为空");
        return false;
    }
    struct stat st;
    if (stat(audio_path, &st) != 0 || st.st_size <= 0) {
        snprintf(out->error, sizeof(out->error), "音频文件不存在或为空");
        return false;
    }
    if ((size_t)st.st_size > 8u * 1024u * 1024u) {
        snprintf(out->error, sizeof(out->error), "音频文件超过 8MB 限制");
        return false;
    }

    a7_ai_config_t *local_cfg = (a7_ai_config_t *)malloc(sizeof(*local_cfg));
    if (!local_cfg) {
        snprintf(out->error, sizeof(out->error), "内存不足");
        return false;
    }
    if (cfg) *local_cfg = *cfg;
    else (void)a7_ai_config_load(A7OS_AI_CONF_PATH, local_cfg);

    if (!a7_ai_config_is_ready(local_cfg)) {
        free(local_cfg);
        snprintf(out->error, sizeof(out->error), "AI 未配置：请先设置 API Key");
        return false;
    }

    char url[320];
    if (!a7_ai_build_origin_url(local_cfg->base_url, "/v1/tools/asr", url, sizeof(url))) {
        free(local_cfg);
        snprintf(out->error, sizeof(out->error), "无效的 base_url");
        return false;
    }

    char f_file[300];
    snprintf(f_file, sizeof(f_file), "file=@%s", audio_path);
    const char *forms[1] = { f_file };

    char *resp = run_curl_sync_collect(local_cfg, url, "POST", forms, 1u,
                                       256u * 1024u,
                                       &out->http_status, &out->elapsed_ms,
                                       out->error, sizeof(out->error));
    free(local_cfg);
    if (!resp) return false;

    bool ok = a7_ai_parse_deepseek_asr_json(resp, out);
    if (!ok || out->http_status >= 400) {
        char api_err[256] = {0};
        (void)a7_ai_parse_error_json(resp, api_err, sizeof(api_err));
        format_http_error(out->http_status, api_err[0] ? api_err : out->error,
                          out->error, sizeof(out->error));
        out->ok = false;
        free(resp);
        return false;
    }
    free(resp);
    return true;
}

bool a7_ai_deepseek_balance(const a7_ai_config_t *cfg, a7_ai_balance_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));

    a7_ai_config_t *local_cfg = (a7_ai_config_t *)malloc(sizeof(*local_cfg));
    if (!local_cfg) {
        snprintf(out->error, sizeof(out->error), "内存不足");
        return false;
    }
    if (cfg) *local_cfg = *cfg;
    else (void)a7_ai_config_load(A7OS_AI_CONF_PATH, local_cfg);

    if (!a7_ai_config_is_ready(local_cfg)) {
        free(local_cfg);
        snprintf(out->error, sizeof(out->error), "AI 未配置：请先设置 API Key");
        return false;
    }

    /* Keep background balance query snappy */
    if (local_cfg->timeout_sec <= 0 || local_cfg->timeout_sec > 12) {
        local_cfg->timeout_sec = 12;
    }
    if (local_cfg->connect_timeout_sec <= 0 || local_cfg->connect_timeout_sec > 6) {
        local_cfg->connect_timeout_sec = 6;
    }

    char url[320];
    if (!a7_ai_build_origin_url(local_cfg->base_url, "/user/balance", url, sizeof(url))) {
        free(local_cfg);
        snprintf(out->error, sizeof(out->error), "无效的 base_url");
        return false;
    }

    char *resp = run_curl_sync_collect(local_cfg, url, "GET", NULL, 0u,
                                       64u * 1024u,
                                       &out->http_status, &out->elapsed_ms,
                                       out->error, sizeof(out->error));
    free(local_cfg);
    if (!resp) return false;

    bool ok = a7_ai_parse_deepseek_balance_json(resp, out);
    if (!ok || out->http_status >= 400) {
        char api_err[256] = {0};
        (void)a7_ai_parse_error_json(resp, api_err, sizeof(api_err));
        format_http_error(out->http_status, api_err[0] ? api_err : out->error,
                          out->error, sizeof(out->error));
        out->ok = false;
        free(resp);
        return false;
    }
    free(resp);
    return true;
}

/* ---------------- Study Bundle (scan_xxx.json + PNG) Bridge ---------------- */

static bool extract_simple_json_str(const char *json, const char *key, char *out, size_t out_sz) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == ':') p++;
    if (*p != '"') return false;
    p++;
    size_t pos = 0;
    while (*p && *p != '"' && pos + 1u < out_sz) {
        if (*p == '\\' && p[1]) {
            p++;
            if (*p == 'n') out[pos++] = '\n';
            else if (*p == 't') out[pos++] = '\t';
            else if (*p == 'r') out[pos++] = '\r';
            else out[pos++] = *p;
            p++;
        } else {
            out[pos++] = *p++;
        }
    }
    out[pos] = '\0';
    return pos > 0;
}

bool a7_ai_ask_study_bundle(const a7_ai_config_t *cfg,
                            const char *bundle_json_path,
                            const char *question_override,
                            bool include_image,
                            a7_ai_stream_cb stream_cb,
                            void *ud,
                            a7_ai_result_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!bundle_json_path || access(bundle_json_path, R_OK) != 0) {
        snprintf(out->error, sizeof(out->error), "学习数据包文件不存在");
        return false;
    }

    uint8_t *raw = NULL;
    size_t rlen = 0;
    if (!read_file_bytes(bundle_json_path, 256u * 1024u, &raw, &rlen)) {
        snprintf(out->error, sizeof(out->error), "无法读取学习数据包 JSON");
        return false;
    }
    char *jtxt = (char *)malloc(rlen + 1u);
    if (!jtxt) { free(raw); return false; }
    memcpy(jtxt, raw, rlen);
    jtxt[rlen] = '\0';
    free(raw);

    struct bundle_buf {
        char scan_text[4096];
        char png_path[256];
        char prompt[5120];
    };
    struct bundle_buf *bb = (struct bundle_buf *)calloc(1, sizeof(*bb));
    if (!bb) {
        free(jtxt);
        snprintf(out->error, sizeof(out->error), "内存不足");
        return false;
    }
    if (!extract_simple_json_str(jtxt, "latex_text", bb->scan_text, sizeof(bb->scan_text))) {
        (void)extract_simple_json_str(jtxt, "plain_text", bb->scan_text, sizeof(bb->scan_text));
    }
    (void)extract_simple_json_str(jtxt, "png_path", bb->png_path, sizeof(bb->png_path));
    free(jtxt);

    const char *q = (question_override && question_override[0])
                        ? question_override
                        : "请结合扫描内容给出清晰的解答步骤与核心知识点总结。";

    if (bb->scan_text[0] != '\0') {
        snprintf(bb->prompt, sizeof(bb->prompt),
                 "%s\n\n【词典笔扫描识别文本】\n%s",
                 q, bb->scan_text);
    } else {
        snprintf(bb->prompt, sizeof(bb->prompt), "%s", q);
    }

    const char *img = (include_image && bb->png_path[0] && access(bb->png_path, R_OK) == 0)
                          ? bb->png_path : NULL;

    bool ok = a7_ai_ask(cfg, NULL, bb->prompt, img, stream_cb, ud, out);
    free(bb);
    return ok;
}

/* ---------------- Stateful Multi-Turn Conversation Manager ---------------- */

typedef struct {
    a7_ai_role_t role;
    char        *content;
} chat_entry_t;

struct a7_ai_chat {
    a7_ai_config_t cfg;
    char           system_prompt[512];
    chat_entry_t   history[A7_AI_MAX_MESSAGES];
    size_t         count;
    size_t         max_turns; /* Max user+assistant pairs kept (default 10) */
};

a7_ai_chat_t *a7_ai_chat_create(const a7_ai_config_t *cfg, const char *system_prompt) {
    a7_ai_chat_t *c = (a7_ai_chat_t *)calloc(1, sizeof(*c));
    if (!c) return NULL;
    if (cfg) c->cfg = *cfg;
    else (void)a7_ai_config_load(A7OS_AI_CONF_PATH, &c->cfg);
    snprintf(c->system_prompt, sizeof(c->system_prompt), "%s",
             (system_prompt && system_prompt[0]) ? system_prompt : c->cfg.system_prompt);
    c->max_turns = 10u;
    return c;
}

void a7_ai_chat_clear(a7_ai_chat_t *chat) {
    if (!chat) return;
    for (size_t i = 0; i < chat->count; i++) {
        free(chat->history[i].content);
        chat->history[i].content = NULL;
    }
    chat->count = 0;
}

void a7_ai_chat_destroy(a7_ai_chat_t *chat) {
    if (!chat) return;
    a7_ai_chat_clear(chat);
    free(chat);
}

void a7_ai_chat_set_system(a7_ai_chat_t *chat, const char *system_prompt) {
    if (!chat) return;
    snprintf(chat->system_prompt, sizeof(chat->system_prompt), "%s",
             system_prompt ? system_prompt : "");
}

void a7_ai_chat_set_max_turns(a7_ai_chat_t *chat, size_t max_turns) {
    if (!chat) return;
    if (max_turns < 1u) max_turns = 1u;
    if (max_turns > (A7_AI_MAX_MESSAGES / 2u) - 1u) max_turns = (A7_AI_MAX_MESSAGES / 2u) - 1u;
    chat->max_turns = max_turns;
}

size_t a7_ai_chat_turn_count(const a7_ai_chat_t *chat) {
    return chat ? (chat->count / 2u) : 0u;
}

static bool chat_push_history(a7_ai_chat_t *chat, a7_ai_role_t role, const char *text) {
    size_t cap = chat->max_turns * 2u;
    if (cap > A7_AI_MAX_MESSAGES - 2u) cap = A7_AI_MAX_MESSAGES - 2u;
    char *dup = strdup(text ? text : "");
    if (!dup) return false;
    while (chat->count >= cap && chat->count >= 2u) {
        free(chat->history[0].content);
        free(chat->history[1].content);
        memmove(&chat->history[0], &chat->history[2], (chat->count - 2u) * sizeof(chat_entry_t));
        chat->count -= 2u;
    }
    if (chat->count < A7_AI_MAX_MESSAGES) {
        chat->history[chat->count].role = role;
        chat->history[chat->count].content = dup;
        chat->count++;
        return true;
    }
    free(dup);
    return false;
}

bool a7_ai_chat_send(a7_ai_chat_t *chat,
                     const char *user_text,
                     const char *image_path,
                     a7_ai_stream_cb stream_cb,
                     void *ud,
                     a7_ai_result_t *out) {
    if (!chat || !out) return false;
    a7_ai_message_t msgs[A7_AI_MAX_MESSAGES + 2u];
    memset(msgs, 0, sizeof(msgs));
    size_t mc = 0;

    if (chat->system_prompt[0] != '\0') {
        msgs[mc].role = A7_AI_ROLE_SYSTEM;
        msgs[mc].content = chat->system_prompt;
        mc++;
    }
    for (size_t i = 0; i < chat->count && mc < A7_AI_MAX_MESSAGES; i++) {
        msgs[mc].role = chat->history[i].role;
        msgs[mc].content = chat->history[i].content;
        mc++;
    }
    msgs[mc].role = A7_AI_ROLE_USER;
    msgs[mc].content = user_text ? user_text : "";
    msgs[mc].image_path = image_path;
    mc++;

    a7_ai_request_t req;
    a7_ai_request_init(&req);
    req.messages = msgs;
    req.message_count = mc;

    bool ok = a7_ai_chat_complete(&chat->cfg, &req, stream_cb, ud, out);
    if (ok && out->content && out->content[0] != '\0') {
        if (chat_push_history(chat, A7_AI_ROLE_USER, user_text ? user_text : "")) {
            if (!chat_push_history(chat, A7_AI_ROLE_ASSISTANT, out->content)) {
                if (chat->count > 0) {
                    chat->count--;
                    free(chat->history[chat->count].content);
                    chat->history[chat->count].content = NULL;
                }
            }
        }
    }
    return ok;
}
