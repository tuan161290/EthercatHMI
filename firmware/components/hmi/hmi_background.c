/*
 * Background of builds that render 32-bit colour (HMI_BG_GRADIENT_ON: the Luckfox Lume, and the
 * Waveshare board with CONFIG_BOARD_LCD_RGB888): a
 * soft mesh gradient after the user's reference picture (2026-12-13): white in the top left corner,
 * a pink glow at the top, lavender in the top right, a white glow on the right, sky blue towards the
 * bottom and periwinkle in the bottom right corner.
 *
 * The reference (6000x4000) was sampled on a 17x13 grid, each point the mean of 5x5 samples 10 px
 * apart, and is stretched to the screen (3:2 to 16:9; nothing is cut off). At start-up the grid is
 * interpolated (Catmull-Rom) into a finer grid, one point every 16 px (81x51 at 1280x800, 25 KB in
 * internal RAM), and the redrawn part of every strip is filled from that grid, bilinear, before
 * anything is drawn on it (bottom layer, LV_EVENT_DRAW_MAIN_BEGIN). No dithering: 8 bits per channel
 * do not band visibly here.
 *
 * Until 2026-12-14 the whole screen was a 4 MB XRGB8888 picture in PSRAM drawn as the screen's
 * bg_image. On the Waveshare board that cost about 85 ms of a full redraw (52 ms even with the GDMA
 * copying it, since the DPI scans the frame buffers out of the same PSRAM), 0.5 s at start-up, and
 * the EtherCAT cycle overran while the CPU read it (it pushed the cycle's code out of the L2 cache).
 */

#include <stdlib.h>
#include "board_lcd_res.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "hmi_internal.h"

#if HMI_BG_GRADIENT_ON

#define GW 17
#define GH 13

/* 0xRRGGBB, rows from the top */
static const uint32_t s_grid[GH * GW] = {
    0xFFFFFF, 0xFEF4FF, 0xFCE6FF, 0xFBD9FF, 0xFBCFFF, 0xF9DBFF, 0xF7E6FE, 0xF5EFFF, 0xF2F6FF, 0xEEF4FF, 0xEDF2FF, 0xECEFFE, 0xECEDFF, 0xEAEBFF, 0xEBE9FF, 0xEAE6FF, 0xE7E2FF,
    0xFDFEFF, 0xFCF4FF, 0xFBE7FF, 0xFADDFF, 0xF8D8FF, 0xF7DEFE, 0xF4E7FE, 0xF2F0FE, 0xEEF5FF, 0xECF2FE, 0xE9F1FE, 0xE9EFFF, 0xEBEEFF, 0xEAEDFF, 0xE9EAFF, 0xE7E7FF, 0xE4E4FE,
    0xFCFDFF, 0xF9F8FE, 0xF9EDFE, 0xF8E6FF, 0xF6E2FE, 0xF3E5FF, 0xF0EBFF, 0xEEF2FE, 0xEBF3FE, 0xE9F3FF, 0xE8F1FF, 0xE8EFFF, 0xE8EEFE, 0xE9EDFF, 0xE9ECFF, 0xE7E9FE, 0xE4E6FF,
    0xF8FCFF, 0xF7FBFF, 0xF6F4FF, 0xF4EEFE, 0xF2EAFF, 0xEFECFF, 0xECEFFE, 0xE8F4FF, 0xE7F3FF, 0xE5F1FF, 0xE5F1FF, 0xE7F0FF, 0xE9EFFF, 0xE9EFFF, 0xEBEEFF, 0xE9ECFF, 0xE3E8FE,
    0xF7FAFF, 0xF2F9FF, 0xF1F8FE, 0xEFF6FF, 0xEDF3FF, 0xEAF4FE, 0xE6F4FF, 0xE4F2FF, 0xE2F0FF, 0xE1F1FF, 0xE3F0FF, 0xE6EFFF, 0xEAF0FF, 0xEAF0FE, 0xEDF0FF, 0xEBEEFF, 0xE5EAFE,
    0xF2F9FF, 0xEFF8FF, 0xEDF6FF, 0xEBF5FF, 0xE7F3FF, 0xE3F2FF, 0xDFF1FF, 0xDDEFFF, 0xDDEFFE, 0xDDEEFE, 0xE2EFFF, 0xE6EFFF, 0xE9F1FE, 0xEFF3FF, 0xF1F3FF, 0xEFF1FE, 0xE9ECFF,
    0xEFF8FF, 0xEBF5FF, 0xE7F5FE, 0xE4F3FE, 0xE0F2FF, 0xDCEFFE, 0xD7EEFE, 0xD6EDFF, 0xD7EDFE, 0xDBEEFF, 0xDEEEFE, 0xE5EEFF, 0xEAF2FF, 0xF2F4FF, 0xF6F6FE, 0xF5F4FF, 0xEBECFF,
    0xEBF5FF, 0xE6F4FF, 0xE0F2FF, 0xDDF0FF, 0xD8EFFF, 0xD3ECFF, 0xCDEAFE, 0xCFEAFE, 0xD1EAFF, 0xD6EAFF, 0xDBECFE, 0xE2EDFF, 0xEAF0FE, 0xF2F4FF, 0xFCF9FF, 0xF7F5FF, 0xE8EBFF,
    0xE5F3FE, 0xE0F1FF, 0xDCEFFE, 0xD6EDFF, 0xD0EBFF, 0xCCE9FF, 0xC7E7FE, 0xC8E6FF, 0xCCE6FF, 0xD1E7FF, 0xD7E9FF, 0xDEEBFE, 0xE5EEFF, 0xEDF1FF, 0xF2F4FF, 0xE6F0FF, 0xD4E7FE,
    0xE0F0FF, 0xDBEEFF, 0xD6ECFF, 0xCFEAFE, 0xCAE7FE, 0xC5E5FE, 0xBFE2FE, 0xC0E1FF, 0xC4E2FF, 0xC8E4FF, 0xCFE5FF, 0xD6E7FF, 0xDDEAFF, 0xDCECFF, 0xD6ECFF, 0xCCE7FE, 0xBEDDFF,
    0xDBEEFF, 0xD5ECFF, 0xCFE9FE, 0xC9E6FE, 0xC4E3FF, 0xBEE1FF, 0xB8DEFF, 0xB6DDFF, 0xBADDFF, 0xBFDFFE, 0xC4E0FE, 0xC7E2FF, 0xC6E4FF, 0xC3E4FF, 0xBDE1FE, 0xB4DCFE, 0xA9CDFF,
    0xD5EAFF, 0xCFE8FF, 0xC9E5FF, 0xC3E3FF, 0xBDE0FE, 0xB6DDFF, 0xB0DAFF, 0xABD7FF, 0xAED8FF, 0xB2D9FF, 0xB2DAFF, 0xB1DBFE, 0xAFDBFE, 0xABD8FF, 0xA6D5FE, 0x9ECDFE, 0x95B4FF,
    0xCFE8FF, 0xC8E4FF, 0xC2E1FE, 0xBCDFFF, 0xB5DCFE, 0xAED8FF, 0xA8D6FE, 0xA2D1FE, 0x9FD1FF, 0x9FD1FE, 0x9DD2FE, 0x9DD2FE, 0x9BCFFF, 0x98CCFE, 0x91C7FE, 0x8BB3FE, 0x849CFE,
};

#define STEP_SH 4
#define STEP    (1 << STEP_SH) /* pixels between two points of the fine grid */

static int s_fw;          /* fine grid: points per row */
static uint16_t *s_fine;  /* rows of s_fw points, B, G, R each as 8.8 fixed point, at most 255.0 */

static float catmull_rom(float p0, float p1, float p2, float p3, float t)
{
    return p1 + 0.5f * t * (p2 - p0 + t * (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3 + t * (3.0f * (p1 - p2) + p3 - p0)));
}

static int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

/* Grid cell and position in it of pixel p of n along an axis of g grid points. */
static int cell(int p, int n, int g, float *t)
{
    const float x = (float)p * (float)(g - 1) / (float)(n - 1);
    const int i = clampi((int)x, 0, g - 2);
    *t = x - (float)i;
    return i;
}

/* Colour channel c (0 B, 1 G, 2 R) of the reference grid at screen pixel (x, y). */
static float sample(int x, int y, int c)
{
    float tx, ty;
    const int i = cell(x, BOARD_UI_H_RES, GW, &tx), j = cell(y, BOARD_UI_V_RES, GH, &ty);
    float col[4];
    for (int k = 0; k < 4; k++) {
        const uint32_t *row = s_grid + clampi(j - 1 + k, 0, GH - 1) * GW;
        float p[4];
        for (int m = 0; m < 4; m++) {
            p[m] = (float)((row[clampi(i - 1 + m, 0, GW - 1)] >> (8 * c)) & 0xFF);
        }
        col[k] = catmull_rom(p[0], p[1], p[2], p[3], tx);
    }
    return catmull_rom(col[0], col[1], col[2], col[3], ty);
}

/* One channel of fine-grid point i on line y (8.8): rows r0 and r1 mixed by ty / STEP. */
static inline int32_t point(const uint16_t *r0, const uint16_t *r1, int i, int ty, int c)
{
    return ((int32_t)r0[i * 3 + c] * (STEP - ty) + (int32_t)r1[i * 3 + c] * ty) >> STEP_SH;
}

/* Pixels x1..x2 of screen line y into out (XRGB8888). Within 16 px the channels are stepped
 * linearly; R and B share one 32-bit accumulator (R in bits 16-31, B in 0-15, 8.8 each): the
 * values stay between 0.5 and 255.5 (0.5 added for rounding, each step rounded down), so the B
 * field never borrows from or carries into R. */
static void fill_line(uint32_t *out, int y, int x1, int x2)
{
    const int j = y >> STEP_SH, ty = y & (STEP - 1);
    const uint16_t *r0 = s_fine + (size_t)j * s_fw * 3, *r1 = r0 + (size_t)s_fw * 3;
    int32_t b0 = point(r0, r1, x1 >> STEP_SH, ty, 0), g0 = point(r0, r1, x1 >> STEP_SH, ty, 1),
            q0 = point(r0, r1, x1 >> STEP_SH, ty, 2);
    for (int x = x1; x <= x2;) {
        const int i = x >> STEP_SH, k = x & (STEP - 1);
        const int n = LV_MIN(STEP - k, x2 - x + 1);
        const int32_t b1 = point(r0, r1, i + 1, ty, 0), g1 = point(r0, r1, i + 1, ty, 1), q1 = point(r0, r1, i + 1, ty, 2);
        const int32_t db = (b1 - b0) >> STEP_SH, dg = (g1 - g0) >> STEP_SH, dq = (q1 - q0) >> STEP_SH;
        uint32_t rb = ((uint32_t)(q0 + dq * k + 0x80) << 16) + (uint32_t)(b0 + db * k + 0x80);
        uint32_t g = (uint32_t)(g0 + dg * k + 0x80);
        const uint32_t drb = ((uint32_t)dq << 16) + (uint32_t)db;
        for (int m = 0; m < n; m++) {
            *out++ = 0xFF000000u | ((rb >> 8) & 0x00FF00FFu) | (g & 0xFF00u);
            rb += drb;
            g += (uint32_t)dg;
        }
        x += n;
        b0 = b1;
        g0 = g1;
        q0 = q1;
    }
}

/* The bottom layer starts to draw in a layer (LVGL task): fill its part of the gradient into the
 * layer's buffer. Nothing else writes that buffer now: the bottom layer is the first object drawn
 * in the area (lv_refr.c refr_area_part), and LVGL runs no draw threads here (LV_USE_OS 0). */
static void bg_draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_draw_buf_t *buf = layer ? layer->draw_buf : NULL;
    if (buf == NULL) {
        return;
    }
    const lv_area_t *c = &layer->_clip_area, *b = &layer->buf_area; /* lv_area_intersect is private in 9.6 */
    const lv_area_t a = {LV_MAX(c->x1, b->x1), LV_MAX(c->y1, b->y1), LV_MIN(LV_MIN(c->x2, b->x2), BOARD_UI_H_RES - 1),
                         LV_MIN(LV_MIN(c->y2, b->y2), BOARD_UI_V_RES - 1)};
    if (a.x1 < 0 || a.y1 < 0 || a.x1 > a.x2 || a.y1 > a.y2) {
        return;
    }
    if (buf->header.cf != LV_COLOR_FORMAT_XRGB8888 && buf->header.cf != LV_COLOR_FORMAT_ARGB8888) {
        /* Another kind of layer (none expected): the grid's mean colour. */
        lv_draw_rect_dsc_t d;
        lv_draw_rect_dsc_init(&d);
        d.bg_color = lv_color_hex(0xE4EEFF);
        lv_draw_rect(layer, &d, &a);
        return;
    }
    for (int32_t y = a.y1; y <= a.y2; y++) {
        uint32_t *row = (uint32_t *)(buf->data + (size_t)(y - b->y1) * buf->header.stride) + (a.x1 - b->x1);
        fill_line(row, (int)y, (int)a.x1, (int)a.x2);
    }
}

bool hmi_background_attach(lv_obj_t *scr)
{
    if (s_fine == NULL) {
        const int64_t t0 = esp_timer_get_time();
        const int w = BOARD_UI_H_RES, h = BOARD_UI_V_RES;
        const int fw = (w + STEP - 1) / STEP + 1, fh = (h + STEP - 1) / STEP + 1;
        const size_t size = (size_t)fw * fh * 3 * sizeof(uint16_t);
        uint16_t *f = heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (f == NULL) {
            f = heap_caps_malloc(size, MALLOC_CAP_8BIT);
        }
        if (f == NULL) {
            return false;
        }
        for (int j = 0; j < fh; j++) {
            for (int i = 0; i < fw; i++) {
                for (int c = 0; c < 3; c++) {
                    const float v = sample(LV_MIN(i * STEP, w - 1), LV_MIN(j * STEP, h - 1), c);
                    f[((size_t)j * fw + i) * 3 + c] = (uint16_t)clampi((int)(v * 256.0f + 0.5f), 0, 255 * 256);
                }
            }
        }
        s_fw = fw;
        s_fine = f;
        ESP_LOGI("hmi_bg", "background grid %dx%d (%u B) in %d ms", fw, fh, (unsigned)size,
                 (int)((esp_timer_get_time() - t0) / 1000));
    }
    lv_obj_t *bottom = lv_display_get_layer_bottom(lv_obj_get_display(scr));
    lv_obj_set_style_bg_opa(scr, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(bottom, LV_OPA_TRANSP, 0); /* else its fill covers the gradient */
    lv_obj_add_event_cb(bottom, bg_draw_cb, LV_EVENT_DRAW_MAIN_BEGIN, NULL);
    return true;
}

#endif /* HMI_BG_GRADIENT_ON */
