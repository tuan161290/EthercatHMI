/*
 * HMI simulator: builds the firmware's HMI (components/hmi) on top of LVGL in a memory frame
 * buffer, opens pages by name as the console command 'page' does, and writes each screen as raw
 * RGB565, or XRGB8888 in a 32-bit build such as the Lume's (sim_build.py turns them into PNG
 * files). Machine data comes from sim_fake.c.
 *
 *   hmi_sim.exe <out dir> [page ...]
 */

#include <stdio.h>
#include <string.h>
#include <time.h>
#include "hmi_internal.h"

#define W BOARD_UI_H_RES /* the HMI as laid out (a rotated panel is drawn unrotated here) */
#define H BOARD_UI_V_RES

/* LVGL's colour format of the build: RGB565 (ESP boards) or XRGB8888 (Luckfox Lume). */
#if LV_COLOR_DEPTH == 32
static uint32_t s_fb[W * H];
#else
static uint16_t s_fb[W * H];
#endif

void sim_fake_init(void); /* sim_machine.c */
void sim_rotary_register(void); /* sim_rotary.c: only with FW_APP=rotary */

/* "idle:<page>": how much LVGL redraws while nothing changes (a CPU measure of the page) */
static struct {
    bool on;
    int frames, n_areas;
    int64_t px;
    lv_area_t area[24];
    int count[24];
} s_idle;
int sim_status_calls; /* sim_rotary.c: machine status built for the HMI */

static void invalidate_cb(lv_event_t *e)
{
    const lv_area_t *a = lv_event_get_param(e);
    if (!s_idle.on || a == NULL) {
        return;
    }
    s_idle.px += (int64_t)lv_area_get_width(a) * lv_area_get_height(a);
    for (int i = 0; i < s_idle.n_areas; i++) {
        if (lv_area_is_equal(&s_idle.area[i], a)) {
            s_idle.count[i]++;
            return;
        }
    }
    if (s_idle.n_areas < 24) {
        s_idle.area[s_idle.n_areas] = *a;
        s_idle.count[s_idle.n_areas++] = 1;
    }
}

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    (void)a;
    (void)px;
    if (s_idle.on && lv_display_flush_is_last(d)) {
        s_idle.frames++;
    }
    lv_display_flush_ready(d);
}

/* Let LVGL run `ms` of simulated time: timers, async calls, animations. */
static void pump(int ms)
{
    for (int t = 0; t < ms; t += 10) {
        lv_tick_inc(10);
        lv_timer_handler();
    }
}

static void shot(const char *dir, const char *name)
{
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(NULL);
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.raw", dir, name);
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        fprintf(stderr, "cannot write %s\n", path);
        return;
    }
    fwrite(s_fb, sizeof(s_fb[0]), W * H, f);
    fclose(f);
}

/* Click the first object whose label reads `text`: its parent gets LV_EVENT_CLICKED. */
static bool click_text(lv_obj_t *obj, const char *text)
{
    if (lv_obj_check_type(obj, &lv_label_class) && strcmp(lv_label_get_text(obj), text) == 0) {
        lv_obj_send_event(lv_obj_get_parent(obj), LV_EVENT_CLICKED, NULL);
        return true;
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) {
        if (click_text(lv_obj_get_child(obj, i), text)) {
            return true;
        }
    }
    return false;
}

/* Open the first drop-down list of the screen. */
static bool open_dropdown(lv_obj_t *obj)
{
    if (lv_obj_check_type(obj, &lv_dropdown_class)) {
        lv_dropdown_open(obj);
        return true;
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) {
        if (open_dropdown(lv_obj_get_child(obj, i))) {
            return true;
        }
    }
    return false;
}

/* Scenes: a page with something done on it. Both are on Manual > Interpolation (CONFIG_ECAT_PATH). */
static bool scene(const char *name)
{
    if (strcmp(name, "splash") == 0 || strcmp(name, "splash_start") == 0) { /* start-up screen, late or early */
        hmi_splash_create();
        hmi_splash_run();
        pump(strcmp(name, "splash") == 0 ? CONFIG_HMI_SPLASH_MS - 300 : 1500);
        return true;
    }
    if (strcmp(name, "splash_end") == 0) { /* must be the Main page again */
        hmi_splash_create();
        hmi_splash_run();
        pump(CONFIG_HMI_SPLASH_MS + 500);
        return true;
    }
#if CONFIG_ECAT_PATH
    lv_obj_t *scr = lv_screen_active();
    if (strcmp(name, "interp_run") == 0) {
        /* A full circle counter-clockwise around (10, 5), traced while it runs */
        hmi_open_page("interp");
        pump(300);
        click_text(scr, "Arc CCW");
        pump(100);
        click_text(scr, "Start");
        pump(15000);
        return true;
    }
    if (strcmp(name, "dropdown") == 0) {
        hmi_open_page("interp");
        pump(300);
        open_dropdown(scr);
        pump(300);
        return true;
    }
#else
    (void)name;
#endif
    return false;
}

/* A machine in Auto has Main and Alarms only: every other page is drawn in Manual. */
static void set_mode(bool to_auto)
{
    if (hmi_machine()) {
        (void)hmi_machine_command(to_auto ? HMI_MC_CMD_AUTO : HMI_MC_CMD_MANUAL, NULL, 0);
        pump(700); /* the shell takes the mode over with its timer */
    }
}

static void text_cb(const char *text, void *user)
{
    (void)text;
    (void)user;
}

static void keypad_cb(double value, void *user)
{
    (void)value;
    (void)user;
}

/* Dialogs on the top layer, drawn over the page that is open. */
static bool open_dialog(const char *name)
{
    if (strcmp(name, "keyboard") == 0) {
        hmi_text_input("Connect to OpenWrt", "Password of the network (8 to 63 characters)", "factory2026", true, 8,
                       63, text_cb, NULL);
    } else if (strcmp(name, "keypad") == 0) {
        hmi_keypad("Max speed", "rpm", 3000, 1, 6000, 0, keypad_cb, NULL);
    } else if (strcmp(name, "choice") == 0) {
        hmi_choice("Axis", "AX1\nAX2\nAX3\nAX4\nAX5\nAX6\nAX7\nAX8\nAX9", 2, NULL, NULL);
    } else if (strcmp(name, "datetime") == 0) {
        const time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        hmi_datetime("Set date and time", &tm, NULL, NULL);
    } else if (strcmp(name, "confirm") == 0) {
        hmi_confirm("Delete P01?", "The point HOME of group 1 is removed. Save the points to keep the change.",
                    "Delete", true, NULL, NULL);
    } else if (strcmp(name, "master") == 0 && hmi_machine() && hmi_machine()->master_text) {
        hmi_confirm("Measure the master?", hmi_machine()->master_text, "Measure master", false, NULL, NULL);
    } else if (strcmp(name, "org") == 0 && hmi_machine() && hmi_machine()->org_text) {
        hmi_confirm("Return to origin?", hmi_machine()->org_text, "ORG", false, NULL, NULL);
    } else {
        return false;
    }
    return true;
}

int main(int argc, char **argv)
{
    static const char *const all[] = {"main",     "jog",      "teach",
#if CONFIG_ECAT_PATH
                                      "interp",
#endif
                                      "io",       "alarms",   "settings", "time",   "servo",   "ethercat",
                                      "system",   "network",  "info",     "keyboard",
#if CONFIG_ECAT_PATH
                                      "interp_run", "dropdown",
#endif
    };
    if (argc < 2) {
        fprintf(stderr, "use: hmi_sim <out dir> [page ...]\n");
        return 2;
    }
    const char *dir = argv[1];

    sim_fake_init();
    lv_init();
    lv_display_t *d = lv_display_create(W, H);
    lv_display_set_color_format(d, LV_COLOR_FORMAT_DEFAULT);
    lv_display_set_buffers(d, s_fb, NULL, sizeof(s_fb), LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(d, flush_cb);
    lv_display_add_event_cb(d, invalidate_cb, LV_EVENT_INVALIDATE_AREA, NULL);

    const hmi_config_t cfg = {.panel = BOARD_LCD_PANEL_NEW, .brightness = 80};
    hmi_display_init(d, &cfg);
    hmi_theme_init();
    hmi_shell_create();
    sim_rotary_register();
    pump(500);

    const int n = argc > 2 ? argc - 2 : (int)(sizeof(all) / sizeof(all[0]));
    for (int i = 0; i < n; i++) {
        const char *name = argc > 2 ? argv[i + 2] : all[i];
        if (scene(name)) {
            shot(dir, name);
            continue;
        }
        if (open_dialog(name)) {
            pump(300);
            shot(dir, name);
            lv_obj_clean(lv_layer_top());
            pump(100);
            continue;
        }
        if (strcmp(name, "lock") == 0) { /* Settings > Time open, then Auto: must end on Main */
            set_mode(false);
            (void)hmi_open_page("time");
            pump(500);
            set_mode(true);
            if (hmi_open_page("time")) {
                fprintf(stderr, "FAIL: a page opened in Auto\n");
            }
            pump(500);
            shot(dir, name);
            continue;
        }
        if (strncmp(name, "idle:", 5) == 0) {
            const char *pg = name + 5;
            set_mode(strcmp(pg, "main") == 0);
            if (!hmi_open_page(pg)) {
                fprintf(stderr, "unknown page: %s\n", pg);
                continue;
            }
            pump(1500);
            memset(&s_idle, 0, sizeof(s_idle));
            const int calls0 = sim_status_calls;
            const clock_t c0 = clock();
            s_idle.on = true;
            pump(5000);
            s_idle.on = false;
            const double cpu_ms = (clock() - c0) * 1000.0 / CLOCKS_PER_SEC;
            printf("IDLE %-10s frames/s %5.1f  px/s %8lld  status/s %5.1f  pc-ms %6.0f\n", pg, s_idle.frames / 5.0,
                   (long long)(s_idle.px / 5), (sim_status_calls - calls0) / 5.0, cpu_ms);
            for (int k = 0; k < s_idle.n_areas; k++) {
                const lv_area_t *a = &s_idle.area[k];
                printf("      %3d x  (%d,%d)-(%d,%d)\n", s_idle.count[k], (int)a->x1, (int)a->y1, (int)a->x2, (int)a->y2);
            }
            continue;
        }
        set_mode(strcmp(name, "main") == 0 || strcmp(name, "alarms_auto") == 0);
        if (!hmi_open_page(strcmp(name, "main_manual") == 0   ? "main"
                           : strcmp(name, "alarms_auto") == 0 ? "alarms"
                                                              : name)) {
            fprintf(stderr, "unknown page: %s\n", name);
            continue;
        }
        pump(2000);
        shot(dir, name);
    }
    return 0;
}
