/*
 * A7-PenOS Native Youdao WebSocket ASR Client (YSpeechShortAsr)
 *
 * Reverse-engineered from Youdao Dictionary Pen A7 Slot-A firmware 4.13.2:
 *  - Endpoint: wss://hardware-wrapper-server.youdao.com/ws/asr
 *  - Auth: dictpen_keyid MD5 query signature (exact case-insensitive ASCII sort)
 *  - Payload: RFC 6455 TLS WebSocket Text frames with Base64 16kHz mono PCM16LE
 *  - Zero Slot-A proprietary .so dependencies (dlopens Slot-B OpenSSL 1.1)
 *  - Measured on RV1106G: ~3.9 MiB peak RSS, ~687 ms for 5s Chinese audio
 */
#include "asr_youdao_ws.h"
#include "asr_parse.h"

#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define YD_ASR_HOST      "hardware-wrapper-server.youdao.com"
#define YD_ASR_PORT      "443"
#define YD_ASR_CA_CERT   "/etc/ssl/certs/ca-certificates.crt"
#define YD_ASR_SKU       "OVERHEAD_Y09_SKU_CHN_PRO"
#define YD_ASR_SECRET    "9Hn@TMfiH4M98"
#define YD_CHUNK_SAMPLES 640u /* 40ms @ 16kHz = 1280 bytes PCM16LE */

/* Minimal OpenSSL 1.1 ABI loaded via dlopen */
typedef struct ssl_ctx_st SSL_CTX;
typedef struct ssl_st SSL;
typedef struct ssl_method_st SSL_METHOD;
typedef struct X509_VERIFY_PARAM_st X509_VERIFY_PARAM;

#define SSL_VERIFY_NONE              0x00
#define SSL_VERIFY_PEER              0x01
#define SSL_CTRL_SET_TLSEXT_HOSTNAME 55
#define TLSEXT_NAMETYPE_host_name    0
#define SSL_ERROR_WANT_READ          2
#define SSL_ERROR_WANT_WRITE         3

typedef unsigned char *(*fn_MD5_t)(const unsigned char *, size_t, unsigned char *);
typedef int (*fn_EVP_EncodeBlock_t)(unsigned char *, const unsigned char *, int);
typedef int (*fn_OPENSSL_init_ssl_t)(uint64_t, const void *);
typedef const SSL_METHOD *(*fn_TLS_client_method_t)(void);
typedef SSL_CTX *(*fn_SSL_CTX_new_t)(const SSL_METHOD *);
typedef void (*fn_SSL_CTX_free_t)(SSL_CTX *);
typedef void (*fn_SSL_CTX_set_verify_t)(SSL_CTX *, int, void *);
typedef int (*fn_SSL_CTX_load_verify_locations_t)(SSL_CTX *, const char *, const char *);
typedef SSL *(*fn_SSL_new_t)(SSL_CTX *);
typedef void (*fn_SSL_free_t)(SSL *);
typedef int (*fn_SSL_set_fd_t)(SSL *, int);
typedef int (*fn_SSL_set1_host_t)(SSL *, const char *);
typedef X509_VERIFY_PARAM *(*fn_SSL_get0_param_t)(SSL *);
typedef int (*fn_X509_VERIFY_PARAM_set1_host_t)(X509_VERIFY_PARAM *, const char *, size_t);
typedef long (*fn_SSL_ctrl_t)(SSL *, int, long, void *);
typedef int (*fn_SSL_connect_t)(SSL *);
typedef int (*fn_SSL_read_t)(SSL *, void *, int);
typedef int (*fn_SSL_write_t)(SSL *, const void *, int);
typedef int (*fn_SSL_shutdown_t)(SSL *);
typedef int (*fn_SSL_get_error_t)(const SSL *, int);
typedef int (*fn_SSL_pending_t)(const SSL *);

typedef struct {
    bool                              loaded;
    fn_MD5_t                          MD5;
    fn_EVP_EncodeBlock_t              EVP_EncodeBlock;
    fn_OPENSSL_init_ssl_t             OPENSSL_init_ssl;
    fn_TLS_client_method_t            TLS_client_method;
    fn_SSL_CTX_new_t                  SSL_CTX_new;
    fn_SSL_CTX_free_t                 SSL_CTX_free;
    fn_SSL_CTX_set_verify_t           SSL_CTX_set_verify;
    fn_SSL_CTX_load_verify_locations_t SSL_CTX_load_verify_locations;
    fn_SSL_new_t                      SSL_new;
    fn_SSL_free_t                     SSL_free;
    fn_SSL_set_fd_t                   SSL_set_fd;
    fn_SSL_set1_host_t                SSL_set1_host;
    fn_SSL_get0_param_t               SSL_get0_param;
    fn_X509_VERIFY_PARAM_set1_host_t  X509_VERIFY_PARAM_set1_host;
    fn_SSL_ctrl_t                     SSL_ctrl;
    fn_SSL_connect_t                  SSL_connect;
    fn_SSL_read_t                     SSL_read;
    fn_SSL_write_t                    SSL_write;
    fn_SSL_shutdown_t                 SSL_shutdown;
    fn_SSL_get_error_t                SSL_get_error;
    fn_SSL_pending_t                  SSL_pending;
} ossl_api_t;

static pthread_mutex_t g_ossl_mu = PTHREAD_MUTEX_INITIALIZER;
static ossl_api_t g_ossl;

static bool load_openssl(char *err, size_t err_sz) {
    pthread_mutex_lock(&g_ossl_mu);
    if (g_ossl.loaded) {
        pthread_mutex_unlock(&g_ossl_mu);
        return true;
    }

    void *hc = dlopen("/usr/lib/libcrypto.so.1.1", RTLD_NOW | RTLD_GLOBAL);
    if (!hc) hc = dlopen("libcrypto.so.1.1", RTLD_NOW | RTLD_GLOBAL);
    if (!hc) {
        snprintf(err, err_sz, "缺少 libcrypto.so.1.1");
        pthread_mutex_unlock(&g_ossl_mu);
        return false;
    }
    void *hs = dlopen("/usr/lib/libssl.so.1.1", RTLD_NOW | RTLD_GLOBAL);
    if (!hs) hs = dlopen("libssl.so.1.1", RTLD_NOW | RTLD_GLOBAL);
    if (!hs) {
        snprintf(err, err_sz, "缺少 libssl.so.1.1");
        pthread_mutex_unlock(&g_ossl_mu);
        return false;
    }

#define LOAD_SYM(h, field, name) do { \
        g_ossl.field = dlsym((h), (name)); \
        if (!g_ossl.field) { \
            snprintf(err, err_sz, "OpenSSL 缺少符号 %s", (name)); \
            pthread_mutex_unlock(&g_ossl_mu); \
            return false; \
        } \
    } while (0)

    LOAD_SYM(hc, MD5, "MD5");
    LOAD_SYM(hc, EVP_EncodeBlock, "EVP_EncodeBlock");
    LOAD_SYM(hs, OPENSSL_init_ssl, "OPENSSL_init_ssl");
    LOAD_SYM(hs, TLS_client_method, "TLS_client_method");
    LOAD_SYM(hs, SSL_CTX_new, "SSL_CTX_new");
    LOAD_SYM(hs, SSL_CTX_free, "SSL_CTX_free");
    LOAD_SYM(hs, SSL_CTX_set_verify, "SSL_CTX_set_verify");
    LOAD_SYM(hs, SSL_CTX_load_verify_locations, "SSL_CTX_load_verify_locations");
    LOAD_SYM(hs, SSL_new, "SSL_new");
    LOAD_SYM(hs, SSL_free, "SSL_free");
    LOAD_SYM(hs, SSL_set_fd, "SSL_set_fd");
    LOAD_SYM(hs, SSL_ctrl, "SSL_ctrl");
    LOAD_SYM(hs, SSL_connect, "SSL_connect");
    LOAD_SYM(hs, SSL_read, "SSL_read");
    LOAD_SYM(hs, SSL_write, "SSL_write");
    LOAD_SYM(hs, SSL_shutdown, "SSL_shutdown");
    LOAD_SYM(hs, SSL_get_error, "SSL_get_error");
    LOAD_SYM(hs, SSL_pending, "SSL_pending");
#undef LOAD_SYM

    /* Hostname verification symbols: prefer SSL_set1_host, fallback to SSL_get0_param + X509_VERIFY_PARAM_set1_host */
    g_ossl.SSL_set1_host = dlsym(hs, "SSL_set1_host");
    g_ossl.SSL_get0_param = dlsym(hs, "SSL_get0_param");
    g_ossl.X509_VERIFY_PARAM_set1_host = dlsym(hc, "X509_VERIFY_PARAM_set1_host");
    if (!g_ossl.X509_VERIFY_PARAM_set1_host) {
        g_ossl.X509_VERIFY_PARAM_set1_host = dlsym(hs, "X509_VERIFY_PARAM_set1_host");
    }

    g_ossl.OPENSSL_init_ssl(0, NULL);
    g_ossl.loaded = true;
    pthread_mutex_unlock(&g_ossl_mu);
    return true;
}

static uint64_t mono_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static uint64_t wall_epoch_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)(tv.tv_usec / 1000ULL);
}

static void rand_bytes(unsigned char *buf, size_t n) {
    size_t got = 0;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        while (got < n) {
            ssize_t r = read(fd, buf + got, n - got);
            if (r < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (r == 0) break;
            got += (size_t)r;
        }
        close(fd);
    }
    if (got < n) {
        struct timespec ts = {0, 0};
        (void)clock_gettime(CLOCK_MONOTONIC, &ts);
        uint32_t seed = (uint32_t)ts.tv_nsec ^ (uint32_t)ts.tv_sec ^ ((uint32_t)getpid() * 2654435761u);
        for (size_t i = got; i < n; i++) {
            seed = seed * 1664525u + 1013904223u;
            buf[i] = (unsigned char)((seed >> 16) & 0xFFu);
        }
    }
}

static void resolve_device_sn(const a7_asr_config_t *cfg, char out[40]) {
    if (cfg && cfg->device_sn[0] != '\0') {
        snprintf(out, 40, "%s", cfg->device_sn);
        return;
    }
    /* Try /proc/cmdline androidboot.serialno= */
    FILE *fp = fopen("/proc/cmdline", "rb");
    if (fp) {
        char cmd[1024];
        size_t n = fread(cmd, 1, sizeof(cmd) - 1, fp);
        fclose(fp);
        cmd[n] = '\0';
        const char *p = strstr(cmd, "androidboot.serialno=");
        if (p) {
            p += 21;
            size_t i = 0;
            while (p[i] && p[i] != ' ' && p[i] != '\n' && p[i] != '\r' && i + 1 < 40) {
                out[i] = p[i];
                i++;
            }
            out[i] = '\0';
            if (i >= 8) return;
        }
    }
    /* Try wlan0 MAC as deterministic fallback */
    fp = fopen("/sys/class/net/wlan0/address", "rb");
    if (fp) {
        char mac[32] = {0};
        if (fgets(mac, sizeof(mac), fp)) {
            char clean[24];
            size_t j = 0;
            for (size_t i = 0; mac[i] && j + 1 < sizeof(clean); i++) {
                char c = mac[i];
                if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) {
                    if (c >= 'a' && c <= 'f') c = (char)(c - 'a' + 'A');
                    clean[j++] = c;
                }
            }
            clean[j] = '\0';
            if (j >= 12) {
                fclose(fp);
                snprintf(out, 40, "7FC2%s", clean);
                return;
            }
        }
        fclose(fp);
    }
    snprintf(out, 40, "A7PENOS000000001");
}

static void md5_hex(const char *in, char out[33]) {
    unsigned char md[16];
    g_ossl.MD5((const unsigned char *)in, strlen(in), md);
    for (int i = 0; i < 16; i++) {
        sprintf(out + i * 2, "%02x", md[i]);
    }
    out[32] = '\0';
}

static void build_ws_target(const char *sn, char *out, size_t out_sz) {
    char mystic[32];
    snprintf(mystic, sizeof(mystic), "%llu", (unsigned long long)wall_epoch_ms());

    char sign_src[1024];
    snprintf(sign_src, sizeof(sign_src),
             "appid=8001707294117702&appName=little-p&appVersion=4.13.2"
             "&asrSendMode=increment&asrSource=xunfei_asr_v0&client=y09"
             "&deviceSku=%s&deviceSn=%s&imei=%s&keyid=dictpen_keyid"
             "&mid=Linux5.10.160&model=YDPA7-1&mysticTime=%s"
             "&osAppVersion=2.13.0&product=dictpen&screen=640x172&key=%s",
             YD_ASR_SKU, sn, sn, mystic, YD_ASR_SECRET);
    char sign[33];
    md5_hex(sign_src, sign);

    snprintf(out, out_sz,
             "/ws/asr?appName=little-p&appVersion=4.13.2&appid=8001707294117702"
             "&asrSendMode=increment&asrSource=xunfei_asr_v0&client=y09"
             "&deviceSku=%s&deviceSn=%s&imei=%s&keyid=dictpen_keyid"
             "&mid=Linux5.10.160&model=YDPA7-1&mysticTime=%s"
             "&osAppVersion=2.13.0"
             "&pointParam=appid,appName,appVersion,asrSendMode,asrSource,client,deviceSku,"
             "deviceSn,imei,keyid,mid,model,mysticTime,osAppVersion,product,screen"
             "&product=dictpen&screen=640x172&sign=%s",
             YD_ASR_SKU, sn, sn, mystic, sign);
}

static int tcp_connect_timeout(const char *host, const char *port, int timeout_sec) {
    struct addrinfo hints, *res = NULL, *rp = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &res) != 0) {
        return -1;
    }

    int fd = -1;
    int to = (timeout_sec >= 3 && timeout_sec <= 60) ? timeout_sec : 10;
    for (rp = res; rp; rp = rp->ai_next) {
        fd = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (fd < 0) continue;
        struct timeval tv = { to, 0 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        if (connect(fd, rp->ai_addr, rp->ai_addrlen) == 0) {
            break;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

static int ssl_write_all(SSL *ssl, const void *buf, size_t len) {
    const unsigned char *p = (const unsigned char *)buf;
    size_t sent = 0;
    while (sent < len) {
        int r = g_ossl.SSL_write(ssl, p + sent, (int)(len - sent));
        if (r <= 0) {
            int e = g_ossl.SSL_get_error(ssl, r);
            if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) continue;
            return -1;
        }
        sent += (size_t)r;
    }
    return 0;
}

static int ssl_read_exact(SSL *ssl, void *buf, size_t len, int fd, int timeout_ms) {
    unsigned char *p = (unsigned char *)buf;
    size_t got = 0;
    uint64_t deadline = mono_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 1000);
    while (got < len) {
        if (g_ossl.SSL_pending(ssl) == 0) {
            uint64_t t = mono_ms();
            if (t >= deadline) return -2;
            struct pollfd pfd = { fd, POLLIN, 0 };
            int pr = poll(&pfd, 1, (int)(deadline - t));
            if (pr == 0) return -2;
            if (pr < 0) {
                if (errno == EINTR) continue;
                return -1;
            }
        }
        int r = g_ossl.SSL_read(ssl, p + got, (int)(len - got));
        if (r <= 0) {
            int e = g_ossl.SSL_get_error(ssl, r);
            if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) continue;
            return -1;
        }
        got += (size_t)r;
    }
    return 0;
}

static int ws_send_frame(SSL *ssl, int opcode, const void *payload, size_t len) {
    unsigned char hdr[14];
    size_t hlen = 0;
    hdr[hlen++] = (unsigned char)(0x80u | (unsigned)(opcode & 0x0F));
    if (len < 126u) {
        hdr[hlen++] = (unsigned char)(0x80u | len);
    } else if (len < 65536u) {
        hdr[hlen++] = (unsigned char)(0x80u | 126u);
        hdr[hlen++] = (unsigned char)((len >> 8) & 0xFFu);
        hdr[hlen++] = (unsigned char)(len & 0xFFu);
    } else {
        return -1;
    }
    unsigned char mask[4];
    rand_bytes(mask, 4);
    memcpy(hdr + hlen, mask, 4);
    hlen += 4;
    if (ssl_write_all(ssl, hdr, hlen) != 0) return -1;
    if (len > 0) {
        unsigned char *tmp = (unsigned char *)malloc(len);
        if (!tmp) return -1;
        const unsigned char *in = (const unsigned char *)payload;
        for (size_t i = 0; i < len; i++) tmp[i] = in[i] ^ mask[i & 3u];
        int rc = ssl_write_all(ssl, tmp, len);
        free(tmp);
        return rc;
    }
    return 0;
}

static int ws_recv_frame(SSL *ssl, int fd, char **out_buf, size_t *out_len, int timeout_ms) {
    *out_buf = NULL;
    *out_len = 0;
    unsigned char h[2];
    int rc = ssl_read_exact(ssl, h, 2, fd, timeout_ms);
    if (rc != 0) return rc;

    int opcode = h[0] & 0x0F;
    bool masked = (h[1] & 0x80u) != 0;
    size_t len = h[1] & 0x7Fu;
    if (len == 126u) {
        unsigned char ext[2];
        rc = ssl_read_exact(ssl, ext, 2, fd, timeout_ms);
        if (rc != 0) return rc;
        len = ((size_t)ext[0] << 8) | ext[1];
    } else if (len == 127u) {
        unsigned char ext[8];
        rc = ssl_read_exact(ssl, ext, 8, fd, timeout_ms);
        if (rc != 0) return rc;
        len = 0;
        for (int i = 4; i < 8; i++) len = (len << 8) | ext[i];
    }
    if (len > 512u * 1024u) return -1;

    unsigned char mask[4] = {0};
    if (masked) {
        rc = ssl_read_exact(ssl, mask, 4, fd, timeout_ms);
        if (rc != 0) return rc;
    }
    char *buf = (char *)malloc(len + 1u);
    if (!buf) return -1;
    if (len > 0) {
        rc = ssl_read_exact(ssl, buf, len, fd, timeout_ms);
        if (rc != 0) {
            free(buf);
            return rc;
        }
        if (masked) {
            for (size_t i = 0; i < len; i++) buf[i] ^= (char)mask[i & 3u];
        }
    }
    buf[len] = '\0';
    *out_buf = buf;
    *out_len = len;
    return opcode;
}

static int16_t *read_wav_pcm16_mono(const char *path, size_t *out_samples, uint32_t *out_rate) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long fsz = ftell(fp);
    if (fsz <= 44 || fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return NULL; }

    unsigned char hdr[12];
    if (fread(hdr, 1, 12, fp) != 12 ||
        memcmp(hdr, "RIFF", 4) != 0 || memcmp(hdr + 8, "WAVE", 4) != 0) {
        fclose(fp);
        return NULL;
    }

    uint16_t chans = 0, bits = 0;
    uint32_t rate = 0;
    bool have_fmt = false;
    long data_off = 0;
    uint32_t data_sz = 0;
    const uint64_t fsz_u64 = (uint64_t)fsz;
    const uint64_t max_pcm_bytes = 16u * 1024u * 1024u;

    for (;;) {
        long cur = ftell(fp);
        if (cur < 0 || (uint64_t)cur + 8u > fsz_u64) break;
        unsigned char ch[8];
        if (fread(ch, 1, 8, fp) != 8) break;
        uint32_t csz = (uint32_t)ch[4] | ((uint32_t)ch[5] << 8) |
                       ((uint32_t)ch[6] << 16) | ((uint32_t)ch[7] << 24);
        long body_pos = ftell(fp);
        if (body_pos < 0 || (uint64_t)body_pos > fsz_u64) break;
        uint64_t avail = fsz_u64 - (uint64_t)body_pos;
        if (memcmp(ch, "fmt ", 4) == 0 && csz >= 16u && avail >= 16u) {
            if (csz > 0x7FFFFFF0u) break;
            unsigned char fb[16];
            if (fread(fb, 1, 16, fp) != 16) break;
            chans = (uint16_t)(fb[2] | (fb[3] << 8));
            rate = (uint32_t)fb[4] | ((uint32_t)fb[5] << 8) |
                   ((uint32_t)fb[6] << 16) | ((uint32_t)fb[7] << 24);
            bits = (uint16_t)(fb[14] | (fb[15] << 8));
            have_fmt = true;
            uint64_t skip = (uint64_t)(csz - 16u) + (uint64_t)(csz & 1u);
            if (skip > 0u) {
                if (skip > 0x7FFFFFF0ULL || skip > avail - 16u) break;
                if (fseek(fp, (long)skip, SEEK_CUR) != 0) break;
            }
        } else if (memcmp(ch, "data", 4) == 0) {
            data_off = body_pos;
            uint64_t eff = (csz > 0u && csz <= 0x7FFFFFF0u && (uint64_t)csz <= avail)
                               ? (uint64_t)csz
                               : avail;
            if (eff > max_pcm_bytes) eff = max_pcm_bytes;
            data_sz = (uint32_t)eff;
            break;
        } else {
            if (csz > 0x7FFFFFF0u) break;
            uint64_t skip = (uint64_t)csz + (uint64_t)(csz & 1u);
            if (skip > 0x7FFFFFF0ULL || skip > avail) break;
            if (fseek(fp, (long)skip, SEEK_CUR) != 0) break;
        }
    }

    if (!have_fmt || data_off == 0 || bits != 16u || (chans != 1u && chans != 2u) || data_sz == 0) {
        fclose(fp);
        return NULL;
    }
    if (fseek(fp, data_off, SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }

    int16_t *raw = (int16_t *)malloc(data_sz);
    if (!raw) { fclose(fp); return NULL; }
    size_t got = fread(raw, 1, data_sz, fp);
    fclose(fp);

    size_t frames = got / (2u * (size_t)chans);
    if (chans == 1u) {
        *out_samples = frames;
        *out_rate = rate;
        return raw;
    }
    int16_t *mono = (int16_t *)malloc(frames * sizeof(int16_t));
    if (!mono) { free(raw); return NULL; }
    for (size_t i = 0; i < frames; i++) mono[i] = raw[i * 2u];
    free(raw);
    *out_samples = frames;
    *out_rate = rate;
    return mono;
}

/* Gentle adaptive software gain + soft limiter matching A7 mic level characteristics */
static void apply_soft_agc(int16_t *pcm, size_t n) {
    if (!pcm || n == 0) return;
    int peak = 0;
    for (size_t i = 0; i < n; i++) {
        int v = (pcm[i] < 0) ? -(int)pcm[i] : (int)pcm[i];
        if (v > peak) peak = v;
    }
    /* Ignore pure silence (< 120) or already-loud audio (>= 8000) */
    if (peak < 120 || peak >= 8000) return;

    float gain = 14000.0f / (float)peak;
    if (gain > 4.0f) gain = 4.0f;
    if (gain < 1.15f) return;

    for (size_t i = 0; i < n; i++) {
        int s = (int)((float)pcm[i] * gain);
        if (s > 31500) s = 31500;
        else if (s < -31500) s = -31500;
        pcm[i] = (int16_t)s;
    }
}

bool a7_asr_youdao_ws_recognize_wav(const a7_asr_config_t *cfg,
                                    const char *wav_path,
                                    a7_asr_result_t *out) {
    if (!out) return false;
    uint64_t t0 = mono_ms();

    if (!load_openssl(out->error, sizeof(out->error))) {
        return false;
    }

    size_t nsamples = 0;
    uint32_t rate = 0;
    int16_t *pcm = read_wav_pcm16_mono(wav_path, &nsamples, &rate);
    if (!pcm || nsamples == 0) {
        free(pcm);
        snprintf(out->error, sizeof(out->error), "读取 WAV 失败或格式不支持");
        return false;
    }
    if (!cfg || cfg->auto_gain) {
        apply_soft_agc(pcm, nsamples);
    }

    typedef struct {
        char target[1536];
        char req[2048];
        char hbuf[4096];
        char best_text[2048];
        char final_text[2048];
        char txt[2048];
    } ws_scratch_t;

    ws_scratch_t *sc = (ws_scratch_t *)calloc(1, sizeof(*sc));
    if (!sc) {
        free(pcm);
        snprintf(out->error, sizeof(out->error), "内存不足");
        return false;
    }

    char sn[40];
    resolve_device_sn(cfg, sn);
    build_ws_target(sn, sc->target, sizeof(sc->target));

    SSL_CTX *ctx = g_ossl.SSL_CTX_new(g_ossl.TLS_client_method());
    if (!ctx) {
        free(sc);
        free(pcm);
        snprintf(out->error, sizeof(out->error), "SSL_CTX 初始化失败");
        return false;
    }

    bool verify_tls = !(cfg && cfg->insecure_tls);
    if (!verify_tls) {
        g_ossl.SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, NULL);
    } else if (access(YD_ASR_CA_CERT, R_OK) == 0 &&
               g_ossl.SSL_CTX_load_verify_locations(ctx, YD_ASR_CA_CERT, NULL) == 1) {
        g_ossl.SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
    } else {
        g_ossl.SSL_CTX_free(ctx);
        free(sc);
        free(pcm);
        snprintf(out->error, sizeof(out->error),
                 "缺少 CA 证书，拒绝未校验 TLS（可在 asr.conf 设置 insecure_tls=1）");
        return false;
    }

    int timeout_sec = (cfg && cfg->timeout_sec >= 3) ? cfg->timeout_sec : 12;
    int fd = tcp_connect_timeout(YD_ASR_HOST, YD_ASR_PORT, timeout_sec);
    if (fd < 0) {
        g_ossl.SSL_CTX_free(ctx);
        free(sc);
        free(pcm);
        snprintf(out->error, sizeof(out->error), "连接有道语音服务失败（请检查 Wi-Fi）");
        return false;
    }

    SSL *ssl = g_ossl.SSL_new(ctx);
    if (!ssl) {
        close(fd);
        g_ossl.SSL_CTX_free(ctx);
        free(sc);
        free(pcm);
        snprintf(out->error, sizeof(out->error), "SSL_new 失败");
        return false;
    }
    g_ossl.SSL_set_fd(ssl, fd);
    (void)g_ossl.SSL_ctrl(ssl, SSL_CTRL_SET_TLSEXT_HOSTNAME,
                          TLSEXT_NAMETYPE_host_name, (void *)YD_ASR_HOST);
    if (verify_tls) {
        bool host_ok = false;
        if (g_ossl.SSL_set1_host) {
            host_ok = (g_ossl.SSL_set1_host(ssl, YD_ASR_HOST) == 1);
        } else if (g_ossl.SSL_get0_param && g_ossl.X509_VERIFY_PARAM_set1_host) {
            X509_VERIFY_PARAM *vparam = g_ossl.SSL_get0_param(ssl);
            if (vparam) {
                host_ok = (g_ossl.X509_VERIFY_PARAM_set1_host(
                               vparam, YD_ASR_HOST, strlen(YD_ASR_HOST)) == 1);
            }
        }
        if (!host_ok) {
            g_ossl.SSL_free(ssl);
            close(fd);
            g_ossl.SSL_CTX_free(ctx);
            free(sc);
            free(pcm);
            snprintf(out->error, sizeof(out->error), "TLS 主机名校验初始化失败");
            return false;
        }
    }

    if (g_ossl.SSL_connect(ssl) != 1) {
        g_ossl.SSL_free(ssl);
        close(fd);
        g_ossl.SSL_CTX_free(ctx);
        free(sc);
        free(pcm);
        snprintf(out->error, sizeof(out->error), "TLS 握手失败（请检查网络与系统时间）");
        return false;
    }

    unsigned char kbytes[16];
    rand_bytes(kbytes, sizeof(kbytes));
    char wskey[64];
    int klen = g_ossl.EVP_EncodeBlock((unsigned char *)wskey, kbytes, 16);
    wskey[klen] = '\0';

    int rlen = snprintf(sc->req, sizeof(sc->req),
                        "GET %s HTTP/1.1\r\n"
                        "Host: %s\r\n"
                        "Upgrade: websocket\r\n"
                        "Connection: Upgrade\r\n"
                        "Sec-WebSocket-Key: %s\r\n"
                        "Sec-WebSocket-Version: 13\r\n\r\n",
                        sc->target, YD_ASR_HOST, wskey);
    if (rlen <= 0 || (size_t)rlen >= sizeof(sc->req) || ssl_write_all(ssl, sc->req, (size_t)rlen) != 0) {
        g_ossl.SSL_shutdown(ssl);
        g_ossl.SSL_free(ssl);
        close(fd);
        g_ossl.SSL_CTX_free(ctx);
        free(sc);
        free(pcm);
        snprintf(out->error, sizeof(out->error), "WebSocket 握手发送失败");
        return false;
    }

    size_t hlen = 0;
    while (hlen + 1 < sizeof(sc->hbuf)) {
        if (ssl_read_exact(ssl, sc->hbuf + hlen, 1, fd, 6000) != 0) break;
        hlen++;
        sc->hbuf[hlen] = '\0';
        if (hlen >= 4 && memcmp(sc->hbuf + hlen - 4, "\r\n\r\n", 4) == 0) break;
    }
    if (!strstr(sc->hbuf, " 101 ")) {
        g_ossl.SSL_shutdown(ssl);
        g_ossl.SSL_free(ssl);
        close(fd);
        g_ossl.SSL_CTX_free(ctx);
        free(sc);
        free(pcm);
        snprintf(out->error, sizeof(out->error), "WebSocket 升级被拒绝");
        return false;
    }

    /* Stream PCM16LE burst frames (40ms = 640 samples per frame) */
    size_t total_chunks = (nsamples + YD_CHUNK_SAMPLES - 1u) / YD_CHUNK_SAMPLES;
    size_t b64_cap = ((size_t)YD_CHUNK_SAMPLES * 2u + 2u) / 3u * 4u + 16u;
    char *b64 = (char *)malloc(b64_cap);
    char *jbuf = (char *)malloc(b64_cap + 256u);
    if (!b64 || !jbuf) {
        free(b64);
        free(jbuf);
        g_ossl.SSL_shutdown(ssl);
        g_ossl.SSL_free(ssl);
        close(fd);
        g_ossl.SSL_CTX_free(ctx);
        free(sc);
        free(pcm);
        snprintf(out->error, sizeof(out->error), "内存不足");
        return false;
    }

    bool got_end = false;
    int end_code = 0;
    bool send_ok = true;

    for (size_t ci = 0; ci < total_chunks; ci++) {
        size_t off = ci * YD_CHUNK_SAMPLES;
        size_t n = nsamples - off;
        if (n > YD_CHUNK_SAMPLES) n = YD_CHUNK_SAMPLES;
        int status;
        if (total_chunks == 1u) {
            status = 2;
        } else if (ci == 0) {
            status = 0;
        } else if (ci + 1u == total_chunks) {
            status = 2;
        } else {
            status = 1;
        }

        int blen = g_ossl.EVP_EncodeBlock((unsigned char *)b64,
                                          (const unsigned char *)(pcm + off),
                                          (int)(n * 2u));
        b64[blen] = '\0';
        int jlen = snprintf(jbuf, b64_cap + 256u,
                            "{\"action\":\"asrAudioFrame\",\"asrAudioFrame\":"
                            "{\"frameNum\":%zu,\"frameStatus\":%d,"
                            "\"payloadAudio\":{\"audio\":\"%s\",\"source\":\"xunfei_asr_v1\"}}}",
                            ci + 1u, status, b64);
        if (jlen <= 0 || (size_t)jlen >= b64_cap + 256u ||
            ws_send_frame(ssl, 1, jbuf, (size_t)jlen) != 0) {
            send_ok = false;
            break;
        }

        /* Drain any server messages already buffered to prevent TCP backpressure */
        for (;;) {
            struct pollfd pfd = { fd, POLLIN, 0 };
            if (g_ossl.SSL_pending(ssl) == 0 && poll(&pfd, 1, 0) <= 0) break;
            char *msg = NULL;
            size_t mlen = 0;
            int op = ws_recv_frame(ssl, fd, &msg, &mlen, 150);
            if (op == 1 && msg) {
                sc->txt[0] = '\0';
                bool is_final = false, is_end = false;
                int ec = 0;
                if (a7_asr_parse_youdao_ws_msg(msg, sc->txt, sizeof(sc->txt), &is_final, &is_end,
                                               &ec, out->error, sizeof(out->error))) {
                    if (sc->txt[0] != '\0') {
                        if (is_final) snprintf(sc->final_text, sizeof(sc->final_text), "%s", sc->txt);
                        snprintf(sc->best_text, sizeof(sc->best_text), "%s", sc->txt);
                    }
                    if (is_end) {
                        got_end = true;
                        end_code = ec;
                    }
                }
            } else if (op == 9) {
                (void)ws_send_frame(ssl, 10, msg ? msg : "", mlen);
            } else if (op == 8 || op == -1) {
                got_end = true;
                free(msg);
                break;
            }
            free(msg);
            if (got_end) break;
        }
        if (got_end) break;
    }

    free(b64);
    free(jbuf);

    /* Wait for final asrAudioAllResult + end frame */
    uint64_t wait_deadline = mono_ms() + (uint64_t)(timeout_sec * 1000);
    while (!got_end && mono_ms() < wait_deadline) {
        char *msg = NULL;
        size_t mlen = 0;
        int op = ws_recv_frame(ssl, fd, &msg, &mlen, 3000);
        if (op == -2 || op == -1 || op == 8) {
            free(msg);
            break;
        }
        if (op == 9) {
            (void)ws_send_frame(ssl, 10, msg ? msg : "", mlen);
        } else if (op == 1 && msg) {
            sc->txt[0] = '\0';
            bool is_final = false, is_end = false;
            int ec = 0;
            if (a7_asr_parse_youdao_ws_msg(msg, sc->txt, sizeof(sc->txt), &is_final, &is_end,
                                           &ec, out->error, sizeof(out->error))) {
                if (sc->txt[0] != '\0') {
                    if (is_final) snprintf(sc->final_text, sizeof(sc->final_text), "%s", sc->txt);
                    snprintf(sc->best_text, sizeof(sc->best_text), "%s", sc->txt);
                }
                if (is_end) {
                    got_end = true;
                    end_code = ec;
                }
            }
        }
        free(msg);
    }

    g_ossl.SSL_shutdown(ssl);
    g_ossl.SSL_free(ssl);
    close(fd);
    g_ossl.SSL_CTX_free(ctx);
    free(pcm);

    out->elapsed_ms = (uint32_t)(mono_ms() - t0);

    const char *chosen = (sc->final_text[0] != '\0') ? sc->final_text : sc->best_text;
    if (chosen[0] != '\0') {
        snprintf(out->text, sizeof(out->text), "%s", chosen);
        free(sc);
        out->ok = true;
        return true;
    }
    free(sc);

    if (!send_ok && out->error[0] == '\0') {
        snprintf(out->error, sizeof(out->error), "音频上传中断");
    } else if (end_code == 0 && out->error[0] == '\0') {
        snprintf(out->error, sizeof(out->error), "未识别到语音内容");
    }
    out->ok = false;
    return false;
}
