#include "ocr_stitch_bridge.h"

#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <unistd.h>

namespace {

struct StockCvMat {
    int flags;
    int dims;
    int rows;
    int cols;
    uint8_t *data;
    const uint8_t *datastart;
    const uint8_t *dataend;
    const uint8_t *datalimit;
    void *allocator;
    void *u;
    int *size_p;
    size_t *step_p;
    size_t step_buf[2];
};

using fn_load_ocr_t = int (*)(const std::string &, const std::string &);
using fn_release_ocr_t = int (*)(void);
using fn_start_t = int (*)(int, int, bool);
using fn_push_raw_t = int (*)(unsigned char *, std::string &, bool);
using fn_end_t = void (*)(void);
using fn_get_result_t = std::string (*)(bool, bool, int *, int *);
using fn_get_img_t = int (*)(unsigned char **, int *, int *, int);
using fn_yocr_rec_t = std::string (*)(const StockCvMat &, bool &);
using fn_toggle_t = void (*)(void);

struct NpuBridgeState {
    void *rknn_handle = nullptr;
    void *stitch_handle = nullptr;
    fn_load_ocr_t load_ocr = nullptr;
    fn_release_ocr_t release_ocr = nullptr;
    fn_start_t start = nullptr;
    fn_push_raw_t push_raw = nullptr;
    fn_end_t end = nullptr;
    fn_get_result_t get_result = nullptr;
    fn_get_img_t get_img = nullptr;
    fn_yocr_rec_t yocr_rec = nullptr;
    fn_toggle_t enable_hw = nullptr;
    fn_toggle_t disable_hw = nullptr;
    fn_toggle_t enable_cqa = nullptr;
    fn_toggle_t disable_cqa = nullptr;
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
            const char *de = dlerror();
            set_err(err_buf, err_sz, de ? de : "dlopen librknnmrt.so failed");
            return false;
        }
    }

    if (!g_npu.stitch_handle) {
        g_npu.stitch_handle = try_dlopen(lib_dir, "/userdisk/a7os/lib",
                                         "libYoudaoStitch.so", RTLD_NOW | RTLD_LOCAL);
        if (!g_npu.stitch_handle) {
            const char *de = dlerror();
            set_err(err_buf, err_sz, de ? de : "dlopen libYoudaoStitch.so failed");
            return false;
        }
    }

    g_npu.load_ocr = reinterpret_cast<fn_load_ocr_t>(dlsym(g_npu.stitch_handle, "ydstitch_load_ocr"));
    g_npu.release_ocr = reinterpret_cast<fn_release_ocr_t>(dlsym(g_npu.stitch_handle, "ydstitch_release_ocr"));
    g_npu.start = reinterpret_cast<fn_start_t>(dlsym(g_npu.stitch_handle, "ydstitch_start"));
    g_npu.push_raw = reinterpret_cast<fn_push_raw_t>(dlsym(g_npu.stitch_handle, "ydstitch_push_rawdata_new"));
    g_npu.end = reinterpret_cast<fn_end_t>(dlsym(g_npu.stitch_handle, "ydstitch_end"));
    g_npu.get_result = reinterpret_cast<fn_get_result_t>(dlsym(g_npu.stitch_handle, "ydstitch_get_ocr_result"));
    g_npu.get_img = reinterpret_cast<fn_get_img_t>(dlsym(g_npu.stitch_handle, "ydstitch_get_img"));
    g_npu.yocr_rec = reinterpret_cast<fn_yocr_rec_t>(dlsym(g_npu.stitch_handle, "_Z14yocr_recognizeB5cxx11RKN2cv3MatERb"));
    g_npu.enable_hw = reinterpret_cast<fn_toggle_t>(dlsym(g_npu.stitch_handle, "ydstitch_enable_handwritten"));
    g_npu.disable_hw = reinterpret_cast<fn_toggle_t>(dlsym(g_npu.stitch_handle, "ydstitch_disable_handwritten"));
    g_npu.enable_cqa = reinterpret_cast<fn_toggle_t>(dlsym(g_npu.stitch_handle, "ydstitch_enable_choiceqa"));
    g_npu.disable_cqa = reinterpret_cast<fn_toggle_t>(dlsym(g_npu.stitch_handle, "ydstitch_disable_choiceqa"));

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
    g_npu.get_img = nullptr;
    g_npu.yocr_rec = nullptr;
    g_npu.enable_hw = nullptr;
    g_npu.disable_hw = nullptr;
    g_npu.enable_cqa = nullptr;
    g_npu.disable_cqa = nullptr;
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

extern "C" bool a7_npu_ocr_get_stitched_img(uint8_t **out_gray, uint32_t *out_w, uint32_t *out_h) {
    if (out_gray) *out_gray = nullptr;
    if (out_w) *out_w = 0;
    if (out_h) *out_h = 0;
    if (!g_npu.loaded || !g_npu.get_img || !out_gray || !out_w || !out_h) {
        return false;
    }

    unsigned char *ptr = nullptr;
    int w = 0;
    int h = 0;
    int ok = g_npu.get_img(&ptr, &w, &h, 0);
    if (!ok || !ptr || w <= 0 || h <= 0 || w > 8192 || h > 2048) {
        return false;
    }

    /* Deep copy because libYoudaoStitch reuses its internal cv::Mat on next scan */
    size_t nbytes = static_cast<size_t>(w) * static_cast<size_t>(h);
    uint8_t *copy = static_cast<uint8_t *>(malloc(nbytes));
    if (!copy) {
        return false;
    }
    memcpy(copy, ptr, nbytes);
    *out_gray = copy;
    *out_w = static_cast<uint32_t>(w);
    *out_h = static_cast<uint32_t>(h);
    return true;
}

extern "C" bool a7_npu_ocr_recognize_line_y8(const uint8_t *gray, uint32_t w, uint32_t h,
                                             char *out_text, size_t text_sz) {
    if (out_text && text_sz > 0) out_text[0] = '\0';
    if (!g_npu.loaded || !g_npu.yocr_rec || !gray || w < 8u || h < 8u || w > 4800u || h > 512u) {
        return false;
    }

    StockCvMat mat;
    memset(&mat, 0, sizeof(mat));
    mat.flags = 0x42FF4000; /* CV_MAGIC_VAL | CV_CONTINUOUS_FLAG | CV_8UC1 */
    mat.dims = 2;
    mat.rows = static_cast<int>(h);
    mat.cols = static_cast<int>(w);
    mat.data = const_cast<uint8_t *>(gray);
    mat.datastart = gray;
    mat.dataend = gray + static_cast<size_t>(w) * static_cast<size_t>(h);
    mat.datalimit = mat.dataend;
    mat.size_p = &mat.rows;
    mat.step_buf[0] = static_cast<size_t>(w);
    mat.step_buf[1] = 1u;
    mat.step_p = mat.step_buf;

    bool flag = false;
    std::string res = g_npu.yocr_rec(mat, flag);
    if (out_text && text_sz > 0) {
        snprintf(out_text, text_sz, "%s", res.c_str());
    }
    return !res.empty();
}

extern "C" bool a7_npu_ocr_set_handwritten(bool enable) {
    if (!g_npu.loaded) return false;
    if (enable && g_npu.enable_hw) {
        g_npu.enable_hw();
        return true;
    }
    if (!enable && g_npu.disable_hw) {
        g_npu.disable_hw();
        return true;
    }
    return false;
}

extern "C" bool a7_npu_ocr_set_choiceqa(bool enable) {
    if (!g_npu.loaded) return false;
    if (enable && g_npu.enable_cqa) {
        g_npu.enable_cqa();
        return true;
    }
    if (!enable && g_npu.disable_cqa) {
        g_npu.disable_cqa();
        return true;
    }
    return false;
}
