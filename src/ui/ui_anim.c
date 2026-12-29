#include "ui/ui_anim.h"

#include <stdlib.h>

typedef struct {
    ui_anim_done_cb_t cb;
    void             *ud;
} anim_done_wrap_t;

static bool s_anim_enabled = true;
static bool s_trans_inited = false;
static lv_style_transition_dsc_t s_press_trans;
static const lv_style_prop_t s_press_props[] = {
    LV_STYLE_BG_COLOR,
    LV_STYLE_BG_OPA,
    LV_STYLE_PROP_INV
};

void ui_anim_set_enabled(bool enabled) {
    s_anim_enabled = enabled;
}

bool ui_anim_is_enabled(void) {
    return s_anim_enabled;
}

static void exec_set_y(void *var, int32_t v) {
    lv_obj_set_y((lv_obj_t *)var, v);
}

static void exec_set_x(void *var, int32_t v) {
    lv_obj_set_x((lv_obj_t *)var, v);
}

static void exec_set_bg_opa(void *var, int32_t v) {
    lv_obj_set_style_bg_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

static void on_anim_completed(lv_anim_t *a) {
    anim_done_wrap_t *w = (anim_done_wrap_t *)lv_anim_get_user_data(a);
    lv_obj_t *obj = (lv_obj_t *)a->var;
    if (w) {
        ui_anim_done_cb_t cb = w->cb;
        void *ud = w->ud;
        lv_anim_set_user_data(a, NULL);
        free(w);
        if (cb) {
            cb(obj, ud);
        }
    }
}

static void on_anim_deleted(lv_anim_t *a) {
    anim_done_wrap_t *w = (anim_done_wrap_t *)lv_anim_get_user_data(a);
    if (w) {
        free(w);
        lv_anim_set_user_data(a, NULL);
    }
}

/* Quartic ease-out (HyperOS-style snappy start, silky deceleration) */
static int32_t anim_path_hyper_out(const lv_anim_t *a) {
    int32_t t = lv_map(a->act_time, 0, a->duration, 0, 1024);
    int32_t inv = 1024 - t;
    /* (inv^4) / 1024^3 -> 1 - (1 - u)^4 in fixed point [0..1024] */
    int64_t inv2 = ((int64_t)inv * inv) >> 10;
    int64_t inv4 = (inv2 * inv2) >> 10;
    int32_t step = (int32_t)(1024 - inv4);
    int64_t diff = (int64_t)(a->end_value - a->start_value);
    return a->start_value + (int32_t)((diff * step) >> 10);
}

void ui_anim_slide_y(lv_obj_t *obj, int32_t from_y, int32_t to_y,
                     uint32_t ms, bool overshoot,
                     ui_anim_done_cb_t done_cb, void *ud) {
    if (!obj) {
        return;
    }
    lv_anim_delete(obj, exec_set_y);

    if (!s_anim_enabled || ms == 0 || from_y == to_y) {
        lv_obj_set_y(obj, to_y);
        if (done_cb) {
            done_cb(obj, ud);
        }
        return;
    }

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    lv_anim_set_values(&a, from_y, to_y);
    lv_anim_set_duration(&a, ms);
    lv_anim_set_exec_cb(&a, exec_set_y);
    lv_anim_set_path_cb(&a, overshoot ? lv_anim_path_overshoot : anim_path_hyper_out);

    if (done_cb) {
        anim_done_wrap_t *w = (anim_done_wrap_t *)malloc(sizeof(*w));
        if (w) {
            w->cb = done_cb;
            w->ud = ud;
            lv_anim_set_user_data(&a, w);
            lv_anim_set_completed_cb(&a, on_anim_completed);
            lv_anim_set_deleted_cb(&a, on_anim_deleted);
        }
    }
    lv_anim_start(&a);
}

void ui_anim_slide_x(lv_obj_t *obj, int32_t from_x, int32_t to_x,
                     uint32_t ms,
                     ui_anim_done_cb_t done_cb, void *ud) {
    if (!obj) {
        return;
    }
    lv_anim_delete(obj, exec_set_x);

    if (!s_anim_enabled || ms == 0 || from_x == to_x) {
        lv_obj_set_x(obj, to_x);
        if (done_cb) {
            done_cb(obj, ud);
        }
        return;
    }

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    lv_anim_set_values(&a, from_x, to_x);
    lv_anim_set_duration(&a, ms);
    lv_anim_set_exec_cb(&a, exec_set_x);
    lv_anim_set_path_cb(&a, anim_path_hyper_out);

    if (done_cb) {
        anim_done_wrap_t *w = (anim_done_wrap_t *)malloc(sizeof(*w));
        if (w) {
            w->cb = done_cb;
            w->ud = ud;
            lv_anim_set_user_data(&a, w);
            lv_anim_set_completed_cb(&a, on_anim_completed);
            lv_anim_set_deleted_cb(&a, on_anim_deleted);
        }
    }
    lv_anim_start(&a);
}

void ui_anim_opa(lv_obj_t *obj, lv_opa_t from_opa, lv_opa_t to_opa, uint32_t ms) {
    if (!obj) {
        return;
    }
    lv_anim_delete(obj, exec_set_bg_opa);

    if (!s_anim_enabled || ms == 0 || from_opa == to_opa) {
        lv_obj_set_style_bg_opa(obj, to_opa, 0);
        return;
    }

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    lv_anim_set_values(&a, (int32_t)from_opa, (int32_t)to_opa);
    lv_anim_set_duration(&a, ms);
    lv_anim_set_exec_cb(&a, exec_set_bg_opa);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

void ui_anim_modal_in(lv_obj_t *backdrop, lv_obj_t *card) {
    if (!s_anim_enabled) {
        return;
    }
    if (backdrop) {
        lv_obj_set_style_bg_opa(backdrop, 160, 0);
    }
    if (card) {
        lv_obj_update_layout(card);
        int32_t target_y = lv_obj_get_y(card);
        lv_obj_set_y(card, target_y + 18);
        ui_anim_slide_y(card, target_y + 18, target_y, 175, true, NULL, NULL);
    }
}

void ui_anim_bind_press_feedback(lv_obj_t *obj) {
    if (!obj) {
        return;
    }
    if (!s_trans_inited) {
        lv_style_transition_dsc_init(&s_press_trans, s_press_props,
                                     lv_anim_path_ease_out, 90, 0, NULL);
        s_trans_inited = true;
    }
    lv_obj_set_style_transition(obj, &s_press_trans, 0);
    lv_obj_set_style_transition(obj, &s_press_trans, LV_STATE_PRESSED);
}
