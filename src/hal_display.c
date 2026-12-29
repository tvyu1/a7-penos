#include "hal_display.h"
#include "hal_rotate.h"
#include "sys_log.h"

#include <drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#define A7_DISPLAY_BUF_COUNT   2
#define A7_DISPLAY_DEFAULT_DEV "/dev/dri/card0"
#define A7_BL_POWER_PATH       "/sys/class/backlight/backlight/bl_power"
#define A7_TP_SUSPEND_PATH     "/sys/kernel/touchscreen/tp_suspend"
#define A7_LVGL_DRAW_LINES     172 /* Full 640x172 RGB565 single-pass buffer (~215 KiB) */

struct a7_display {
    int fd;
    uint32_t conn_id;
    uint32_t crtc_id;
    uint32_t dpms_prop_id;
    bool has_dpms_prop;
    drmModeModeInfo mode;

    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint64_t fb_size;

    uint32_t dumb_handle[A7_DISPLAY_BUF_COUNT];
    uint32_t fb_id[A7_DISPLAY_BUF_COUNT];
    uint8_t *buf_map[A7_DISPLAY_BUF_COUNT];
    int front_buf;

    uint8_t *phys_stage;

    lv_display_t *lv_disp;
    uint8_t *lv_draw_buf;

    bool screen_on;
    bool painted;
    bool released;
    bool need_modeset;
    bool flip_pending;
    bool page_flip_unsupported;

    bool cur_dirty_valid;
    int  cur_dirty_y1;
    int  cur_dirty_y2;
    bool prev_dirty_valid;
    int  prev_dirty_y1;
    int  prev_dirty_y2;
};

static uint64_t display_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

static bool write_sysfs_str(const char *path, const char *val) {
    if (!path || !val) {
        return false;
    }
    int sfd = open(path, O_WRONLY | O_CLOEXEC);
    if (sfd < 0) {
        return false;
    }

    size_t len = strlen(val);
    size_t written = 0;
    while (written < len) {
        ssize_t n = write(sfd, val + written, len - written);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            close(sfd);
            return false;
        }
        written += (size_t)n;
    }

    close(sfd);
    return true;
}

static drmModeConnectorPtr pick_connector(int fd, const drmModeRes *res) {
    drmModeConnectorPtr fallback = NULL;

    for (int i = 0; i < res->count_connectors; i++) {
        drmModeConnectorPtr conn = drmModeGetConnector(fd, res->connectors[i]);
        if (!conn) {
            continue;
        }
        if (conn->connection != DRM_MODE_CONNECTED || conn->count_modes <= 0) {
            drmModeFreeConnector(conn);
            continue;
        }
        if (conn->connector_type == DRM_MODE_CONNECTOR_DPI) {
            if (fallback) {
                drmModeFreeConnector(fallback);
            }
            return conn;
        }
        if (!fallback) {
            fallback = conn;
        } else {
            drmModeFreeConnector(conn);
        }
    }

    return fallback;
}

static void pick_mode(const drmModeConnector *conn, drmModeModeInfo *out_mode) {
    for (int i = 0; i < conn->count_modes; i++) {
        if (conn->modes[i].hdisplay == A7_PHYS_W &&
            conn->modes[i].vdisplay == A7_PHYS_H) {
            *out_mode = conn->modes[i];
            return;
        }
    }

    for (int i = 0; i < conn->count_modes; i++) {
        if ((conn->modes[i].type & DRM_MODE_TYPE_PREFERRED) != 0) {
            *out_mode = conn->modes[i];
            return;
        }
    }

    *out_mode = conn->modes[0];
}

static uint32_t find_crtc_from_encoder(const drmModeRes *res,
                                       const drmModeEncoder *enc) {
    if (!enc) {
        return 0;
    }
    if (enc->crtc_id != 0) {
        return enc->crtc_id;
    }
    for (int j = 0; j < res->count_crtcs; j++) {
        if ((enc->possible_crtcs & (1u << (unsigned)j)) != 0u) {
            return res->crtcs[j];
        }
    }
    return 0;
}

static uint32_t pick_crtc(int fd, const drmModeRes *res,
                          const drmModeConnector *conn) {
    if (conn->encoder_id != 0) {
        drmModeEncoderPtr enc = drmModeGetEncoder(fd, conn->encoder_id);
        uint32_t crtc_id = find_crtc_from_encoder(res, enc);
        if (enc) {
            drmModeFreeEncoder(enc);
        }
        if (crtc_id != 0) {
            return crtc_id;
        }
    }

    for (int i = 0; i < conn->count_encoders; i++) {
        drmModeEncoderPtr enc = drmModeGetEncoder(fd, conn->encoders[i]);
        uint32_t crtc_id = find_crtc_from_encoder(res, enc);
        if (enc) {
            drmModeFreeEncoder(enc);
        }
        if (crtc_id != 0) {
            return crtc_id;
        }
    }

    return 0;
}

static bool find_dpms_prop(int fd, uint32_t conn_id, uint32_t *out_prop_id) {
    drmModeObjectPropertiesPtr props =
        drmModeObjectGetProperties(fd, conn_id, DRM_MODE_OBJECT_CONNECTOR);
    if (!props) {
        return false;
    }

    bool found = false;
    for (uint32_t i = 0; i < props->count_props; i++) {
        drmModePropertyPtr prop = drmModeGetProperty(fd, props->props[i]);
        if (!prop) {
            continue;
        }
        if (strcmp(prop->name, "DPMS") == 0) {
            *out_prop_id = prop->prop_id;
            found = true;
            drmModeFreeProperty(prop);
            break;
        }
        drmModeFreeProperty(prop);
    }

    drmModeFreeObjectProperties(props);
    return found;
}

static bool create_dumb_buffer(a7_display_t *d, int slot) {
    struct drm_mode_create_dumb creq;
    memset(&creq, 0, sizeof(creq));
    creq.width = d->width;
    creq.height = d->height;
    creq.bpp = 16;

    if (drmIoctl(d->fd, DRM_IOCTL_MODE_CREATE_DUMB, &creq) < 0) {
        return false;
    }

    d->dumb_handle[slot] = creq.handle;

    if (creq.pitch < (uint32_t)(A7_PHYS_W * 2) ||
        creq.size < (uint64_t)creq.pitch * (uint64_t)d->height) {
        return false;
    }

    if (slot == 0) {
        d->pitch = creq.pitch;
        d->fb_size = creq.size;
    } else if (creq.pitch != d->pitch || creq.size != d->fb_size) {
        return false;
    }

    uint32_t handles[4] = { creq.handle, 0, 0, 0 };
    uint32_t pitches[4] = { creq.pitch, 0, 0, 0 };
    uint32_t offsets[4] = { 0, 0, 0, 0 };

    if (drmModeAddFB2(d->fd, d->width, d->height, DRM_FORMAT_RGB565,
                      handles, pitches, offsets, &d->fb_id[slot], 0) != 0) {
        if (drmModeAddFB(d->fd, d->width, d->height, 16, 16,
                         creq.pitch, creq.handle, &d->fb_id[slot]) != 0) {
            return false;
        }
    }

    struct drm_mode_map_dumb mreq;
    memset(&mreq, 0, sizeof(mreq));
    mreq.handle = creq.handle;
    if (drmIoctl(d->fd, DRM_IOCTL_MODE_MAP_DUMB, &mreq) < 0) {
        return false;
    }

    void *mapped = mmap(NULL, (size_t)creq.size, PROT_READ | PROT_WRITE,
                        MAP_SHARED, d->fd, (off_t)mreq.offset);
    if (mapped == MAP_FAILED) {
        return false;
    }

    d->buf_map[slot] = (uint8_t *)mapped;
    memset(d->buf_map[slot], 0, (size_t)creq.size);
    return true;
}

static void drm_page_flip_handler(int fd, unsigned int frame,
                                  unsigned int sec, unsigned int usec,
                                  void *data) {
    (void)fd;
    (void)frame;
    (void)sec;
    (void)usec;
    a7_display_t *d = (a7_display_t *)data;
    if (d) {
        d->flip_pending = false;
    }
}

static void wait_pending_flip(a7_display_t *d, int timeout_ms) {
    if (!d || d->fd < 0 || !d->flip_pending) {
        return;
    }

    drmEventContext evctx;
    memset(&evctx, 0, sizeof(evctx));
    evctx.version = DRM_EVENT_CONTEXT_VERSION;
    evctx.page_flip_handler = drm_page_flip_handler;

    uint64_t deadline = display_now_ms() +
                        (uint64_t)(timeout_ms > 0 ? timeout_ms : 1);

    while (d->flip_pending) {
        uint64_t now = display_now_ms();
        if (now >= deadline) {
            /* Timed out waiting for VSync event; clear flag so UI never deadlocks */
            d->flip_pending = false;
            break;
        }

        int rem_ms = (int)(deadline - now);
        struct pollfd pfd;
        pfd.fd = d->fd;
        pfd.events = POLLIN;
        pfd.revents = 0;

        int rc = poll(&pfd, 1, rem_ms);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            d->flip_pending = false;
            break;
        }
        if (rc == 0) {
            d->flip_pending = false;
            break;
        }
        if ((pfd.revents & POLLIN) != 0) {
            (void)drmHandleEvent(d->fd, &evctx);
        } else if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            d->flip_pending = false;
            break;
        }
    }
}

static void copy_phys_rows(a7_display_t *d, int dst_slot, int y1, int y2) {
    if (y1 < 0) y1 = 0;
    if (y2 >= (int)d->height) y2 = (int)d->height - 1;
    if (y2 < y1) {
        return;
    }
    size_t off = (size_t)y1 * (size_t)d->pitch;
    size_t bytes = (size_t)(y2 - y1 + 1) * (size_t)d->pitch;
    if (off + bytes > (size_t)d->fb_size) {
        bytes = (size_t)d->fb_size - off;
    }
    memcpy(d->buf_map[dst_slot] + off, d->phys_stage + off, bytes);
}

static void present_frame(a7_display_t *d) {
    if (!d || d->fd < 0 || d->released || !d->screen_on) {
        return;
    }

    if (d->need_modeset || !d->painted) {
        wait_pending_flip(d, 35);
        int target = d->front_buf;
        memcpy(d->buf_map[target], d->phys_stage, (size_t)d->fb_size);
        memcpy(d->buf_map[1 - target], d->phys_stage, (size_t)d->fb_size);
        int rc = drmModeSetCrtc(d->fd, d->crtc_id, d->fb_id[target], 0, 0,
                                &d->conn_id, 1, &d->mode);
        a7_logf("DRM", "SetCrtc fb=%u buf=%d rc=%d",
                (unsigned)d->fb_id[target], target, rc);
        if (rc == 0) {
            d->painted = true;
            d->need_modeset = false;
            d->flip_pending = false;
            d->cur_dirty_valid = false;
            d->prev_dirty_valid = false;
        }
        return;
    }

    if (!d->page_flip_unsupported) {
        wait_pending_flip(d, 35);
        int back = 1 - d->front_buf;

        if (d->cur_dirty_valid || d->prev_dirty_valid) {
            int cy1 = d->cur_dirty_valid ? d->cur_dirty_y1 : d->prev_dirty_y1;
            int cy2 = d->cur_dirty_valid ? d->cur_dirty_y2 : d->prev_dirty_y2;
            if (d->prev_dirty_valid) {
                if (d->prev_dirty_y1 < cy1) cy1 = d->prev_dirty_y1;
                if (d->prev_dirty_y2 > cy2) cy2 = d->prev_dirty_y2;
            }
            copy_phys_rows(d, back, cy1, cy2);
        } else {
            memcpy(d->buf_map[back], d->phys_stage, (size_t)d->fb_size);
        }

        int rc = drmModePageFlip(d->fd, d->crtc_id, d->fb_id[back],
                                 DRM_MODE_PAGE_FLIP_EVENT, d);
        if (rc == 0) {
            d->front_buf = back;
            d->flip_pending = true;
            d->prev_dirty_valid = d->cur_dirty_valid;
            d->prev_dirty_y1 = d->cur_dirty_y1;
            d->prev_dirty_y2 = d->cur_dirty_y2;
            d->cur_dirty_valid = false;
            return;
        }
        if (rc == -EBUSY || (rc == -1 && errno == EBUSY)) {
            d->flip_pending = true;
            wait_pending_flip(d, 35);
            rc = drmModePageFlip(d->fd, d->crtc_id, d->fb_id[back],
                                 DRM_MODE_PAGE_FLIP_EVENT, d);
            if (rc == 0) {
                d->front_buf = back;
                d->flip_pending = true;
                d->prev_dirty_valid = d->cur_dirty_valid;
                d->prev_dirty_y1 = d->cur_dirty_y1;
                d->prev_dirty_y2 = d->cur_dirty_y2;
                d->cur_dirty_valid = false;
                return;
            }
        }
        /* Driver refused PageFlip: switch permanently to flicker-free in-place
         * front-buffer update instead of triggering full SetCrtc modesets. */
        a7_logf("DRM", "PageFlip unsupported (rc=%d errno=%d), falling back to front-buf",
                rc, errno);
        d->page_flip_unsupported = true;
        d->flip_pending = false;
    }

    if (d->cur_dirty_valid) {
        copy_phys_rows(d, d->front_buf, d->cur_dirty_y1, d->cur_dirty_y2);
        d->cur_dirty_valid = false;
    } else {
        memcpy(d->buf_map[d->front_buf], d->phys_stage, (size_t)d->fb_size);
    }
    (void)drmModeDirtyFB(d->fd, d->fb_id[d->front_buf], NULL, 0);
}

static void lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area,
                          uint8_t *px_map) {
    a7_display_t *d = (a7_display_t *)lv_display_get_user_data(disp);
    if (d && !d->released) {
        hal_rotate_rgb565_270((const uint16_t *)px_map,
                              area->x1, area->y1, area->x2, area->y2,
                              d->phys_stage, d->pitch);

        int cx1 = area->x1 < 0 ? 0 : area->x1;
        int cx2 = area->x2 >= A7_LOGICAL_W ? (A7_LOGICAL_W - 1) : area->x2;
        if (cx1 <= cx2) {
            int py1 = (A7_LOGICAL_W - 1) - cx2;
            int py2 = (A7_LOGICAL_W - 1) - cx1;
            if (!d->cur_dirty_valid) {
                d->cur_dirty_valid = true;
                d->cur_dirty_y1 = py1;
                d->cur_dirty_y2 = py2;
            } else {
                if (py1 < d->cur_dirty_y1) d->cur_dirty_y1 = py1;
                if (py2 > d->cur_dirty_y2) d->cur_dirty_y2 = py2;
            }
        }

        if (d->screen_on && lv_display_flush_is_last(disp)) {
            present_frame(d);
        }
    }

    lv_display_flush_ready(disp);
}

a7_display_t *hal_display_init(const char *drm_path) {
    a7_display_t *d = (a7_display_t *)calloc(1, sizeof(*d));
    if (!d) {
        return NULL;
    }
    d->fd = -1;

    const char *path = (drm_path && drm_path[0] != '\0')
                           ? drm_path
                           : A7_DISPLAY_DEFAULT_DEV;
    d->fd = open(path, O_RDWR | O_CLOEXEC);
    if (d->fd < 0) {
        hal_display_deinit(d);
        return NULL;
    }

    drmModeResPtr res = drmModeGetResources(d->fd);
    if (!res) {
        hal_display_deinit(d);
        return NULL;
    }

    drmModeConnectorPtr conn = pick_connector(d->fd, res);
    if (!conn) {
        drmModeFreeResources(res);
        hal_display_deinit(d);
        return NULL;
    }

    pick_mode(conn, &d->mode);
    d->conn_id = conn->connector_id;
    d->width = d->mode.hdisplay;
    d->height = d->mode.vdisplay;
    d->crtc_id = pick_crtc(d->fd, res, conn);
    d->has_dpms_prop = find_dpms_prop(d->fd, d->conn_id, &d->dpms_prop_id);

    drmModeFreeConnector(conn);
    drmModeFreeResources(res);

    if (d->crtc_id == 0 || d->width < A7_PHYS_W || d->height < A7_PHYS_H) {
        hal_display_deinit(d);
        return NULL;
    }

    for (int i = 0; i < A7_DISPLAY_BUF_COUNT; i++) {
        if (!create_dumb_buffer(d, i)) {
            hal_display_deinit(d);
            return NULL;
        }
    }

    d->phys_stage = (uint8_t *)calloc(1, (size_t)d->fb_size);
    if (!d->phys_stage) {
        hal_display_deinit(d);
        return NULL;
    }

    d->front_buf = 0;
    d->screen_on = true;
    d->painted = false;
    d->released = false;
    d->need_modeset = true;

    a7_logf("DRM", "init ok dev=%s conn=%u crtc=%u mode=%ux%u@%u pitch=%u fb_ids=%u,%u dpms=%u",
            path,
            (unsigned)d->conn_id,
            (unsigned)d->crtc_id,
            (unsigned)d->width,
            (unsigned)d->height,
            (unsigned)d->mode.vrefresh,
            (unsigned)d->pitch,
            (unsigned)d->fb_id[0],
            (unsigned)d->fb_id[1],
            d->has_dpms_prop ? (unsigned)d->dpms_prop_id : 0u);
    return d;
}

void hal_display_deinit(a7_display_t *d) {
    if (!d) {
        return;
    }

    if (d->lv_disp) {
        lv_display_delete(d->lv_disp);
        d->lv_disp = NULL;
    }

    free(d->lv_draw_buf);
    d->lv_draw_buf = NULL;

    free(d->phys_stage);
    d->phys_stage = NULL;

    for (int i = 0; i < A7_DISPLAY_BUF_COUNT; i++) {
        if (d->buf_map[i]) {
            munmap(d->buf_map[i], (size_t)d->fb_size);
            d->buf_map[i] = NULL;
        }
        if (d->fb_id[i] != 0 && d->fd >= 0) {
            drmModeRmFB(d->fd, d->fb_id[i]);
            d->fb_id[i] = 0;
        }
        if (d->dumb_handle[i] != 0 && d->fd >= 0) {
            struct drm_mode_destroy_dumb dreq;
            memset(&dreq, 0, sizeof(dreq));
            dreq.handle = d->dumb_handle[i];
            drmIoctl(d->fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dreq);
            d->dumb_handle[i] = 0;
        }
    }

    if (d->fd >= 0) {
        close(d->fd);
        d->fd = -1;
    }

    free(d);
}

lv_display_t *hal_display_create_lvgl(a7_display_t *d) {
    if (!d) {
        return NULL;
    }
    if (d->lv_disp) {
        return d->lv_disp;
    }

    size_t buf_bytes =
        (size_t)A7_LOGICAL_W * (size_t)A7_LVGL_DRAW_LINES * sizeof(uint16_t);
    d->lv_draw_buf = (uint8_t *)malloc(buf_bytes);
    if (!d->lv_draw_buf) {
        return NULL;
    }

    lv_display_t *disp = lv_display_create(A7_LOGICAL_W, A7_LOGICAL_H);
    if (!disp) {
        free(d->lv_draw_buf);
        d->lv_draw_buf = NULL;
        return NULL;
    }

    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_user_data(disp, d);
    lv_display_set_buffers(disp, d->lv_draw_buf, NULL, (uint32_t)buf_bytes,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(disp, lvgl_flush_cb);

    d->lv_disp = disp;
    return disp;
}

bool hal_display_set_power(a7_display_t *d, bool on) {
    if (!d || d->fd < 0) {
        return false;
    }

    if (!on) {
        wait_pending_flip(d, 50);
        bool bl_ok = write_sysfs_str(A7_BL_POWER_PATH, "4\n");
        bool tp_ok = write_sysfs_str(A7_TP_SUSPEND_PATH, "1\n");
        int dpms_rc = 0;
        if (d->has_dpms_prop) {
            dpms_rc = drmModeConnectorSetProperty(d->fd, d->conn_id,
                                                  d->dpms_prop_id,
                                                  DRM_MODE_DPMS_OFF);
        }
        usleep(20000);
        d->screen_on = false;
        a7_logf("DRM", "screen OFF (bl=4 tp_suspend=1 dpms=OFF) [bl=%d tp=%d dpms=%d]",
                bl_ok ? 1 : 0, tp_ok ? 1 : 0, dpms_rc);
        return true;
    }

    if (!d->released && (d->need_modeset || !d->painted)) {
        memcpy(d->buf_map[d->front_buf], d->phys_stage, (size_t)d->fb_size);
        int crtc_rc = drmModeSetCrtc(d->fd, d->crtc_id, d->fb_id[d->front_buf], 0, 0,
                                     &d->conn_id, 1, &d->mode);
        a7_logf("DRM", "wake SetCrtc fb=%u rc=%d",
                (unsigned)d->fb_id[d->front_buf], crtc_rc);
        if (crtc_rc == 0) {
            d->need_modeset = false;
            d->painted = true;
        }
    }

    int dpms_rc = 0;
    if (d->has_dpms_prop) {
        dpms_rc = drmModeConnectorSetProperty(d->fd, d->conn_id,
                                              d->dpms_prop_id, DRM_MODE_DPMS_ON);
    }
    usleep(80000);
    bool tp_ok = write_sysfs_str(A7_TP_SUSPEND_PATH, "0\n");
    usleep(60000);
    bool bl_ok = write_sysfs_str(A7_BL_POWER_PATH, "0\n");
    d->screen_on = true;
    a7_logf("DRM", "screen ON (dpms=ON tp_suspend=0 bl=0) [dpms=%d tp=%d bl=%d]",
            dpms_rc, tp_ok ? 1 : 0, bl_ok ? 1 : 0);
    return true;
}

bool hal_display_is_on(const a7_display_t *d) {
    return d ? d->screen_on : false;
}

void hal_display_release(a7_display_t *d) {
    if (!d) {
        return;
    }
    wait_pending_flip(d, 50);
    d->released = true;
    d->need_modeset = true;
    int rc = 0;
    if (d->fd >= 0) {
        rc = drmDropMaster(d->fd);
    }
    a7_logf("DRM", "release master rc=%d", rc);
}

bool hal_display_reacquire(a7_display_t *d) {
    if (!d || d->fd < 0) {
        return false;
    }

    int master_rc = drmSetMaster(d->fd);
    d->released = false;

    memcpy(d->buf_map[d->front_buf], d->phys_stage, (size_t)d->fb_size);
    memcpy(d->buf_map[1 - d->front_buf], d->phys_stage, (size_t)d->fb_size);
    int crtc_rc = drmModeSetCrtc(d->fd, d->crtc_id, d->fb_id[d->front_buf], 0, 0,
                                 &d->conn_id, 1, &d->mode);
    a7_logf("DRM", "reacquire master_rc=%d SetCrtc fb=%u rc=%d",
            master_rc, (unsigned)d->fb_id[d->front_buf], crtc_rc);
    if (crtc_rc != 0) {
        d->need_modeset = true;
        return false;
    }

    d->need_modeset = false;
    d->painted = true;
    d->cur_dirty_valid = false;
    d->prev_dirty_valid = false;

    if (d->screen_on) {
        if (d->has_dpms_prop) {
            (void)drmModeConnectorSetProperty(d->fd, d->conn_id,
                                              d->dpms_prop_id,
                                              DRM_MODE_DPMS_ON);
        }
        (void)write_sysfs_str(A7_BL_POWER_PATH, "0\n");
    }

    if (d->lv_disp) {
        lv_obj_t *scr = lv_display_get_screen_active(d->lv_disp);
        if (!scr) {
            scr = lv_screen_active();
        }
        if (scr) {
            lv_obj_invalidate(scr);
        }
    }

    return true;
}

bool hal_display_capture_ppm(const a7_display_t *d, const char *ppm_path) {
    if (!d || !d->phys_stage || !ppm_path || ppm_path[0] == '\0') {
        return false;
    }
    if (d->pitch < (uint32_t)(A7_PHYS_W * 2) ||
        (uint64_t)d->pitch * (uint64_t)A7_PHYS_H > d->fb_size) {
        return false;
    }

    char tmp_path[512];
    int n = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", ppm_path);
    if (n < 0 || (size_t)n >= sizeof(tmp_path)) {
        return false;
    }

    FILE *fp = fopen(tmp_path, "wb");
    if (!fp) {
        return false;
    }

    if (fprintf(fp, "P6\n%d %d\n255\n", A7_LOGICAL_W, A7_LOGICAL_H) < 0) {
        fclose(fp);
        unlink(tmp_path);
        return false;
    }

    uint8_t row[A7_LOGICAL_W * 3];
    for (int y = 0; y < A7_LOGICAL_H; y++) {
        size_t phys_x_off = (size_t)y * 2u;
        for (int x = 0; x < A7_LOGICAL_W; x++) {
            size_t phys_y = (size_t)(A7_LOGICAL_W - 1 - x);
            uint16_t px = 0;
            memcpy(&px, d->phys_stage + phys_y * (size_t)d->pitch + phys_x_off,
                   sizeof(px));

            uint8_t r5 = (uint8_t)((px >> 11) & 0x1Fu);
            uint8_t g6 = (uint8_t)((px >> 5) & 0x3Fu);
            uint8_t b5 = (uint8_t)(px & 0x1Fu);

            row[x * 3 + 0] = (uint8_t)((r5 << 3) | (r5 >> 2));
            row[x * 3 + 1] = (uint8_t)((g6 << 2) | (g6 >> 4));
            row[x * 3 + 2] = (uint8_t)((b5 << 3) | (b5 >> 2));
        }

        if (fwrite(row, 1, sizeof(row), fp) != sizeof(row)) {
            fclose(fp);
            unlink(tmp_path);
            return false;
        }
    }

    if (fflush(fp) != 0 || fclose(fp) != 0) {
        unlink(tmp_path);
        return false;
    }

    if (rename(tmp_path, ppm_path) != 0) {
        unlink(tmp_path);
        return false;
    }

    return true;
}
