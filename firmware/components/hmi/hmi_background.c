/*
 * Background picture of builds that render 32-bit colour (HMI_BG_GRADIENT_ON: the Luckfox Lume, and the
 * Waveshare board with CONFIG_BOARD_LCD_RGB888): a
 * soft mesh gradient after the user's reference picture (2026-12-13): white in the top left corner,
 * a pink glow at the top, lavender in the top right, a white glow on the right, sky blue towards the
 * bottom and periwinkle in the bottom right corner.
 *
 * The reference (6000x4000) was sampled on a 17x13 grid, each point the mean of 5x5 samples 10 px
 * apart, and is stretched to the screen (3:2 to 16:9; nothing is cut off). At start-up the grid is
 * interpolated once (Catmull-Rom, rows then columns) into a BOARD_UI_H_RES x BOARD_UI_V_RES XRGB8888
 * picture (3.7 MB at 1280x720, 4 MB at 1280x800, in PSRAM on the ESP), which the screen draws as its background image: a plain copy of the
 * redrawn area, cheaper than LVGL's per-pixel gradients. No dithering: 8 bits per channel do not band
 * visibly here.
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

static lv_image_dsc_t s_img;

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

const lv_image_dsc_t *hmi_background_image(void)
{
    if (s_img.data) {
        return &s_img;
    }
    const int64_t t0 = esp_timer_get_time();
    const int w = BOARD_UI_H_RES, h = BOARD_UI_V_RES;
    uint32_t *px = heap_caps_malloc((size_t)w * h * sizeof(uint32_t), MALLOC_CAP_SPIRAM);
    float *rows = heap_caps_malloc((size_t)GH * w * 3 * sizeof(float), MALLOC_CAP_SPIRAM);
    if (px == NULL || rows == NULL) {
        heap_caps_free(px);
        heap_caps_free(rows);
        return NULL;
    }
    /* Each grid row across the screen width. */
    for (int j = 0; j < GH; j++) {
        for (int x = 0; x < w; x++) {
            float t;
            const int i = cell(x, w, GW, &t);
            for (int c = 0; c < 3; c++) {
                float p[4];
                for (int k = 0; k < 4; k++) {
                    p[k] = (float)((s_grid[j * GW + clampi(i - 1 + k, 0, GW - 1)] >> (8 * c)) & 0xFF);
                }
                rows[((size_t)j * w + x) * 3 + c] = catmull_rom(p[0], p[1], p[2], p[3], t);
            }
        }
    }
    /* Then down the screen height. */
    for (int y = 0; y < h; y++) {
        float t;
        const int j = cell(y, h, GH, &t);
        const float *r[4];
        for (int k = 0; k < 4; k++) {
            r[k] = rows + (size_t)clampi(j - 1 + k, 0, GH - 1) * w * 3;
        }
        uint32_t *out = px + (size_t)y * w;
        for (int x = 0; x < w; x++) {
            uint32_t v = 0xFF000000u;
            for (int c = 0; c < 3; c++) {
                const size_t o = (size_t)x * 3 + c;
                const float f = catmull_rom(r[0][o], r[1][o], r[2][o], r[3][o], t);
                v |= (uint32_t)clampi((int)(f + 0.5f), 0, 255) << (8 * c);
            }
            out[x] = v;
        }
    }
    heap_caps_free(rows);
    s_img.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_img.header.cf = LV_COLOR_FORMAT_XRGB8888;
    s_img.header.w = (uint32_t)w;
    s_img.header.h = (uint32_t)h;
    s_img.header.stride = (uint32_t)w * sizeof(uint32_t);
    s_img.data_size = (uint32_t)((size_t)w * h * sizeof(uint32_t));
    s_img.data = (const uint8_t *)px;
    ESP_LOGI("hmi_bg", "background %dx%d in %d ms", w, h, (int)((esp_timer_get_time() - t0) / 1000));
    return &s_img;
}

#endif /* HMI_BG_GRADIENT_ON */
