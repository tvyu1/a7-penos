#include "ocr_stitch_bridge.h"

#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <unistd.h>

namespace {

using fn_load_ocr_t = int (*)(const std::string &, const std::string &);
using fn_release_ocr_t = int (*)(void);
using fn_start_t = int (*)(int, int, bool);
using fn_push_raw_t = int (*)(unsigned char *, std::string &, bool);
using fn_end_t = void (*)(void);
using fn_get_result_t = std::string (*)(bool, bool, int *, int *);

struct NpuBridgeState {
    void *rknn_handle = nullptr;
    void *stitch_handle = nullptr;
    fn_load_ocr_t load_ocr = nullptr;
    fn_release_ocr_t release_ocr = nullptr;
    fn_start_t start = nullptr;
    fn_push_raw_t push_raw = nullptr;
    fn_end_t end = nullptr;
    fn_get_result_t get_result = nullptr;
    bool loaded = false;
};

NpuBridgeState g_npu;

void set_err(char *buf, size_t sz, const char *msg) {
    if (buf && sz > 0) {
        snprintf(buf, sz, "%s", msg ? msg : "");
    }
}

void *try_dlopen(const char *dir1, const char *dir2, const char *soname, int flags) {
    char path[256];
    const char *dirs[3] = { dir1, dir2, "/usr/lib" };
    for (int i = 0; i < 3; i++) {
        if (!dirs[i] || dirs[i][0] == '\0') continue;
        snprintf(path, sizeof(path), "%s/%s", dirs[i], soname);
        if (access(path, R_OK) == 0) {
            void *h = dlopen(path, flags);
            if (h) return h;
        }
    }
    return dlopen(soname, flags);
}

bool dir_has_models(const char *dir) {
    if (!dir || dir[0] == '\0') return false;
    char p[256];
    snprintf(p, sizeof(p), "%s/rv1106.cfg", dir);
    if (access(p, R_OK) != 0) return false;
    snprintf(p, sizeof(p), "%s/label.skq.23500", dir);
    if (access(p, R_OK) != 0) return false;
    return true;
}

} // namespace

extern "C" bool a7_npu_ocr_load(const char *lib_dir, const char *model_dir,
                                char *err_buf, size_t err_sz) {
    if (g_npu.loaded) {
        return true;
    }

    if (access("/dev/rknpu", R_OK | W_OK) != 0) {
        set_err(err_buf, err_sz, "/dev/rknpu unavailable");
        return false;
    }

    const char *mdir = nullptr;
    if (dir_has_models(model_dir)) {
        mdir = model_dir;
    } else if (dir_has_models("/userdisk/a7os/models/ocr")) {
        mdir = "/userdisk/a7os/models/ocr";
    } else if (dir_has_models("/usr/share/a7os/models/ocr")) {
        mdir = "/usr/share/a7os/models/ocr";
    }
    if (!mdir) {
        set_err(err_buf, err_sz, "OCR models missing (deploy_ocr_assets.ps1)");
        return false;
    }

    if (!g_npu.rknn_handle) {
        g_npu.rknn_handle = try_dlopen(lib_dir, "/userdisk/a7os/lib",
                                       "librknnmrt.so", RTLD_NOW | RTLD_GLOBAL);
        if (!g_npu.rknn_handle) {
            set_err(err_buf, err_sz, dlerror() ? dlerror() : "dlopen librknnmrt.so failed");
            return false;
        }
    }

    if (!g_npu.stitch_handle) {
        g_npu.stitch_handle = try_dlopen(lib_dir, "/userdisk/a7os/lib",
                                         "libYoudaoStitch.so", RTLD_NOW | RTLD_LOCAL);
        if (!g_npu.stitch_handle) {
            set_err(err_buf, err_sz, dlerror() ? dlerror() : "dlopen libYoudaoStitch.so failed");
            return false;
        }
    }

    g_npu.load_ocr = reinterpret_cast<fn_load_ocr_t>(dlsym(g_npu.stitch_handle, "ydstitch_load_ocr"));
    g_npu.release_ocr = reinterpret_cast<fn_release_ocr_t>(dlsym(g_npu.stitch_handle, "ydstitch_release_ocr"));
    g_npu.start = reinterpret_cast<fn_start_t>(dlsym(g_npu.stitch_handle, "ydstitch_start"));
    g_npu.push_raw = reinterpret_cast<fn_push_raw_t>(dlsym(g_npu.stitch_handle, "ydstitch_push_rawdata_new"));
    g_npu.end = reinterpret_cast<fn_end_t>(dlsym(g_npu.stitch_handle, "ydstitch_end"));
    g_npu.get_result = reinterpret_cast<fn_get_result_t>(dlsym(g_npu.stitch_handle, "ydstitch_get_ocr_result"));

    if (!g_npu.load_ocr || !g_npu.start || !g_npu.push_raw || !g_npu.end || !g_npu.get_result) {
        set_err(err_buf, err_sz, "missing required ydstitch_* symbols");
        a7_npu_ocr_unload();
        return false;
    }

    std::string key("ocr_model_standard");
    std::string dir(mdir);
    int rc = g_npu.load_ocr(key, dir);
    if (rc != 0) {
        /* Some versions return 1 on success and 0 on failure; check negative/zero carefully.
         * Wait: from disassembly ydstitch_release_ocr returns 0 or non-zero; we treat <0 as hard fail,
         * and verify live behavior on hardware. */
        if (rc < 0) {
            char msg[96];
            snprintf(msg, sizeof(msg), "ydstitch_load_ocr failed rc=%d", rc);
            set_err(err_buf, err_sz, msg);
            a7_npu_ocr_unload();
            return false;
        }
    }

    g_npu.loaded = true;
    set_err(err_buf, err_sz, "");
    return true;
}

extern "C" void a7_npu_ocr_unload(void) {
    if (g_npu.loaded && g_npu.release_ocr) {
        (void)g_npu.release_ocr();
    }
    g_npu.loaded = false;
    /* Intentionally do NOT dlclose() libYoudaoStitch.so / librknnmrt.so on uClibc:
     * unmapping C++ shared libraries with registered __cxa_atexit destructors causes
     * uClibc's exit handler to spin at 100% CPU when the process terminates. */
    g_npu.load_ocr = nullptr;
    g_npu.release_ocr = nullptr;
    g_npu.start = nullptr;
    g_npu.push_raw = nullptr;
    g_npu.end = nullptr;
    g_npu.get_result = nullptr;
}

extern "C" bool a7_npu_ocr_is_loaded(void) {
    return g_npu.loaded;
}

extern "C" bool a7_npu_ocr_start(int width, int height, bool right_hand) {
    if (!g_npu.loaded || !g_npu.start || width <= 0 || height <= 0) {
        return false;
    }
    /* Verified on hardware: ydstitch_start takes (height, width, is_right_hand) */
    int rc = g_npu.start(height, width, right_hand);
    return rc >= 0;
}

extern "C" int a7_npu_ocr_push_y8(const uint8_t *y8_packed) {
    if (!g_npu.loaded || !g_npu.push_raw || !y8_packed) {
        return -1;
    }
    std::string msg;
    return g_npu.push_raw(const_cast<unsigned char *>(y8_packed), msg, false);
}

extern "C" void a7_npu_ocr_end(void) {
    if (g_npu.loaded && g_npu.end) {
        g_npu.end();
    }
}

extern "C" bool a7_npu_ocr_get_result(bool multi_line,
                                      char *out_text, size_t text_sz,
                                      int *out_err_code) {
    if (out_text && text_sz > 0) {
        out_text[0] = '\0';
    }
    if (out_err_code) {
        *out_err_code = -1;
    }
    if (!g_npu.loaded || !g_npu.get_result) {
        return false;
    }

    int flag_out = 0;
    int err_out = 0;
    std::string res = g_npu.get_result(multi_line, true, &flag_out, &err_out);
    if (out_err_code) {
        *out_err_code = err_out;
    }
    if (out_text && text_sz > 0) {
        snprintf(out_text, text_sz, "%s", res.c_str());
    }
    return (err_out == 0) && !res.empty();
}
