/*
 * Lazy FreeType fallback for A7-PenOS static fonts (a7_font_cn_14 / a7_font_cn_18).
 *
 * - Keeps normal desktop/UI boot overhead at 0ms & 0 extra RAM (never touches
 *   libfreetype or disk until an uncommon glyph is actually requested).
 * - Preserves LV_SYMBOL_* (U+F000..U+F8FF) via Montserrat first, then falls back
 *   to the unified pan-Unicode system font /userdisk/a7os/fonts/A7OS_Full.ttc
 *   (15 faces, 114,665 codepoints) with lazy per-face loading & 512 KB LRU cache.
 */
#include "fonts/a7_fonts.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ft2build.h>
#include FT_FREETYPE_H

#define FT_FB_MAX_FACES  16
#define FT_FB_SLOTS      384
#define FT_FB_BUDGET     (512 * 1024)

typedef FT_Error (*pfn_FT_Init_FreeType)(FT_Library *);
typedef FT_Error (*pfn_FT_New_Face)(FT_Library, const char *, FT_Long, FT_Face *);
typedef FT_Error (*pfn_FT_Set_Pixel_Sizes)(FT_Face, FT_UInt, FT_UInt);
typedef FT_UInt  (*pfn_FT_Get_Char_Index)(FT_Face, FT_ULong);
typedef FT_Error (*pfn_FT_Load_Glyph)(FT_Face, FT_UInt, FT_Int32);

typedef struct {
    uint32_t cp;
    int      px;
    uint16_t w, h;
    int16_t  ofs_x, ofs_y;
    uint16_t adv_w;
    uint8_t *alpha;
    uint32_t stamp;
    int      used;
} ft_glyph_t;

static pthread_mutex_t       s_mu = PTHREAD_MUTEX_INITIALIZER;
static int                   s_inited = 0;
static void                 *s_dl = NULL;
static pfn_FT_Init_FreeType  fn_init = NULL;
static pfn_FT_New_Face       fn_new_face = NULL;
static pfn_FT_Set_Pixel_Sizes fn_set_px = NULL;
static pfn_FT_Get_Char_Index fn_char_idx = NULL;
static pfn_FT_Load_Glyph     fn_load = NULL;

static FT_Library s_ft = NULL;
static char       s_path[256] = {0};
static FT_Face    s_faces[FT_FB_MAX_FACES];
static int        s_face_tried[FT_FB_MAX_FACES];
static int        s_face_px[FT_FB_MAX_FACES];
static int        s_num_faces = 0;

static ft_glyph_t s_slots[FT_FB_SLOTS];
static int        s_bytes = 0;
static uint32_t   s_stamp = 0;

static void init_ft_locked(void)
{
    if (s_inited) return;
    s_inited = 1;

    s_dl = dlopen("libfreetype.so.6", RTLD_LAZY);
    if (!s_dl) s_dl = dlopen("/usr/lib/libfreetype.so.6", RTLD_LAZY);
    if (!s_dl) return;

    fn_init     = (pfn_FT_Init_FreeType)dlsym(s_dl, "FT_Init_FreeType");
    fn_new_face = (pfn_FT_New_Face)dlsym(s_dl, "FT_New_Face");
    fn_set_px   = (pfn_FT_Set_Pixel_Sizes)dlsym(s_dl, "FT_Set_Pixel_Sizes");
    fn_char_idx = (pfn_FT_Get_Char_Index)dlsym(s_dl, "FT_Get_Char_Index");
    fn_load     = (pfn_FT_Load_Glyph)dlsym(s_dl, "FT_Load_Glyph");
    if (!fn_init || !fn_new_face || !fn_set_px || !fn_char_idx || !fn_load) return;

    if (fn_init(&s_ft) != 0 || !s_ft) return;

    static const char *const k_paths[] = {
        "/userdisk/a7os/fonts/A7OS_Full.ttc",
        "/userdisk/a7os/fonts/HarmonyOS_Sans_SC_Regular.ttf",
        "/usr/share/fonts/A7OS_Full.ttc"
    };
    for (unsigned i = 0; i < sizeof(k_paths) / sizeof(k_paths[0]); i++) {
        FT_Face f0 = NULL;
        if (fn_new_face(s_ft, k_paths[i], 0, &f0) == 0 && f0) {
            snprintf(s_path, sizeof(s_path), "%s", k_paths[i]);
            s_faces[0] = f0;
            s_face_tried[0] = 1;
            s_face_px[0] = 0;
            s_num_faces = (int)f0->num_faces;
            if (s_num_faces < 1) s_num_faces = 1;
            if (s_num_faces > FT_FB_MAX_FACES) s_num_faces = FT_FB_MAX_FACES;
            fprintf(stderr, "[FONT-FT] lazy fallback ready: %s (%d faces)\n", s_path, s_num_faces);
            break;
        }
    }
}

static int evict_one_locked(void)
{
    int best = -1;
    uint32_t mn = 0xFFFFFFFFu;
    for (int i = 0; i < FT_FB_SLOTS; i++) {
        if (s_slots[i].used && s_slots[i].stamp < mn) {
            mn = s_slots[i].stamp;
            best = i;
        }
    }
    if (best >= 0) {
        s_bytes -= (int)s_slots[best].w * (int)s_slots[best].h;
        if (s_bytes < 0) s_bytes = 0;
        free(s_slots[best].alpha);
        memset(&s_slots[best], 0, sizeof(s_slots[best]));
    }
    return best;
}

static ft_glyph_t *lookup_or_render_locked(uint32_t cp, int px, int *out_slot)
{
    for (int i = 0; i < FT_FB_SLOTS; i++) {
        if (s_slots[i].used && s_slots[i].cp == cp && s_slots[i].px == px) {
            s_slots[i].stamp = ++s_stamp;
            if (out_slot) *out_slot = i;
            return &s_slots[i];
        }
    }

    init_ft_locked();
    if (!s_faces[0]) return NULL;

    /* Zero-width formatting chars */
    if (cp == 0xFE0Eu || cp == 0xFE0Fu || cp == 0x200Cu || cp == 0x200Du || cp == 0xFEFFu) {
        int slot = -1;
        for (int i = 0; i < FT_FB_SLOTS; i++) {
            if (!s_slots[i].used) { slot = i; break; }
        }
        if (slot < 0) slot = evict_one_locked();
        if (slot < 0) return NULL;
        s_slots[slot].cp = cp;
        s_slots[slot].px = px;
        s_slots[slot].used = 1;
        s_slots[slot].stamp = ++s_stamp;
        if (out_slot) *out_slot = slot;
        return &s_slots[slot];
    }

    int fi_hit = -1;
    FT_UInt gi = 0;
    for (int fi = 0; fi < s_num_faces; fi++) {
        if (!s_faces[fi] && !s_face_tried[fi]) {
            s_face_tried[fi] = 1;
            FT_Face fk = NULL;
            if (fn_new_face(s_ft, s_path, fi, &fk) == 0 && fk) {
                s_faces[fi] = fk;
                s_face_px[fi] = 0;
            }
        }
        if (!s_faces[fi]) continue;
        gi = fn_char_idx(s_faces[fi], cp);
        if (gi != 0) { fi_hit = fi; break; }
    }
    if (fi_hit < 0 || gi == 0) return NULL;

    FT_Face face = s_faces[fi_hit];
    if (s_face_px[fi_hit] != px) {
        fn_set_px(face, 0, (FT_UInt)px);
        s_face_px[fi_hit] = px;
    }
    if (fn_load(face, gi, FT_LOAD_RENDER) != 0) return NULL;

    FT_GlyphSlot gs = face->glyph;
    int gw = (int)gs->bitmap.width;
    int gh = (int)gs->bitmap.rows;
    if (gw > 0 && gh > 0) {
        if (gs->bitmap.pixel_mode != FT_PIXEL_MODE_GRAY ||
            !gs->bitmap.buffer || gs->bitmap.pitch < gw) {
            return NULL;
        }
    }
    if (gw < 0 || gh < 0 || gw > 64 || gh > 64) {
        return NULL;
    }
    int bytes = gw * gh;

    while (s_bytes + bytes > FT_FB_BUDGET && s_bytes > 0) {
        if (evict_one_locked() < 0) break;
    }

    int slot = -1;
    for (int i = 0; i < FT_FB_SLOTS; i++) {
        if (!s_slots[i].used) { slot = i; break; }
    }
    if (slot < 0) slot = evict_one_locked();
    if (slot < 0) return NULL;

    uint8_t *buf = bytes > 0 ? (uint8_t *)malloc((size_t)bytes) : NULL;
    if (bytes > 0 && !buf) return NULL;
    if (buf && gw > 0 && gh > 0) {
        for (int r = 0; r < gh; r++) {
            memcpy(buf + r * gw, gs->bitmap.buffer + r * gs->bitmap.pitch, (size_t)gw);
        }
    }

    s_slots[slot].cp = cp;
    s_slots[slot].px = px;
    s_slots[slot].w = (uint16_t)gw;
    s_slots[slot].h = (uint16_t)gh;
    s_slots[slot].ofs_x = (int16_t)gs->bitmap_left;
    s_slots[slot].ofs_y = (int16_t)(gs->bitmap_top - gh);
    int adv = (int)((gs->advance.x + 32) >> 6);
    if (adv <= 0 && gw > 0) adv = gw + 1;
    s_slots[slot].adv_w = (uint16_t)adv;
    s_slots[slot].alpha = buf;
    s_slots[slot].stamp = ++s_stamp;
    s_slots[slot].used = 1;
    s_bytes += bytes;
    if (out_slot) *out_slot = slot;
    return &s_slots[slot];
}

static bool ft_fb_get_glyph_dsc(const lv_font_t *font, lv_font_glyph_dsc_t *dsc_out,
                                uint32_t letter, uint32_t letter_next)
{
    (void)letter_next;
    /* Let Montserrat fallback handle LV_SYMBOL_* (U+F000..U+F8FF) */
    if (letter >= 0xF000u && letter <= 0xF8FFu) return false;

    int px = (int)(intptr_t)font->dsc;
    int slot = -1;
    pthread_mutex_lock(&s_mu);
    ft_glyph_t *g = lookup_or_render_locked(letter, px, &slot);
    if (!g) {
        pthread_mutex_unlock(&s_mu);
        return false;
    }
    dsc_out->resolved_font = font;
    dsc_out->adv_w = g->adv_w;
    dsc_out->box_w = g->w;
    dsc_out->box_h = g->h;
    dsc_out->ofs_x = g->ofs_x;
    dsc_out->ofs_y = g->ofs_y;
    dsc_out->format = LV_FONT_GLYPH_FORMAT_A8;
    dsc_out->is_placeholder = 0;
    dsc_out->gid.index = ((uint32_t)(slot + 1) << 21) | (letter & 0x1FFFFFu);
    pthread_mutex_unlock(&s_mu);
    return true;
}

static const void *ft_fb_get_glyph_bitmap(lv_font_glyph_dsc_t *g_dsc, lv_draw_buf_t *draw_buf)
{
    if (!g_dsc || !g_dsc->resolved_font || !draw_buf || !draw_buf->data) return NULL;
    int px = (int)(intptr_t)g_dsc->resolved_font->dsc;
    uint32_t raw = g_dsc->gid.index;
    uint32_t cp = raw & 0x1FFFFFu;
    int hint = (int)(raw >> 21) - 1;

    pthread_mutex_lock(&s_mu);
    ft_glyph_t *g = NULL;
    if (hint >= 0 && hint < FT_FB_SLOTS && s_slots[hint].used &&
        s_slots[hint].cp == cp && s_slots[hint].px == px) {
        g = &s_slots[hint];
        g->stamp = ++s_stamp;
    } else {
        g = lookup_or_render_locked(cp, px, NULL);
    }
    if (!g || !g->alpha || g->w == 0 || g->h == 0) {
        pthread_mutex_unlock(&s_mu);
        return NULL;
    }
    uint32_t stride = draw_buf->header.stride
                          ? draw_buf->header.stride
                          : lv_draw_buf_width_to_stride(g->w, LV_COLOR_FORMAT_A8);
    if (stride < g->w || (draw_buf->data_size > 0 && (size_t)g->h * (size_t)stride > draw_buf->data_size)) {
        pthread_mutex_unlock(&s_mu);
        return NULL;
    }
    uint8_t *dst = draw_buf->data;
    for (int r = 0; r < (int)g->h; r++) {
        memcpy(dst + (size_t)r * stride, g->alpha + r * g->w, g->w);
        if (stride > g->w) memset(dst + (size_t)r * stride + g->w, 0, stride - g->w);
    }
    pthread_mutex_unlock(&s_mu);
    return draw_buf;
}

const lv_font_t a7_font_ft_14 = {
    .get_glyph_dsc = ft_fb_get_glyph_dsc,
    .get_glyph_bitmap = ft_fb_get_glyph_bitmap,
    .line_height = 17,
    .base_line = 4,
    .dsc = (const void *)(intptr_t)14,
    .fallback = &lv_font_montserrat_14,
};

const lv_font_t a7_font_ft_18 = {
    .get_glyph_dsc = ft_fb_get_glyph_dsc,
    .get_glyph_bitmap = ft_fb_get_glyph_bitmap,
    .line_height = 22,
    .base_line = 5,
    .dsc = (const void *)(intptr_t)18,
    .fallback = &lv_font_montserrat_18,
};
