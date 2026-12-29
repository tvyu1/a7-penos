#include "a7os/scanner.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define A7_SCAN_LED_PATH        "/sys/class/leds/white/brightness"
#define A7_SCAN_MCU_BRIDGE_PATH "/dev/mcu_bridge"
#define A7_MCU_IOC_NOTIFY_DONE  0x40046005u
#define A7_SCAN_BUF_COUNT       6

/* Official Stock A SC2356 sensor ioctl & V4L2 controls (verified from libcam_core/sensor) */
#define A7_RKMODULE_SENSOR_WINDOW 0xc01456e9u
#define A7_V4L2_CID_EXPOSURE      0x00980911u
#define A7_V4L2_CID_HFLIP         0x00980914u
#define A7_V4L2_CID_VFLIP         0x00980915u
#define A7_V4L2_CID_ANALOGUE_GAIN 0x009e0903u

typedef struct {
    uint32_t mode;   /* 0 = SET, 3 = DUMP */
    uint32_t left;
    uint32_t top;
    uint32_t width;
    uint32_t height;
} rkmodule_sensor_window_t;

typedef struct {
    void    *ptr;
    size_t   length;
    bool     queued;
} scan_buf_t;

struct a7_scanner {
    int        fd;
    char       dev_path[32];
    a7_scanner_calib_t calib;
    uint32_t   buf_type;     /* V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE or SINGLE */
    bool       is_mplane;
    uint32_t   width;
    uint32_t   height;
    uint32_t   stride;
    uint32_t   fourcc;
    bool       streaming;
    uint32_t   buf_count;
    scan_buf_t bufs[A7_SCAN_BUF_COUNT];
};

static bool ascii_isdigit(unsigned char c) {
    return c >= '0' && c <= '9';
}

static bool parse_cmdline_u32(const char *cmdline, const char *key, uint32_t *out) {
    if (!cmdline || !key || !out) {
        return false;
    }
    size_t klen = strlen(key);
    const char *p = cmdline;
    while ((p = strstr(p, key)) != NULL) {
        if (p == cmdline || p[-1] == ' ' || p[-1] == '\t') {
            const char *v = p + klen;
            if (*v == '=' && ascii_isdigit((unsigned char)v[1])) {
                char *endp = NULL;
                unsigned long val = strtoul(v + 1, &endp, 0);
                if (endp && endp != v + 1) {
                    *out = (uint32_t)val;
                    return true;
                }
            }
        }
        p += klen;
    }
    return false;
}

bool a7_scanner_parse_cmdline_calib(const char *cmdline, a7_scanner_calib_t *out) {
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->width = 288;
    out->height = 360;
    out->win_left = 312;
    out->win_top = 120;
    out->fps = 100;
    out->led_default = 20;
    out->mirror_flip = 3;
    out->exposure = 65;
    out->analogue_gain = 52;

    if (!cmdline) {
        return false;
    }

    bool any = false;
    uint32_t v = 0;
    if (parse_cmdline_u32(cmdline, "rk_cam_w", &v) && v >= 32 && v <= 4096) {
        out->width = v;
        any = true;
    }
    if (parse_cmdline_u32(cmdline, "rk_cam_h", &v) && v >= 32 && v <= 4096) {
        out->height = v;
        any = true;
    }
    if (parse_cmdline_u32(cmdline, "rk_cam_win_left", &v)) {
        out->win_left = v;
        any = true;
    }
    if (parse_cmdline_u32(cmdline, "rk_cam_win_top", &v)) {
        out->win_top = v;
        any = true;
    }
    if (parse_cmdline_u32(cmdline, "rk_cam_fps", &v) && v > 0 && v <= 300) {
        out->fps = v;
        any = true;
    }
    if (parse_cmdline_u32(cmdline, "rk_led_value", &v)) {
        out->led_default = (uint8_t)(v > 255u ? 255u : v);
        any = true;
    }
    if (parse_cmdline_u32(cmdline, "rk_cam_mirror_flip", &v)) {
        out->mirror_flip = (uint8_t)(v & 0x3u);
        any = true;
    }
    return any;
}

void a7_scanner_y8_to_rgb565_thumb(const uint8_t *y8,
                                   uint32_t src_w, uint32_t src_h,
                                   uint32_t src_stride,
                                   uint16_t *dst_rgb565,
                                   int dst_w, int dst_h) {
    if (!y8 || !dst_rgb565 || src_w == 0 || src_h == 0 || dst_w <= 0 || dst_h <= 0) {
        return;
    }
    if (src_stride < src_w) {
        src_stride = src_w;
    }
    for (int dy = 0; dy < dst_h; dy++) {
        uint32_t sy = (uint32_t)(((uint64_t)dy * src_h) / (uint64_t)dst_h);
        if (sy >= src_h) {
            sy = src_h - 1;
        }
        const uint8_t *row = y8 + (size_t)sy * src_stride;
        uint16_t *out_row = dst_rgb565 + (size_t)dy * (size_t)dst_w;
        for (int dx = 0; dx < dst_w; dx++) {
            uint32_t sx = (uint32_t)(((uint64_t)dx * src_w) / (uint64_t)dst_w);
            if (sx >= src_w) {
                sx = src_w - 1;
            }
            uint8_t g = row[sx];
            out_row[dx] = (uint16_t)((((uint16_t)(g >> 3)) << 11) |
                                     (((uint16_t)(g >> 2)) << 5)  |
                                     ((uint16_t)(g >> 3)));
        }
    }
}

static bool read_small_file(const char *path, char *buf, size_t sz) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (buf && sz > 0) {
            buf[0] = '\0';
        }
        return false;
    }
    ssize_t n = read(fd, buf, sz - 1);
    close(fd);
    if (n <= 0) {
        buf[0] = '\0';
        return false;
    }
    buf[n] = '\0';
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) {
        buf[--n] = '\0';
    }
    return true;
}

bool a7_scanner_probe_calib(a7_scanner_calib_t *out) {
    if (!out) {
        return false;
    }
    char cmdline[1024];
    if (read_small_file("/proc/cmdline", cmdline, sizeof(cmdline))) {
        (void)a7_scanner_parse_cmdline_calib(cmdline, out);
    } else {
        (void)a7_scanner_parse_cmdline_calib(NULL, out);
    }

    /* Scan /sys/class/video4linux/video0..24:
     * Prefer stream_cif_mipi_id0 (/dev/video0, direct 8-bit GREY without ISP IQ daemon),
     * fallback to rkisp_mainpath (/dev/video11, NV12). */
    for (int i = 0; i < 25; i++) {
        char sys_path[80];
        char name[64];
        snprintf(sys_path, sizeof(sys_path), "/sys/class/video4linux/video%d/name", i);
        if (!read_small_file(sys_path, name, sizeof(name))) {
            continue;
        }
        if (strcmp(name, "stream_cif_mipi_id0") == 0 && out->video_dev[0] == '\0') {
            snprintf(out->video_dev, sizeof(out->video_dev), "/dev/video%d", i);
        } else if (strcmp(name, "rkisp_mainpath") == 0 && out->fallback_dev[0] == '\0') {
            snprintf(out->fallback_dev, sizeof(out->fallback_dev), "/dev/video%d", i);
        }
    }

    if (out->video_dev[0] == '\0' && out->fallback_dev[0] != '\0') {
        snprintf(out->video_dev, sizeof(out->video_dev), "%s", out->fallback_dev);
        out->fallback_dev[0] = '\0';
    }

    for (int i = 0; i < 10; i++) {
        char sys_path[80];
        char name[64];
        snprintf(sys_path, sizeof(sys_path), "/sys/class/video4linux/v4l-subdev%d/name", i);
        if (!read_small_file(sys_path, name, sizeof(name))) {
            continue;
        }
        if (strstr(name, "sc2356") != NULL) {
            snprintf(out->subdev, sizeof(out->subdev), "/dev/v4l-subdev%d", i);
            break;
        }
    }

    return out->video_dev[0] != '\0';
}

int a7_scanner_get_led(void) {
    char buf[32];
    if (!read_small_file(A7_SCAN_LED_PATH, buf, sizeof(buf))) {
        return 0;
    }
    int v = (int)strtol(buf, NULL, 10);
    if (v < 0) v = 0;
    if (v > 255) v = 255;
    return v;
}

bool a7_scanner_set_led(int brightness) {
    if (brightness < 0) brightness = 0;
    if (brightness > 255) brightness = 255;

    int fd = open(A7_SCAN_LED_PATH, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    char buf[16];
    int n = snprintf(buf, sizeof(buf), "%d\n", brightness);
    size_t sent = 0;
    bool ok = (n > 0);
    while (ok && sent < (size_t)n) {
        ssize_t w = write(fd, buf + sent, (size_t)n - sent);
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
    close(fd);
    return ok;
}

static int xioctl(int fd, unsigned long req, void *arg) {
    int rc;
    do {
        rc = ioctl(fd, req, arg);
    } while (rc < 0 && errno == EINTR);
    return rc;
}

static bool set_v4l2_ctrl(int fd, uint32_t cid, int32_t val) {
    struct v4l2_control ctrl;
    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.id = cid;
    ctrl.value = val;
    return xioctl(fd, VIDIOC_S_CTRL, &ctrl) == 0;
}

bool a7_scanner_apply_sensor_calib(const a7_scanner_calib_t *cfg) {
    if (!cfg || cfg->subdev[0] == '\0') {
        return false;
    }
    int sfd = open(cfg->subdev, O_RDWR | O_CLOEXEC);
    if (sfd < 0) {
        return false;
    }

    bool any_ok = false;

    /* 1. Apply factory-calibrated sensor crop window (SC2356) */
    if (cfg->width > 0 && cfg->height > 0) {
        rkmodule_sensor_window_t win;
        win.mode = 0; /* SET */
        win.left = cfg->win_left;
        win.top = cfg->win_top;
        win.width = cfg->width;
        win.height = cfg->height;
        if (xioctl(sfd, A7_RKMODULE_SENSOR_WINDOW, &win) == 0) {
            any_ok = true;
        }
    }

    /* 2. Apply Stock A fixed exposure & analogue gain for close-range white LED */
    if (cfg->exposure > 0) {
        if (set_v4l2_ctrl(sfd, A7_V4L2_CID_EXPOSURE, cfg->exposure)) {
            any_ok = true;
        }
    }
    if (cfg->analogue_gain > 0) {
        if (set_v4l2_ctrl(sfd, A7_V4L2_CID_ANALOGUE_GAIN, cfg->analogue_gain)) {
            any_ok = true;
        }
    }

    /* 3. Apply HFLIP / VFLIP from rk_cam_mirror_flip (Y09 = 3 => both 1) */
    if (set_v4l2_ctrl(sfd, A7_V4L2_CID_HFLIP, (cfg->mirror_flip & 1u) ? 1 : 0)) {
        any_ok = true;
    }
    if (set_v4l2_ctrl(sfd, A7_V4L2_CID_VFLIP, (cfg->mirror_flip & 2u) ? 1 : 0)) {
        any_ok = true;
    }

    close(sfd);
    return any_ok;
}

static bool open_device_node(a7_scanner_t *sc, const char *dev_path,
                             uint32_t want_w, uint32_t want_h) {
    int fd = open(dev_path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }

    struct v4l2_capability cap;
    memset(&cap, 0, sizeof(cap));
    if (xioctl(fd, VIDIOC_QUERYCAP, &cap) < 0) {
        close(fd);
        return false;
    }

    uint32_t dcaps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS)
                         ? cap.device_caps
                         : cap.capabilities;
    if (dcaps & V4L2_CAP_VIDEO_CAPTURE_MPLANE) {
        sc->is_mplane = true;
        sc->buf_type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    } else if (dcaps & V4L2_CAP_VIDEO_CAPTURE) {
        sc->is_mplane = false;
        sc->buf_type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    } else {
        close(fd);
        return false;
    }

    struct v4l2_format fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = sc->buf_type;

    if (xioctl(fd, VIDIOC_G_FMT, &fmt) < 0) {
        close(fd);
        return false;
    }

    if (sc->is_mplane) {
        if (want_w > 0 && want_h > 0) {
            fmt.fmt.pix_mp.width = want_w;
            fmt.fmt.pix_mp.height = want_h;
        }
        /* Keep driver's default GREY (rkcif) or NV12 (rkisp_mainpath) */
        if (fmt.fmt.pix_mp.pixelformat == 0) {
            fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12;
        }
        fmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
        if (xioctl(fd, VIDIOC_S_FMT, &fmt) < 0) {
            /* Fall back to existing G_FMT if driver rejects S_FMT */
            memset(&fmt, 0, sizeof(fmt));
            fmt.type = sc->buf_type;
            if (xioctl(fd, VIDIOC_G_FMT, &fmt) < 0) {
                close(fd);
                return false;
            }
        }
        sc->width = fmt.fmt.pix_mp.width;
        sc->height = fmt.fmt.pix_mp.height;
        sc->stride = fmt.fmt.pix_mp.plane_fmt[0].bytesperline;
        sc->fourcc = fmt.fmt.pix_mp.pixelformat;
    } else {
        if (want_w > 0 && want_h > 0) {
            fmt.fmt.pix.width = want_w;
            fmt.fmt.pix.height = want_h;
        }
        fmt.fmt.pix.field = V4L2_FIELD_NONE;
        (void)xioctl(fd, VIDIOC_S_FMT, &fmt);
        sc->width = fmt.fmt.pix.width;
        sc->height = fmt.fmt.pix.height;
        sc->stride = fmt.fmt.pix.bytesperline;
        sc->fourcc = fmt.fmt.pix.pixelformat;
    }

    if (sc->stride < sc->width) {
        sc->stride = sc->width;
    }

    struct v4l2_requestbuffers req;
    memset(&req, 0, sizeof(req));
    req.count = A7_SCAN_BUF_COUNT;
    req.type = sc->buf_type;
    req.memory = V4L2_MEMORY_MMAP;
    if (xioctl(fd, VIDIOC_REQBUFS, &req) < 0 || req.count == 0) {
        close(fd);
        return false;
    }
    if (req.count > A7_SCAN_BUF_COUNT) {
        req.count = A7_SCAN_BUF_COUNT;
    }

    sc->fd = fd;
    sc->buf_count = req.count;
    snprintf(sc->dev_path, sizeof(sc->dev_path), "%s", dev_path);

    for (uint32_t i = 0; i < sc->buf_count; i++) {
        struct v4l2_buffer buf;
        struct v4l2_plane planes[VIDEO_MAX_PLANES];
        memset(&buf, 0, sizeof(buf));
        memset(planes, 0, sizeof(planes));
        buf.type = sc->buf_type;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        if (sc->is_mplane) {
            buf.m.planes = planes;
            buf.length = 1;
        }
        if (xioctl(fd, VIDIOC_QUERYBUF, &buf) < 0) {
            return false;
        }
        size_t len = sc->is_mplane ? planes[0].length : buf.length;
        off_t off = sc->is_mplane ? (off_t)planes[0].m.mem_offset : (off_t)buf.m.offset;
        void *ptr = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, off);
        if (ptr == MAP_FAILED) {
            return false;
        }
        sc->bufs[i].ptr = ptr;
        sc->bufs[i].length = len;
        sc->bufs[i].queued = false;
    }

    return true;
}

static void unmap_buffers(a7_scanner_t *sc) {
    if (!sc) {
        return;
    }
    for (uint32_t i = 0; i < A7_SCAN_BUF_COUNT; i++) {
        if (sc->bufs[i].ptr && sc->bufs[i].ptr != MAP_FAILED) {
            munmap(sc->bufs[i].ptr, sc->bufs[i].length);
        }
        sc->bufs[i].ptr = NULL;
        sc->bufs[i].length = 0;
        sc->bufs[i].queued = false;
    }
    if (sc->fd >= 0) {
        close(sc->fd);
        sc->fd = -1;
    }
    sc->buf_count = 0;
    sc->streaming = false;
}

static pthread_once_t g_mcu_release_once = PTHREAD_ONCE_INIT;

static void do_release_mcu_bridge(void) {
    int fd = open(A7_SCAN_MCU_BRIDGE_PATH, O_RDWR | O_CLOEXEC);
    if (fd >= 0) {
        (void)xioctl(fd, A7_MCU_IOC_NOTIFY_DONE, NULL);
        close(fd);
        usleep(120000); /* Give RISC-V MCU 120ms to release amp-shared i2c4 */
    }
}

static void release_mcu_bridge_once(void) {
    (void)pthread_once(&g_mcu_release_once, do_release_mcu_bridge);
}

a7_scanner_t *a7_scanner_open(const a7_scanner_calib_t *cfg) {
    release_mcu_bridge_once();

    a7_scanner_calib_t local;
    if (cfg) {
        local = *cfg;
    } else {
        if (!a7_scanner_probe_calib(&local)) {
            return NULL;
        }
    }

    a7_scanner_t *sc = (a7_scanner_t *)calloc(1, sizeof(*sc));
    if (!sc) {
        return NULL;
    }
    sc->fd = -1;
    sc->calib = local;

    if (local.video_dev[0] != '\0' &&
        open_device_node(sc, local.video_dev, local.width, local.height)) {
        (void)a7_scanner_apply_sensor_calib(&sc->calib);
        return sc;
    }
    unmap_buffers(sc);

    if (local.fallback_dev[0] != '\0' &&
        open_device_node(sc, local.fallback_dev, local.width, local.height)) {
        (void)a7_scanner_apply_sensor_calib(&sc->calib);
        return sc;
    }
    unmap_buffers(sc);
    free(sc);
    return NULL;
}

static bool queue_buf(a7_scanner_t *sc, uint32_t idx) {
    if (!sc || sc->fd < 0 || idx >= sc->buf_count) {
        return false;
    }
    struct v4l2_buffer buf;
    struct v4l2_plane planes[VIDEO_MAX_PLANES];
    memset(&buf, 0, sizeof(buf));
    memset(planes, 0, sizeof(planes));
    buf.type = sc->buf_type;
    buf.memory = V4L2_MEMORY_MMAP;
    buf.index = idx;
    if (sc->is_mplane) {
        buf.m.planes = planes;
        buf.length = 1;
        planes[0].length = (uint32_t)sc->bufs[idx].length;
    }
    if (xioctl(sc->fd, VIDIOC_QBUF, &buf) < 0) {
        return false;
    }
    sc->bufs[idx].queued = true;
    return true;
}

bool a7_scanner_start(a7_scanner_t *sc) {
    if (!sc || sc->fd < 0) {
        return false;
    }
    if (sc->streaming) {
        return true;
    }
    for (uint32_t i = 0; i < sc->buf_count; i++) {
        if (!sc->bufs[i].queued && !queue_buf(sc, i)) {
            return false;
        }
    }
    int type = (int)sc->buf_type;
    if (xioctl(sc->fd, VIDIOC_STREAMON, &type) < 0) {
        return false;
    }
    sc->streaming = true;
    /* Re-apply SC2356 exposure, gain, flip, and crop after STREAMON */
    (void)a7_scanner_apply_sensor_calib(&sc->calib);
    return true;
}

bool a7_scanner_grab(a7_scanner_t *sc, a7_scanner_frame_t *frame, int timeout_ms) {
    if (!sc || !frame || sc->fd < 0 || !sc->streaming) {
        return false;
    }

    struct pollfd pfd;
    pfd.fd = sc->fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    int prc;
    do {
        prc = poll(&pfd, 1, timeout_ms);
    } while (prc < 0 && errno == EINTR);
    if (prc <= 0 || (pfd.revents & POLLIN) == 0) {
        return false;
    }

    struct v4l2_buffer buf;
    struct v4l2_plane planes[VIDEO_MAX_PLANES];
    memset(&buf, 0, sizeof(buf));
    memset(planes, 0, sizeof(planes));
    buf.type = sc->buf_type;
    buf.memory = V4L2_MEMORY_MMAP;
    if (sc->is_mplane) {
        buf.m.planes = planes;
        buf.length = 1;
    }

    if (xioctl(sc->fd, VIDIOC_DQBUF, &buf) < 0) {
        return false;
    }
    if (buf.index >= sc->buf_count) {
        return false;
    }

    sc->bufs[buf.index].queued = false;
    frame->data = (const uint8_t *)sc->bufs[buf.index].ptr;
    frame->bytesused = sc->is_mplane ? planes[0].bytesused : buf.bytesused;
    if (frame->bytesused == 0) {
        frame->bytesused = (uint32_t)sc->bufs[buf.index].length;
    }
    frame->width = sc->width;
    frame->height = sc->height;
    frame->stride = sc->stride;
    frame->fourcc = sc->fourcc;
    frame->timestamp_us = (uint64_t)buf.timestamp.tv_sec * 1000000ULL +
                          (uint64_t)buf.timestamp.tv_usec;
    frame->buf_index = (int)buf.index;
    return true;
}

void a7_scanner_release(a7_scanner_t *sc, const a7_scanner_frame_t *frame) {
    if (!sc || !frame || frame->buf_index < 0) {
        return;
    }
    (void)queue_buf(sc, (uint32_t)frame->buf_index);
}

void a7_scanner_stop(a7_scanner_t *sc) {
    if (!sc || sc->fd < 0 || !sc->streaming) {
        return;
    }
    int type = (int)sc->buf_type;
    (void)xioctl(sc->fd, VIDIOC_STREAMOFF, &type);
    sc->streaming = false;
    for (uint32_t i = 0; i < sc->buf_count; i++) {
        sc->bufs[i].queued = false;
    }
}

void a7_scanner_close(a7_scanner_t *sc) {
    if (!sc) {
        return;
    }
    a7_scanner_stop(sc);
    unmap_buffers(sc);
    free(sc);
}

bool a7_scanner_is_streaming(const a7_scanner_t *sc) {
    return sc ? sc->streaming : false;
}

const char *a7_scanner_active_dev(const a7_scanner_t *sc) {
    return (sc && sc->dev_path[0] != '\0') ? sc->dev_path : "";
}

bool a7_scanner_save_pgm(const a7_scanner_frame_t *frame, const char *path) {
    if (!frame || !frame->data || !path || frame->width == 0 || frame->height == 0) {
        return false;
    }
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        return false;
    }
    if (fprintf(fp, "P5\n%u %u\n255\n", frame->width, frame->height) < 0) {
        fclose(fp);
        (void)unlink(path);
        return false;
    }
    uint32_t stride = (frame->stride >= frame->width) ? frame->stride : frame->width;
    for (uint32_t y = 0; y < frame->height; y++) {
        const uint8_t *row = frame->data + (size_t)y * stride;
        if (fwrite(row, 1, frame->width, fp) != frame->width) {
            fclose(fp);
            (void)unlink(path);
            return false;
        }
    }
    if (fclose(fp) != 0) {
        (void)unlink(path);
        return false;
    }
    return true;
}

bool a7_scanner_capture_once(const char *pgm_path,
                             int led_brightness,
                             int timeout_ms,
                             uint32_t *out_w,
                             uint32_t *out_h) {
    if (!pgm_path || pgm_path[0] == '\0') {
        return false;
    }
    if (timeout_ms <= 0) {
        timeout_ms = 1200;
    }

    a7_scanner_calib_t calib;
    if (!a7_scanner_probe_calib(&calib)) {
        return false;
    }

    int prev_led = a7_scanner_get_led();
    int use_led = (led_brightness >= 0) ? led_brightness : (int)calib.led_default;
    if (use_led > 0) {
        (void)a7_scanner_set_led(use_led);
    }

    a7_scanner_t *sc = a7_scanner_open(&calib);
    if (!sc) {
        (void)a7_scanner_set_led(prev_led);
        return false;
    }

    bool ok = false;
    if (a7_scanner_start(sc)) {
        /* Re-apply exposure/gain/flip after STREAMON (some Rockchip sensor drivers
         * reset flip/expo registers on stream start) and discard warmup frames. */
        (void)a7_scanner_apply_sensor_calib(&calib);
        a7_scanner_frame_t f;
        for (int i = 0; i < 6; i++) {
            memset(&f, 0, sizeof(f));
            if (!a7_scanner_grab(sc, &f, timeout_ms)) {
                break;
            }
            if (i == 5) {
                ok = a7_scanner_save_pgm(&f, pgm_path);
                if (ok) {
                    if (out_w) *out_w = f.width;
                    if (out_h) *out_h = f.height;
                }
            }
            a7_scanner_release(sc, &f);
        }
    }

    a7_scanner_close(sc);
    (void)a7_scanner_set_led(prev_led);
    return ok;
}
