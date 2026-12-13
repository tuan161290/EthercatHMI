/*
 * Luckfox Lume display and touch: the shared board API (components/board/include/board_display.h)
 * on Linux.
 *
 * Frame buffer: sunxi DRM's fbdev emulation (/dev/fb0, 32 bpp). The stock image sets it up with two
 * pages (yres_virtual = 2 x yres, seen 2026-12-12 on the 7" 1024x600 image); if it has only one,
 * yres_virtual is asked for, else the picture is written in place (may tear).
 *
 * The HMI lays out a landscape picture (BOARD_UI_*, 1280x720 for the 9-DSI-TOUCH-B); the panel is
 * 720x1280 portrait. LVGL renders strips (partial mode, as on the ESP boards, so hmi_display.c's
 * colour balance works unchanged) into a whole copy of the picture (the "shadow", in LVGL's colour
 * format: XRGB8888 on the Lume since 2026-12-13, so it is the 32 bpp frame buffer's own pixel). At the end
 * of a frame the changed areas, and those of the frame before (the hidden page lacks them), are turned
 * by LUME_PANEL_ROTATION and converted to the frame buffer's format in the hidden page; then the
 * display pans to it, so a frame is never shown half drawn (the same idea as hmi_present.c with the PPA).
 * Turning is done by the CPU here; the T153's G2D can do it (G2D_ROTATE, used by the
 * luckfox_lvgl_demo build of 2026-12-12) and is the next step if the CPU time matters.
 *
 * Touch: the evdev device of the panel's touch controller (gt9xx vendor driver) reports panel
 * coordinates; they are turned back the same way.
 *
 * On the board (2026-12-13): 270 is right side up (90 was upside down) and taps land on the widget
 * under the finger; EHMI_ROTATION changes the turn without a rebuild.
 */

#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include "board_display.h"
#include "board_display_lume.h"
#include "esp_log.h"
#include "lume_port.h"

static const char *TAG = "lcd";

#define UI_W BOARD_UI_H_RES
#define UI_H BOARD_UI_V_RES
#define MAX_AREAS 32

#ifndef FBIO_WAITFORVSYNC
#define FBIO_WAITFORVSYNC _IOW('F', 0x20, uint32_t)
#endif

typedef struct {
    int32_t x1, y1, x2, y2;
} rect_t;

static struct {
    int fd;
    uint8_t *mem;
    size_t mem_len;
    struct fb_var_screeninfo var;
    uint32_t line; /* bytes per line */
    uint32_t bpp;  /* bytes per pixel: 2 or 4 */
    int pages;     /* 1 or 2 */
    int front;     /* page on the screen */
    int rot;       /* 0, 90, 180, 270 (clockwise, picture -> panel) */
    uint32_t *lut;  /* RGB565 -> frame buffer pixel (16-bit LVGL, 4-byte frame buffer) */
    bool fb_xrgb;   /* 4-byte frame buffer laid out as XRGB8888: pixels are copied as they are */
    uint32_t alpha; /* the frame buffer's alpha field, all ones (opaque) */
    lume_px_t *shadow;
    rect_t cur[MAX_AREAS], prev[MAX_AREAS];
    int n_cur, n_prev;
    char backlight[160]; /* /sys/class/backlight/<name> */
    int bl_max;
} s_fb = {.fd = -1};

/* ---- board API ---- */

board_lcd_panel_t board_lcd_panel_default(void)
{
    return BOARD_LCD_PANEL_NEW;
}

const char *board_lcd_panel_name(board_lcd_panel_t panel)
{
    (void)panel;
    return LUME_PANEL_NAME;
}

static uint32_t channel(uint32_t v, uint32_t bits, const struct fb_bitfield *f)
{
    /* v has `bits` (5 or 6) bits: widen to 8 bits (top bits repeated), then fit the field */
    const uint32_t v8 = (v << (8 - bits)) | (v >> (2 * bits - 8));
    const uint32_t x = f->length <= 8 ? v8 >> (8 - f->length) : v8 << (f->length - 8);
    return (x & ((1u << f->length) - 1)) << f->offset;
}

static bool lut_build(void)
{
    if (s_fb.bpp != 4) {
        return true;
    }
    s_fb.alpha = s_fb.var.transp.length ? ((1u << s_fb.var.transp.length) - 1) << s_fb.var.transp.offset : 0;
    s_fb.fb_xrgb = s_fb.var.red.offset == 16 && s_fb.var.red.length == 8 && s_fb.var.green.offset == 8 &&
                   s_fb.var.green.length == 8 && s_fb.var.blue.offset == 0 && s_fb.var.blue.length == 8;
#if LV_COLOR_DEPTH == 32
    return true; /* other 4-byte layouts are converted pixel by pixel (fb_pixel()) */
#else
    s_fb.lut = malloc(65536 * sizeof(uint32_t));
    if (s_fb.lut == NULL) {
        return false;
    }
    for (uint32_t c = 0; c < 65536; c++) {
        s_fb.lut[c] = channel(c >> 11, 5, &s_fb.var.red) | channel((c >> 5) & 0x3F, 6, &s_fb.var.green) |
                      channel(c & 0x1F, 5, &s_fb.var.blue) | s_fb.alpha;
    }
    return true;
#endif
}

/* One picture pixel as the frame buffer wants it (4-byte frame buffer). */
static inline uint32_t fb_pixel(lume_px_t c)
{
#if LV_COLOR_DEPTH == 32
    if (s_fb.fb_xrgb) {
        return (c & 0xFFFFFFu) | s_fb.alpha;
    }
    return channel((c >> 16) & 0xFF, 8, &s_fb.var.red) | channel((c >> 8) & 0xFF, 8, &s_fb.var.green) |
           channel(c & 0xFF, 8, &s_fb.var.blue) | s_fb.alpha;
#else
    return s_fb.lut[c];
#endif
}

/* One picture pixel for a 2-byte (RGB565) frame buffer. */
static inline uint16_t fb_pixel16(lume_px_t c)
{
#if LV_COLOR_DEPTH == 32
    return (uint16_t)(((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F));
#else
    return c;
#endif
}

static void backlight_find(void)
{
    const char *want = lume_env("EHMI_BACKLIGHT", NULL);
    DIR *d = opendir("/sys/class/backlight");
    if (d == NULL) {
        return;
    }
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.' || (want && strcmp(e->d_name, want) != 0)) {
            continue;
        }
        char p[200], t[32];
        snprintf(p, sizeof(p), "/sys/class/backlight/%s/max_brightness", e->d_name);
        if (lume_read_text(p, t, sizeof(t)) && atoi(t) > 0) {
            snprintf(s_fb.backlight, sizeof(s_fb.backlight), "/sys/class/backlight/%s", e->d_name);
            s_fb.bl_max = atoi(t);
            break;
        }
    }
    closedir(d);
    if (s_fb.backlight[0]) {
        ESP_LOGI(TAG, "backlight %s (max %d)", s_fb.backlight, s_fb.bl_max);
    } else {
        ESP_LOGW(TAG, "no backlight in /sys/class/backlight: brightness is not adjustable");
    }
}

esp_err_t board_lcd_init(board_lcd_panel_t panel, board_lcd_t *out)
{
    (void)panel;
    const char *dev = lume_env("EHMI_FBDEV", LUME_FBDEV);
    s_fb.rot = atoi(lume_env("EHMI_ROTATION", "-1"));
    if (s_fb.rot != 0 && s_fb.rot != 90 && s_fb.rot != 180 && s_fb.rot != 270) {
        s_fb.rot = LUME_PANEL_ROTATION;
    }
    s_fb.fd = open(dev, O_RDWR | O_CLOEXEC);
    if (s_fb.fd < 0) {
        ESP_LOGE(TAG, "%s: %s", dev, strerror(errno));
        return ESP_ERR_NOT_FOUND;
    }
    struct fb_fix_screeninfo fix;
    if (ioctl(s_fb.fd, FBIOGET_VSCREENINFO, &s_fb.var) != 0 || ioctl(s_fb.fd, FBIOGET_FSCREENINFO, &fix) != 0) {
        ESP_LOGE(TAG, "%s: no screen info: %s", dev, strerror(errno));
        return ESP_FAIL;
    }
    if (s_fb.var.bits_per_pixel != 32 && s_fb.var.bits_per_pixel != 16) {
        ESP_LOGE(TAG, "%s: %u bits per pixel not handled", dev, s_fb.var.bits_per_pixel);
        return ESP_ERR_NOT_SUPPORTED;
    }
    s_fb.bpp = s_fb.var.bits_per_pixel / 8;
    const uint32_t pw = s_fb.var.xres, ph = s_fb.var.yres;
    const bool sideways = s_fb.rot == 90 || s_fb.rot == 270;
    if ((sideways ? ph : pw) != UI_W || (sideways ? pw : ph) != UI_H) {
        ESP_LOGW(TAG, "panel %ux%u, turned %d deg, does not match the HMI's %dx%d: the picture is cut or framed",
                 pw, ph, s_fb.rot, UI_W, UI_H);
    }
    /* Two pages if the frame buffer has (or gets) room for them. */
    if (s_fb.var.yres_virtual < 2 * ph) {
        struct fb_var_screeninfo v = s_fb.var;
        v.yres_virtual = 2 * ph;
        if (ioctl(s_fb.fd, FBIOPUT_VSCREENINFO, &v) == 0) {
            ioctl(s_fb.fd, FBIOGET_VSCREENINFO, &s_fb.var);
            ioctl(s_fb.fd, FBIOGET_FSCREENINFO, &fix);
        }
    }
    s_fb.line = fix.line_length;
    s_fb.pages = s_fb.var.yres_virtual >= 2 * ph && fix.smem_len >= (size_t)s_fb.line * ph * 2 ? 2 : 1;
    s_fb.mem_len = (size_t)s_fb.line * ph * (size_t)s_fb.pages;
    s_fb.mem = mmap(NULL, s_fb.mem_len, PROT_READ | PROT_WRITE, MAP_SHARED, s_fb.fd, 0);
    if (s_fb.mem == MAP_FAILED) {
        ESP_LOGE(TAG, "%s: mmap: %s", dev, strerror(errno));
        return ESP_FAIL;
    }
    s_fb.front = s_fb.pages == 2 && s_fb.var.yoffset >= ph ? 1 : 0;
    memset(s_fb.mem, 0, s_fb.mem_len);
    s_fb.shadow = calloc((size_t)UI_W * UI_H, sizeof(lume_px_t));
    if (s_fb.shadow == NULL || !lut_build()) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "%s %ux%u %u bpp (R%u/%u G%u/%u B%u/%u), %d page(s), HMI %dx%d %d bpp turned %d deg", dev, pw,
             ph, s_fb.var.bits_per_pixel, s_fb.var.red.offset, s_fb.var.red.length, s_fb.var.green.offset,
             s_fb.var.green.length, s_fb.var.blue.offset, s_fb.var.blue.length, s_fb.pages, UI_W, UI_H,
             LV_COLOR_DEPTH, s_fb.rot);
    if (s_fb.pages == 1) {
        ESP_LOGW(TAG, "one frame buffer page: the picture may tear while it changes");
    }
    backlight_find();
    /* The handles only need to be non-NULL for hmi.c; nothing draws through them. */
    out->panel = (esp_lcd_panel_handle_t)&s_fb;
    out->io = (esp_lcd_panel_io_handle_t)&s_fb;
    return ESP_OK;
}

esp_err_t board_lcd_backlight_set(int percent)
{
    if (percent < 0) {
        percent = 0;
    }
    if (percent > 100) {
        percent = 100;
    }
    if (s_fb.fd >= 0) {
        /* 0 %: blank the panel too, as the boards switch the backlight off */
        ioctl(s_fb.fd, FBIOBLANK, percent ? FB_BLANK_UNBLANK : FB_BLANK_POWERDOWN);
    }
    if (s_fb.backlight[0] == 0) {
        return ESP_OK;
    }
    char p[200], v[16];
    snprintf(p, sizeof(p), "%s/brightness", s_fb.backlight);
    snprintf(v, sizeof(v), "%d", (percent * s_fb.bl_max + 50) / 100);
    return lume_write_text(p, v) ? ESP_OK : ESP_FAIL;
}

/* ---- present ---- */

lume_px_t *lume_present_shadow(void)
{
    return s_fb.shadow;
}

static void add_area(rect_t *list, int *n, rect_t r)
{
    if (*n < MAX_AREAS) {
        list[(*n)++] = r;
    } else { /* too many: one rectangle around everything */
        list[0] = (rect_t){0, 0, UI_W - 1, UI_H - 1};
        *n = 1;
    }
}

void lume_present_strip(const lv_area_t *a, const uint8_t *px)
{
    rect_t r = {a->x1 < 0 ? 0 : a->x1, a->y1 < 0 ? 0 : a->y1, a->x2 >= UI_W ? UI_W - 1 : a->x2,
                a->y2 >= UI_H ? UI_H - 1 : a->y2};
    if (s_fb.shadow == NULL || r.x1 > r.x2 || r.y1 > r.y2) {
        return;
    }
    const int32_t w = lv_area_get_width(a);
    const size_t n = (size_t)(r.x2 - r.x1 + 1) * sizeof(lume_px_t);
    for (int32_t y = r.y1; y <= r.y2; y++) {
        const uint8_t *src = px + ((size_t)(y - a->y1) * w + (r.x1 - a->x1)) * sizeof(lume_px_t);
        memcpy(s_fb.shadow + (size_t)y * UI_W + r.x1, src, n);
    }
    add_area(s_fb.cur, &s_fb.n_cur, r);
}

/* Picture rectangle -> panel rectangle for the turn. */
static rect_t to_panel(rect_t r)
{
    switch (s_fb.rot) {
    case 90: return (rect_t){UI_H - 1 - r.y2, r.x1, UI_H - 1 - r.y1, r.x2};
    case 180: return (rect_t){UI_W - 1 - r.x2, UI_H - 1 - r.y2, UI_W - 1 - r.x1, UI_H - 1 - r.y1};
    case 270: return (rect_t){r.y1, UI_W - 1 - r.x2, r.y2, UI_W - 1 - r.x1};
    default: return r;
    }
}

/* Draw picture rectangle r into frame buffer page `page`, walking the panel's rows so the writes
 * to the (uncached) frame buffer are sequential. */
static void draw(rect_t r, int page)
{
    const rect_t p = to_panel(r);
    const int32_t pw = (int32_t)s_fb.var.xres, ph = (int32_t)s_fb.var.yres;
    uint8_t *base = s_fb.mem + (size_t)page * s_fb.line * (size_t)ph;
    for (int32_t py = p.y1; py <= p.y2 && py < ph; py++) {
        uint8_t *row = base + (size_t)py * s_fb.line;
        for (int32_t px = p.x1; px <= p.x2 && px < pw; px++) {
            int32_t x, y; /* picture pixel shown at panel (px, py) */
            switch (s_fb.rot) {
            case 90: x = py; y = UI_H - 1 - px; break;
            case 180: x = UI_W - 1 - px; y = UI_H - 1 - py; break;
            case 270: x = UI_W - 1 - py; y = px; break;
            default: x = px; y = py; break;
            }
            const lume_px_t c = s_fb.shadow[(size_t)y * UI_W + x];
            if (s_fb.bpp == 4) {
                ((uint32_t *)row)[px] = fb_pixel(c);
            } else {
                ((uint16_t *)row)[px] = fb_pixel16(c);
            }
        }
    }
}

void lume_present_frame(void)
{
    if (s_fb.mem == NULL || s_fb.n_cur == 0) {
        return;
    }
    if (s_fb.pages == 1) {
        for (int i = 0; i < s_fb.n_cur; i++) {
            draw(s_fb.cur[i], 0);
        }
        s_fb.n_cur = 0;
        return;
    }
    const int back = s_fb.front ^ 1;
    /* The hidden page last got the frame before the previous one: it lacks the previous frame's
     * areas as well as this one's. */
    for (int i = 0; i < s_fb.n_prev; i++) {
        draw(s_fb.prev[i], back);
    }
    for (int i = 0; i < s_fb.n_cur; i++) {
        draw(s_fb.cur[i], back);
    }
    struct fb_var_screeninfo v = s_fb.var;
    v.yoffset = (uint32_t)back * s_fb.var.yres;
    if (ioctl(s_fb.fd, FBIOPAN_DISPLAY, &v) == 0) {
        s_fb.front = back;
        uint32_t zero = 0;
        (void)ioctl(s_fb.fd, FBIO_WAITFORVSYNC, &zero); /* not every driver has it */
    } else {
        ESP_LOGW(TAG, "FBIOPAN_DISPLAY failed (%s): drawing in place from now on", strerror(errno));
        s_fb.pages = 1;
        for (int i = 0; i < s_fb.n_cur; i++) {
            draw(s_fb.cur[i], s_fb.front);
        }
    }
    memcpy(s_fb.prev, s_fb.cur, sizeof(rect_t) * (size_t)s_fb.n_cur);
    s_fb.n_prev = s_fb.n_cur;
    s_fb.n_cur = 0;
}

/* ---- touch (evdev) ---- */

static struct {
    int fd;
    struct input_absinfo ax, ay; /* ranges of the axes used */
    int code_x, code_y;          /* ABS_MT_POSITION_* or ABS_* */
    int raw_x, raw_y;
    bool down;
    int slot;
} s_touch = {.fd = -1};

static bool has_bit(const unsigned long *bits, int n)
{
    return (bits[n / (8 * sizeof(long))] >> (n % (8 * sizeof(long)))) & 1;
}

static bool stristr(const char *hay, const char *needle)
{
    for (; *hay; hay++) {
        size_t i = 0;
        while (needle[i] && hay[i] && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (needle[i] == 0) {
            return true;
        }
    }
    return false;
}

static bool touch_open(const char *path, bool need_name)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    char name[96] = "";
    unsigned long abs_bits[(ABS_MAX + 1) / (8 * sizeof(long)) + 1] = {0};
    ioctl(fd, EVIOCGNAME(sizeof(name)), name);
    ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs_bits)), abs_bits);
    const bool mt = has_bit(abs_bits, ABS_MT_POSITION_X) && has_bit(abs_bits, ABS_MT_POSITION_Y);
    const bool st = has_bit(abs_bits, ABS_X) && has_bit(abs_bits, ABS_Y);
    if ((!mt && !st) || (need_name && !stristr(name, LUME_TOUCH_NAME))) {
        close(fd);
        return false;
    }
    s_touch.code_x = mt ? ABS_MT_POSITION_X : ABS_X;
    s_touch.code_y = mt ? ABS_MT_POSITION_Y : ABS_Y;
    ioctl(fd, EVIOCGABS(s_touch.code_x), &s_touch.ax);
    ioctl(fd, EVIOCGABS(s_touch.code_y), &s_touch.ay);
    s_touch.fd = fd;
    ESP_LOGI(TAG, "touch %s \"%s\": x %d..%d, y %d..%d", path, name, s_touch.ax.minimum, s_touch.ax.maximum,
             s_touch.ay.minimum, s_touch.ay.maximum);
    return true;
}

esp_err_t board_touch_init(esp_lcd_touch_handle_t *out)
{
    const char *dev = lume_env("EHMI_TOUCH_DEV", NULL);
    bool ok = dev && touch_open(dev, false);
    for (int pass = 0; !ok && pass < 2; pass++) { /* by name first, then any touch-like device */
        for (int i = 0; !ok && i < 16; i++) {
            char p[32];
            snprintf(p, sizeof(p), "/dev/input/event%d", i);
            ok = touch_open(p, pass == 0);
        }
    }
    if (!ok) {
        return ESP_ERR_NOT_FOUND;
    }
    *out = (esp_lcd_touch_handle_t)&s_touch;
    return ESP_OK;
}

/* Raw axis value -> panel pixel. */
static int32_t scale(int v, const struct input_absinfo *a, int32_t pixels)
{
    const int span = a->maximum - a->minimum;
    if (span <= 0) {
        return v;
    }
    return (int32_t)(((int64_t)(v - a->minimum) * (pixels - 1) + span / 2) / span);
}

bool lume_touch_read(int32_t *x, int32_t *y, bool *pressed)
{
    if (s_touch.fd < 0) {
        return false;
    }
    struct input_event ev;
    while (read(s_touch.fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
        if (ev.type == EV_ABS) {
            if (ev.code == ABS_MT_SLOT) {
                s_touch.slot = ev.value;
            } else if (s_touch.slot == 0 && ev.code == ABS_MT_TRACKING_ID) {
                s_touch.down = ev.value >= 0;
            } else if ((ev.code == s_touch.code_x) && (s_touch.slot == 0 || ev.code == ABS_X)) {
                s_touch.raw_x = ev.value;
            } else if ((ev.code == s_touch.code_y) && (s_touch.slot == 0 || ev.code == ABS_Y)) {
                s_touch.raw_y = ev.value;
            }
        } else if (ev.type == EV_KEY && ev.code == BTN_TOUCH) {
            s_touch.down = ev.value != 0;
        }
    }
    const int32_t px = scale(s_touch.raw_x, &s_touch.ax, (int32_t)s_fb.var.xres);
    const int32_t py = scale(s_touch.raw_y, &s_touch.ay, (int32_t)s_fb.var.yres);
    int32_t ux, uy;
    switch (s_fb.rot) {
    case 90: ux = py; uy = UI_H - 1 - px; break;
    case 180: ux = UI_W - 1 - px; uy = UI_H - 1 - py; break;
    case 270: ux = UI_W - 1 - py; uy = px; break;
    default: ux = px; uy = py; break;
    }
    *x = ux < 0 ? 0 : ux >= UI_W ? UI_W - 1 : ux;
    *y = uy < 0 ? 0 : uy >= UI_H ? UI_H - 1 : uy;
    *pressed = s_touch.down;
    return true;
}
