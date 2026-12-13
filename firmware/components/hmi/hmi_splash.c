/*
 * Start-up screen (user, 2026-12-04): company logo and name on the left, the system's start-up log
 * on the right, then the HMI after CONFIG_HMI_SPLASH_MS.
 *
 * It is a screen of its own, loaded over the shell that hmi_shell_create() has already built, so the
 * switch at the end only redraws. One line of the log appears every LINE_MS; every line shown keeps
 * following its source, so EtherCAT and the machine go from "starting" to their real state. Nothing
 * waits for this screen: the bus and the machine start behind it, and a cycle that starts (two-hand
 * buttons) ends it at once, so Stop is on the screen.
 */

#include <stdio.h>
#include <time.h>
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "hmi_internal.h"
#include "machine_alarm.h"
#include "machine_clock.h"
#include "machine_store.h"
#include "net.h"

#if CONFIG_HMI_SPLASH_MS > 0

#define COMPANY   "Hoyeon Vi\xE1\xBB\x87t Nam"
#define LOGO_W    320 /* images/hoyeon_logo.bin: raw RGB565 on white, made by tools/logo2bin.ps1 */
#define LOGO_H    284
#define C_LOGO    0x1F4E79 /* the blue of the logo's lettering */
#define C_BAR     0x0B70C2 /* the blue of the logo's first bar */
#define LEFT_W    400
#define MARGIN    28
#define ROW_H     46
#define NAME_W    118
#define TICK_MS   50
#define LINE_MS   350

extern const uint8_t hoyeon_logo_start[] asm("_binary_hoyeon_logo_bin_start");

typedef enum {
    ST_INFO, /* a fact, nothing to judge */
    ST_OK,
    ST_WAIT,
    ST_WARN,
} line_state_t;

typedef line_state_t (*line_fn)(char *t, size_t len);

static line_state_t l_firmware(char *t, size_t len)
{
    const esp_app_desc_t *app = esp_app_get_description();
    snprintf(t, len, "%s \xC2\xB7 %s %.5s", app->version, app->date, app->time);
    return ST_INFO;
}

static line_state_t l_chip(char *t, size_t len)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);
#if CONFIG_BOARD_LUCKFOX_LUME
    snprintf(t, len, "Allwinner T153 \xC2\xB7 %d x Cortex-A7 \xC2\xB7 %s", chip.cores, esp_get_idf_version());
#else
    snprintf(t, len, "ESP32-P4 v%d.%d \xC2\xB7 %d MHz", chip.revision / 100, chip.revision % 100,
             CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ);
#endif
    return ST_OK;
}

static line_state_t l_memory(char *t, size_t len)
{
#if CONFIG_BOARD_LUCKFOX_LUME
    snprintf(t, len, "%u MB of %u MB RAM free", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_8BIT) >> 20),
             (unsigned)(heap_caps_get_total_size(MALLOC_CAP_8BIT) >> 20));
#else
    snprintf(t, len, "%u KB RAM \xC2\xB7 %u MB PSRAM free",
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) >> 20));
#endif
    return ST_OK;
}

static line_state_t l_store(char *t, size_t len)
{
    machine_store_info_t st;
    machine_store_info(&st);
    if (!st.ok) {
        snprintf(t, len, "Not available");
        return ST_WARN;
    }
    snprintf(t, len, "%u stored values", st.keys);
    return ST_OK;
}

static line_state_t l_clock(char *t, size_t len)
{
    if (!machine_clock_valid()) {
        snprintf(t, len, "Not set");
        return ST_WARN;
    }
    const time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(t, len, "%Y-%m-%d %H:%M:%S", &tm);
    return ST_OK;
}

static line_state_t l_net(char *t, size_t len)
{
    net_status_t n;
    net_status(&n);
    if (n.state == NET_WIFI_CONNECTED) {
        snprintf(t, len, "%u.%u.%u.%u", n.ip[0], n.ip[1], n.ip[2], n.ip[3]);
        return ST_OK;
    }
    snprintf(t, len, "%s", net_state_text(n.state));
    return ST_INFO;
}

static line_state_t l_bus(char *t, size_t len)
{
    hmi_bus_status_t b = {.state = HMI_BUS_STARTING};
    (void)hmi_bus_status_read(&b);
    switch (b.state) {
    case HMI_BUS_OP:
        snprintf(t, len, "Operational \xC2\xB7 %u device%s", b.slaves, b.slaves == 1 ? "" : "s");
        return ST_OK;
    case HMI_BUS_OP_FAULT: snprintf(t, len, "Operational with errors"); return ST_WARN;
    case HMI_BUS_NO_LINK: snprintf(t, len, "No link"); return ST_WARN;
    case HMI_BUS_HELD: snprintf(t, len, "Held in PRE-OP: check the devices"); return ST_WARN;
    default: snprintf(t, len, "Scanning\xE2\x80\xA6"); return ST_WAIT;
    }
}

static line_state_t l_machine(char *t, size_t len)
{
    hmi_mc_status_t st;
    if (!hmi_machine_status(&st)) {
        snprintf(t, len, "Starting\xE2\x80\xA6");
        return ST_WAIT;
    }
    switch (st.state) {
    case HMI_MC_ALARM: snprintf(t, len, "%s", st.note[0] ? st.note : "Alarm"); return ST_WARN;
    case HMI_MC_NOT_READY:
        snprintf(t, len, "%s", st.note[0] ? st.note : st.step[0] ? st.step : "Not ready");
        return ST_WARN;
    default: snprintf(t, len, "Ready"); return ST_OK;
    }
}

static line_state_t l_alarms(char *t, size_t len)
{
    int total = 0;
    machine_alarm_counts(&total, NULL, NULL);
    if (total == 0) {
        snprintf(t, len, "None");
        return ST_OK;
    }
    snprintf(t, len, "%d active", total);
    return ST_WARN;
}

static const struct {
    const char *name;
    line_fn fn;
} s_lines[] = {
    {"Firmware", l_firmware}, {"Processor", l_chip}, {"Memory", l_memory},
    {"Settings", l_store},    {"Clock", l_clock},    {"Network", l_net},
    {"EtherCAT", l_bus},      {"Machine", l_machine}, {"Alarms", l_alarms},
};
#define N_LINES ((int)(sizeof(s_lines) / sizeof(s_lines[0])))

static struct {
    lv_obj_t *home, *screen; /* the shell's screen, this one */
    lv_obj_t *row[N_LINES], *text[N_LINES], *tag[N_LINES], *bar;
    int8_t shown[N_LINES]; /* line_state_t shown, -1 = none */
    uint32_t t0;
} s_sp;

static void show_line(int i)
{
    static const char *const tags[] = {"", "OK", "Wait", "Check"};
    static const uint32_t colors[] = {HMI_TEXT_2, HMI_SUCCESS, HMI_TEXT_2, HMI_CAUTION};
    char t[128];
    const line_state_t st = s_lines[i].fn(t, sizeof(t));
    hmi_set_text(s_sp.text[i], t);
    if (s_sp.shown[i] != (int8_t)st) {
        s_sp.shown[i] = (int8_t)st;
        hmi_set_text(s_sp.tag[i], tags[st]);
        lv_obj_set_style_text_color(s_sp.tag[i], HMI_C(colors[st]), 0);
    }
}

static void tick_cb(lv_timer_t *timer)
{
    const uint32_t ms = lv_tick_elaps(s_sp.t0);
    hmi_mc_status_t st;
    const bool running = hmi_machine_status(&st) && (st.state == HMI_MC_RUNNING || st.state == HMI_MC_STOPPING);
    if (ms >= CONFIG_HMI_SPLASH_MS || running) {
        lv_timer_delete(timer);
        lv_screen_load(s_sp.home);
        lv_obj_delete(s_sp.screen);
        s_sp.screen = NULL;
        return;
    }
    lv_obj_set_width(s_sp.bar, (int32_t)(BOARD_UI_H_RES * ms / CONFIG_HMI_SPLASH_MS));
    for (int i = 0; i < N_LINES && ms >= (uint32_t)i * LINE_MS; i++) {
        if (s_lines[i].fn == l_machine && hmi_machine() == NULL) {
            continue; /* not registered yet, or an app without a machine */
        }
        lv_obj_set_hidden(s_sp.row[i], false);
        show_line(i);
    }
}

void hmi_splash_create(void)
{
    static const lv_image_dsc_t logo = {
        .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = LOGO_W, .h = LOGO_H,
                   .stride = LOGO_W * 2},
        .data_size = LOGO_W * LOGO_H * 2,
        .data = hoyeon_logo_start,
    };
    s_sp.home = lv_screen_active();
    lv_obj_t *scr = lv_obj_create(NULL);
    s_sp.screen = scr;
    lv_obj_remove_style_all(scr);
    lv_obj_set_scrollable(scr, false);
    lv_obj_set_style_bg_color(scr, HMI_C(HMI_WHITE), 0); /* the logo's background */
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    lv_obj_t *left = hmi_box(scr, LV_FLEX_FLOW_COLUMN, 6);
    lv_obj_set_pos(left, MARGIN, 0);
    lv_obj_set_size(left, LEFT_W, BOARD_UI_V_RES);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *img = lv_image_create(left);
    lv_image_set_src(img, &logo);
    lv_obj_t *name = hmi_label(left, COMPANY, HMI_FS_BIG, HMI_SEMIBOLD, C_LOGO);
    lv_obj_set_style_pad_top(name, 18, 0);
    hmi_label(left, CONFIG_HMI_MACHINE_NAME, HMI_FS_LARGE, HMI_REGULAR, HMI_TEXT_2);

    lv_obj_t *log = hmi_box(scr, LV_FLEX_FLOW_COLUMN, 0);
    lv_obj_set_pos(log, MARGIN + LEFT_W + MARGIN, MARGIN);
    lv_obj_set_size(log, BOARD_UI_H_RES - LEFT_W - 3 * MARGIN, BOARD_UI_V_RES - 2 * MARGIN);
    lv_obj_set_style_bg_color(log, HMI_C(0xF5F7FA), 0);
    lv_obj_set_style_bg_opa(log, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(log, 8, 0);
    lv_obj_set_style_pad_hor(log, 22, 0);
    lv_obj_set_style_pad_ver(log, 18, 0);
    lv_obj_t *title = hmi_label(log, "System start-up", HMI_FS_HEAD, HMI_SEMIBOLD, HMI_TEXT);
    lv_obj_set_style_pad_bottom(title, 14, 0);
    for (int i = 0; i < N_LINES; i++) {
        lv_obj_t *r = hmi_box(log, LV_FLEX_FLOW_ROW, 10);
        lv_obj_set_size(r, LV_PCT(100), ROW_H);
        lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        hmi_divider_top(r);
        lv_obj_set_width(hmi_label(r, s_lines[i].name, HMI_FS_BODY, HMI_SEMIBOLD, HMI_TEXT), NAME_W);
        lv_obj_t *v = hmi_label(r, "", HMI_FS_BODY, HMI_REGULAR, HMI_TEXT);
        lv_label_set_long_mode(v, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_height(v, lv_font_get_line_height(hmi_font(HMI_FS_BODY, HMI_REGULAR)));
        lv_obj_set_flex_grow(v, 1);
        s_sp.row[i] = r;
        s_sp.text[i] = v;
        s_sp.tag[i] = hmi_label(r, "", HMI_FS_BODY, HMI_SEMIBOLD, HMI_TEXT_2);
        s_sp.shown[i] = -1;
        lv_obj_set_hidden(r, true);
    }

    s_sp.bar = hmi_box(scr, -1, 0);
    lv_obj_set_pos(s_sp.bar, 0, BOARD_UI_V_RES - 6);
    lv_obj_set_size(s_sp.bar, 0, 6);
    lv_obj_set_style_bg_color(s_sp.bar, HMI_C(C_BAR), 0);
    lv_obj_set_style_bg_opa(s_sp.bar, LV_OPA_COVER, 0);

    lv_screen_load(scr);
}

void hmi_splash_run(void)
{
    s_sp.t0 = lv_tick_get();
    lv_timer_create(tick_cb, TICK_MS, NULL);
}

#else

void hmi_splash_create(void)
{
}

void hmi_splash_run(void)
{
}

#endif
