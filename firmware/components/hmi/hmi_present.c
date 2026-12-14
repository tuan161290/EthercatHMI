/*
 * Tear-free display for a panel shown rotated (BOARD_LCD_ROTATION != 0: the Waveshare 10.1-DSI-TOUCH-A,
 * 800x1280 portrait shown 1280x800).
 *
 * With one frame buffer every rendered strip lands on the visible picture, so a dialog's dimmed
 * overlay (a full redraw, 110-170 ms on that board, `bench` 2026-12-12) is seen sweeping down the
 * screen (user, 2026-12-12). Here the DPI panel has two frame buffers:
 *   - LVGL renders strips of the HMI (partial mode, two internal draw buffers);
 *   - each strip is turned by the PPA straight into the hidden buffer (no CPU, no extra buffer),
 *     queued, while LVGL renders the next strip into the other draw buffer: the PPA's done
 *     interrupt hands the draw buffer back (lv_display_flush_ready);
 *   - after the last strip of a refresh the hidden buffer is shown (esp_lcd_panel_draw_bitmap with a
 *     pointer inside it only switches the DPI scan-out, esp_lcd_panel_dpi.c) and, once the panel has
 *     started on it, the areas of this refresh are copied by the PPA into the other buffer, so both
 *     hold the same picture again. LVGL does not wait for that: the next refresh does, before its
 *     first strip (usually long after the frame end).
 * The CPU never reads or writes the frame buffers.
 *
 * 2026-12-14, full redraw of Main in 24-bit: the rotations took 22 ms and the swap 1-14 ms of the
 * LVGL task while it waited; both now overlap with rendering (a second 123 KB draw buffer).
 *
 * With CONFIG_BOARD_LCD_RGB888 (user, 2026-12-14) LVGL renders XRGB8888 and the frame buffers are
 * RGB888: the PPA drops the X byte while it turns the strip, so 32-bit rendering costs no extra pass.
 *
 * The copy is queued (PPA_TRANS_MODE_NON_BLOCKING) and LVGL goes on at once: a full-screen copy reads
 * and writes 2 MB of PSRAM and took 29 ms of the LVGL task's time (probe 2026-12-13). The PPA runs its
 * jobs in order (ppa_core.c, one engine queue), so the next frame's first strip, rotated with
 * PPA_TRANS_MODE_BLOCKING into the same buffer, lands after the copy, and the next swap comes after that.
 */

#include "sdkconfig.h"
#include "hmi_internal.h"

#if BOARD_LCD_ROTATION != 0

#include "driver/ppa.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "hmi_present";

#define DRAW_BUF_LINES 48  /* HMI lines per strip, as the single-buffer path (hmi.c) */
#define MAX_RECTS      32  /* areas kept per refresh; more are merged into their bounding box */
#define SWAP_WAIT_MS   50  /* a frame takes about 17 ms at 60 Hz */

#if CONFIG_BOARD_LCD_RGB888
#if LV_COLOR_DEPTH != 32
#error "CONFIG_BOARD_LCD_RGB888 needs LVGL in XRGB8888 (CONFIG_LV_COLOR_FORMAT_XRGB8888)"
#endif
#define FB_BYTES 3 /* bytes per frame-buffer pixel */
#define FB_CM    PPA_SRM_COLOR_MODE_RGB888
#define LV_CM    PPA_SRM_COLOR_MODE_ARGB8888 /* LVGL's XRGB8888: B, G, R, X in memory, as the PPA's ARGB8888 */
#define LV_CF    LV_COLOR_FORMAT_XRGB8888
#else
#define FB_BYTES 2
#define FB_CM    PPA_SRM_COLOR_MODE_RGB565
#define LV_CM    PPA_SRM_COLOR_MODE_RGB565
#define LV_CF    LV_COLOR_FORMAT_RGB565
#endif
/* A strip is about 123 KB of internal DMA RAM either way: 48 lines in RGB565, 24 in XRGB8888. */
#define STRIP_LINES (DRAW_BUF_LINES * 2 / (LV_COLOR_DEPTH / 8))

typedef struct {
    int16_t x1, y1, x2, y2; /* panel coordinates, inclusive */
} rect_t;

static struct {
    esp_lcd_panel_handle_t panel;
    uint8_t *fb[2];
    int hidden; /* index of the buffer being drawn */
    ppa_client_handle_t srm;
    SemaphoreHandle_t frame_done;
    rect_t rect[MAX_RECTS];
    int n_rect;
    bool copy_pending; /* buffers swapped; the areas in rect[] still to be copied into the hidden one */
} s_p;

/* DPI DMA finished one frame: from the next one on it scans the buffer selected last. ISR. */
static IRAM_ATTR bool frame_done_cb(esp_lcd_panel_handle_t panel, esp_lcd_dpi_panel_event_data_t *edata, void *user)
{
    (void)panel;
    (void)edata;
    (void)user;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_p.frame_done, &woken);
    return woken == pdTRUE;
}

/* The panel rectangle of an HMI area (lcd_ppa.c of esp_lvgl_port, lv_display_rotate_area). */
static rect_t to_panel(const lv_area_t *a)
{
    rect_t r;
#if BOARD_LCD_ROTATION == 90
    r.x1 = (int16_t)a->y1;
    r.x2 = (int16_t)a->y2;
    r.y1 = (int16_t)(BOARD_UI_H_RES - a->x2 - 1);
    r.y2 = (int16_t)(BOARD_UI_H_RES - a->x1 - 1);
#else /* 270 */
    r.x1 = (int16_t)(BOARD_UI_V_RES - a->y2 - 1);
    r.x2 = (int16_t)(BOARD_UI_V_RES - a->y1 - 1);
    r.y1 = (int16_t)a->x1;
    r.y2 = (int16_t)a->x2;
#endif
    return r;
}

static void remember(rect_t r)
{
    if (s_p.n_rect < MAX_RECTS) {
        s_p.rect[s_p.n_rect++] = r;
        return;
    }
    rect_t *b = &s_p.rect[MAX_RECTS - 1]; /* list full: grow the last one */
    b->x1 = LV_MIN(b->x1, r.x1);
    b->y1 = LV_MIN(b->y1, r.y1);
    b->x2 = LV_MAX(b->x2, r.x2);
    b->y2 = LV_MAX(b->y2, r.y2);
}

static esp_err_t ppa_run(const void *in, uint32_t in_w, uint32_t in_h, uint32_t in_x, uint32_t in_y, uint32_t w,
                         uint32_t h, bool from_lvgl, uint8_t *out, uint32_t out_x, uint32_t out_y, ppa_srm_rotation_angle_t angle,
                         ppa_trans_mode_t mode, void *user)
{
    const ppa_srm_oper_config_t op = {
        .in = {.buffer = in, .pic_w = in_w, .pic_h = in_h, .block_w = w, .block_h = h,
               .block_offset_x = in_x, .block_offset_y = in_y, .srm_cm = from_lvgl ? LV_CM : FB_CM},
        .out = {.buffer = out, .buffer_size = (uint32_t)BOARD_LCD_H_RES * BOARD_LCD_V_RES * FB_BYTES,
                .pic_w = BOARD_LCD_H_RES, .pic_h = BOARD_LCD_V_RES, .block_offset_x = out_x,
                .block_offset_y = out_y, .srm_cm = FB_CM},
        .rotation_angle = angle,
        .scale_x = 1.0f,
        .scale_y = 1.0f,
        .mode = mode,
        .user_data = user,
    };
    return ppa_do_scale_rotate_mirror(s_p.srm, &op);
}

/* PPA finished a job (ISR): a strip's rotation carries its display, which may take the next strip
 * into that draw buffer now. The frame-buffer copies carry NULL. */
static bool ppa_done_cb(ppa_client_handle_t client, ppa_event_data_t *ev, void *user)
{
    (void)client;
    (void)ev;
    if (user != NULL) {
        lv_display_flush_ready((lv_display_t *)user);
    }
    return false;
}

/* The last refresh swapped the buffers: once the panel scans the new one (frame end), bring the other
 * one up to date by copying that refresh's areas into it. Queued before anything else is drawn
 * there; the PPA runs its jobs in order. */
static void copy_back(void)
{
    if (!s_p.copy_pending) {
        return;
    }
    s_p.copy_pending = false;
    if (xSemaphoreTake(s_p.frame_done, pdMS_TO_TICKS(SWAP_WAIT_MS)) != pdTRUE) {
        ESP_LOGW(TAG, "no frame-done event within %d ms", SWAP_WAIT_MS);
    }
    const int shown = s_p.hidden ^ 1;
    for (int i = 0; i < s_p.n_rect; i++) {
        const rect_t *q = &s_p.rect[i];
        const uint32_t qw = (uint32_t)(q->x2 - q->x1 + 1), qh = (uint32_t)(q->y2 - q->y1 + 1);
        const esp_err_t err = ppa_run(s_p.fb[shown], BOARD_LCD_H_RES, BOARD_LCD_V_RES, (uint32_t)q->x1, (uint32_t)q->y1, qw,
                                      qh, false, s_p.fb[s_p.hidden], (uint32_t)q->x1, (uint32_t)q->y1,
                                      PPA_SRM_ROTATION_ANGLE_0, PPA_TRANS_MODE_NON_BLOCKING, NULL);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "PPA copy failed: %s", esp_err_to_name(err));
        }
    }
    s_p.n_rect = 0;
}

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
    copy_back(); /* the first strip of a refresh, if the last one swapped */
    const bool last = lv_display_flush_is_last(disp);
    const rect_t r = to_panel(area);
    const uint32_t w = (uint32_t)lv_area_get_width(area), h = (uint32_t)lv_area_get_height(area);
    /* The last strip waits for its rotation (and every one before it): the swap follows. */
    esp_err_t err = ppa_run(px, w, h, 0, 0, w, h, true, s_p.fb[s_p.hidden], (uint32_t)r.x1, (uint32_t)r.y1,
                            BOARD_LCD_ROTATION == 90 ? PPA_SRM_ROTATION_ANGLE_90 : PPA_SRM_ROTATION_ANGLE_270,
                            last ? PPA_TRANS_MODE_BLOCKING : PPA_TRANS_MODE_NON_BLOCKING, last ? NULL : disp);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "PPA rotate failed: %s", esp_err_to_name(err));
        lv_display_flush_ready(disp);
        return;
    }
    remember(r);

    if (last) {
        int y1 = BOARD_LCD_V_RES, y2 = -1;
        for (int i = 0; i < s_p.n_rect; i++) {
            y1 = LV_MIN(y1, s_p.rect[i].y1);
            y2 = LV_MAX(y2, s_p.rect[i].y2);
        }
        /* Show the hidden buffer (only these lines need a cache write-back: the PPA wrote them). The
         * panel takes it at the end of the frame being sent; copy_back() waits for that. */
        xSemaphoreTake(s_p.frame_done, 0);
        esp_lcd_panel_draw_bitmap(s_p.panel, 0, y1, BOARD_LCD_H_RES, y2 + 1, s_p.fb[s_p.hidden]);
        s_p.hidden ^= 1;
        s_p.copy_pending = true;
        lv_display_flush_ready(disp);
    }
}

lv_display_t *hmi_present_create(esp_lcd_panel_handle_t panel)
{
    void *fb0 = NULL, *fb1 = NULL;
    ESP_RETURN_ON_FALSE(esp_lcd_dpi_panel_get_frame_buffer(panel, 2, &fb0, &fb1) == ESP_OK && fb0 && fb1, NULL, TAG,
                        "the panel needs two frame buffers (num_fbs = 2)");
    s_p.panel = panel;
    s_p.fb[0] = fb0;
    s_p.fb[1] = fb1;
    s_p.hidden = 1; /* the DPI starts on buffer 0 */
    s_p.frame_done = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(s_p.frame_done, NULL, TAG, "semaphore");
    /* Room for the queued copies of one frame plus the rotations of the next (one at a time). */
    const ppa_client_config_t pc = {.oper_type = PPA_OPERATION_SRM, .max_pending_trans_num = MAX_RECTS + 2};
    ESP_RETURN_ON_FALSE(ppa_register_client(&pc, &s_p.srm) == ESP_OK, NULL, TAG, "PPA client");
    const ppa_event_callbacks_t pcb = {.on_trans_done = ppa_done_cb};
    ESP_RETURN_ON_FALSE(ppa_client_register_event_callbacks(s_p.srm, &pcb) == ESP_OK, NULL, TAG, "PPA callback");
    const esp_lcd_dpi_panel_event_callbacks_t cbs = {.on_frame_buf_complete = frame_done_cb};
    ESP_RETURN_ON_FALSE(esp_lcd_dpi_panel_register_event_callbacks(panel, &cbs, NULL) == ESP_OK, NULL, TAG,
                        "DPI callbacks");

    const size_t size = (size_t)BOARD_UI_H_RES * STRIP_LINES * (LV_COLOR_DEPTH / 8);
    void *buf = heap_caps_aligned_alloc(CONFIG_LV_DRAW_BUF_ALIGN, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    ESP_RETURN_ON_FALSE(buf, NULL, TAG, "draw buffer (%u B internal)", (unsigned)size);
    /* A second one lets LVGL render while the PPA turns the strip before; without it LVGL waits. */
    void *buf2 = heap_caps_aligned_alloc(CONFIG_LV_DRAW_BUF_ALIGN, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (buf2 == NULL) {
        ESP_LOGW(TAG, "one draw buffer only (%u B more internal RAM needed for two)", (unsigned)size);
    }

    lv_display_t *d = lv_display_create(BOARD_LCD_H_RES, BOARD_LCD_V_RES);
    ESP_RETURN_ON_FALSE(d, NULL, TAG, "LVGL display");
    lv_display_set_color_format(d, LV_CF);
    lv_display_set_buffers(d, buf, buf2, size, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(d, flush_cb);
    lv_display_set_rotation(d, BOARD_LCD_ROTATION == 90 ? LV_DISPLAY_ROTATION_90 : LV_DISPLAY_ROTATION_270);
    ESP_LOGI(TAG, "two frame buffers (%d bpp), %d draw buffers, PPA rotation %d", FB_BYTES * 8, buf2 ? 2 : 1,
             BOARD_LCD_ROTATION);
    return d;
}

void *hmi_present_front(void)
{
    return s_p.panel ? s_p.fb[s_p.hidden ^ 1] : NULL;
}

#else

void *hmi_present_front(void)
{
    return NULL;
}

#endif
