/*
 * Shell of every page, as in the mockup (docs/HMI_THEME.md section 1):
 *   title bar 1024x56: app tile, machine name, status chips (mode, state, EtherCAT, CPU), time over
 *   date, user; navigation rail 96 px: Main, Manual, IO monitor, Alarms, and Settings at the
 *   bottom; page area 928x544, all on one solid grey background. Sizes for touch (2026-10-11).
 *
 * With a registered machine (hmi_machine.h; user, 2026-12-04) the title bar shows on every page the
 * Auto / Manual switch and the machine's live reading instead of the machine name and the mode and
 * state chips. In Auto only Main and Alarms are available: the rail hides every other page and
 * hmi_shell_show() refuses them.
 */

#include <stdio.h>
#include <string.h>
#include <time.h>
#include "esp_lvgl_port.h"
#include "hmi_internal.h"
#include "machine_alarm.h"
#include "machine_clock.h"

#define CHIP_H        44    /* height of the title bar items: mode switch, live reading, status items */
#define NAV_ITEM_W    84
#define NAV_ITEM_H    76
#define NAV_LABEL_PX  HMI_FS_SMALL
#define MODE_SEG_W    88
#define LIVE_W        220   /* fixed, so the bar does not move with the number */
#define LIVE_MS       50
/* CPU chip dot: amber from this load of the busier core, red from the next (%) */
#define CPU_CAUTION_PCT  70
#define CPU_CRITICAL_PCT 90

typedef enum {
    CHIP_NEUTRAL,
    CHIP_SUCCESS,
    CHIP_CAUTION,
    CHIP_CRITICAL,
} chip_kind_t;

/* A status item of the title bar: dot or icon, then text; no pill (user, 2026-12-13). Load items
 * add one slot per value, each three digits wide, so a value going from 9 to 100 moves nothing. */
typedef struct {
    lv_obj_t *obj;
    lv_obj_t *icon;   /* icon or dot */
    lv_obj_t *label;
    lv_obj_t *val[HMI_CPU_MAX];
} chip_t;

typedef struct {
    lv_obj_t *obj;
    lv_obj_t *icon;
    lv_obj_t *label;
} nav_item_t;

static const struct {
    const char *name;
    hmi_icon_t icon;
} s_pages[HMI_PAGE_COUNT] = {
    [HMI_PAGE_MAIN] = {"Main", HMI_ICON_HOME},
    [HMI_PAGE_MANUAL] = {"Manual", HMI_ICON_MOVE},
    [HMI_PAGE_IO] = {"IO monitor", HMI_ICON_CHIP},
    [HMI_PAGE_ALARMS] = {"Alarms", HMI_ICON_BELL},
    [HMI_PAGE_SETTINGS] = {"Settings", HMI_ICON_GEAR},
};

static nav_item_t s_nav[HMI_PAGE_COUNT];
static lv_obj_t *s_badge, *s_badge_label; /* alarm count on the Alarms item */
static lv_obj_t *s_page_area;
static hmi_page_t s_page = HMI_PAGE_COUNT;
static chip_t s_mode_chip, s_state_chip, s_bus_chip, s_cpu_chip, s_rt_chip, s_cop_chip;
static lv_obj_t *s_time, *s_date;
static bool s_auto, s_running;
static lv_obj_t *s_name, *s_user_name;             /* hidden with a machine: no room */
static lv_obj_t *s_mode_track, *s_seg[2];          /* Auto, Manual */
static lv_obj_t *s_live, *s_live_name, *s_live_value, *s_live_unit;

/* ---- Chips ---- */

static void chip_style(chip_t *c, chip_kind_t kind)
{
    static const uint32_t fg[] = {
        [CHIP_NEUTRAL] = HMI_TEXT,
        [CHIP_SUCCESS] = HMI_SUCCESS,
        [CHIP_CAUTION] = HMI_CAUTION,
        [CHIP_CRITICAL] = HMI_CRITICAL,
    };
    hmi_set_text_color(c->label, fg[kind]);
}

static void dot_color(lv_obj_t *dot, uint32_t color)
{
    hmi_set_bg_color(dot, color);
}

static void chip_create(chip_t *c, lv_obj_t *parent, bool with_icon)
{
    c->obj = hmi_box(parent, LV_FLEX_FLOW_ROW, 8);
    lv_obj_set_height(c->obj, CHIP_H);
    lv_obj_set_flex_align(c->obj, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    if (with_icon) {
        c->icon = hmi_icon(c->obj, HMI_ICON_SYNC, 18, HMI_TEXT);
    } else {
        c->icon = hmi_box(c->obj, -1, 0);
        lv_obj_set_size(c->icon, 10, 10);
        lv_obj_set_style_radius(c->icon, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(c->icon, LV_OPA_COVER, 0);
    }
    c->label = hmi_label(c->obj, "", HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT);
    chip_style(c, CHIP_NEUTRAL);
}

/* Load item: dot, name, then `n` values "12   5   9 %", each value right aligned in a slot as wide
 * as "100" (Open Sans figures are tabular, so any three digits fit): the values stand in columns. */
static void load_chip_create(chip_t *c, lv_obj_t *parent, const char *name, int n)
{
    chip_create(c, parent, false);
    lv_label_set_text(c->label, name);
    lv_obj_t *nums = hmi_box(c->obj, LV_FLEX_FLOW_ROW, 6);
    lv_obj_set_flex_align(nums, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_point_t sz;
    lv_text_get_size(&sz, "100", hmi_font(HMI_FS_SMALL, HMI_REGULAR), 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    for (int i = 0; i < n && i < HMI_CPU_MAX; i++) {
        c->val[i] = hmi_label(nums, "", HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT);
        lv_obj_set_width(c->val[i], sz.x);
        lv_obj_set_style_text_align(c->val[i], LV_TEXT_ALIGN_RIGHT, 0);
    }
    hmi_label(nums, "%", HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT);
}

/* Shows the first `n` values of a load item; the other slots are hidden. */
static void load_chip_set(chip_t *c, const unsigned *pct, int n)
{
    char v[8];
    for (int i = 0; i < HMI_CPU_MAX && c->val[i]; i++) {
        const bool on = i < n;
        hmi_show(c->val[i], on);
        if (on) {
            if (pct) {
                snprintf(v, sizeof(v), "%u", pct[i] > 100 ? 100 : pct[i]);
            } else {
                snprintf(v, sizeof(v), "\xE2\x80\x94");
            }
            hmi_set_text(c->val[i], v);
        }
    }
}

static void segment_style(lv_obj_t *seg, bool selected, uint32_t fill)
{
    lv_obj_t *label = lv_obj_get_child(seg, 0);
    lv_obj_set_style_bg_color(seg, HMI_C(fill), 0);
    lv_obj_set_style_bg_opa(seg, selected ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_style_text_font(label, hmi_font(HMI_FS_BODY, selected ? HMI_SEMIBOLD : HMI_REGULAR), 0);
    lv_obj_set_style_text_color(label, HMI_C(selected ? HMI_WHITE : HMI_TEXT_2), 0);
}

/* A machine in Auto: the operator has Main and Alarms only. */
static bool page_locked(hmi_page_t page)
{
    return hmi_machine() != NULL && s_auto && page != HMI_PAGE_MAIN && page != HMI_PAGE_ALARMS;
}

static void update_lock(void)
{
    for (int i = 0; i < HMI_PAGE_COUNT; i++) {
        if (s_nav[i].obj) {
            hmi_show(s_nav[i].obj, !page_locked((hmi_page_t)i));
        }
    }
    /* A dialog (top layer) may belong to the open page: leave the page once it is closed. */
    if (s_page_area && page_locked(s_page) && lv_obj_get_child_count(lv_layer_top()) == 0) {
        hmi_shell_show(HMI_PAGE_MAIN);
    }
}

static void update_machine_chips(void)
{
    const bool mc = hmi_machine() != NULL;
    hmi_show(s_name, !mc);
    hmi_show(s_user_name, !mc);
    hmi_show(s_mode_chip.obj, !mc);
    hmi_show(s_state_chip.obj, !mc);
    hmi_show(s_mode_track, mc);
    segment_style(s_seg[0], s_auto, HMI_ACCENT);
    segment_style(s_seg[1], !s_auto, HMI_CAUTION);
    update_lock();

    lv_label_set_text(s_mode_chip.label, s_auto ? "Auto" : "Manual");
    chip_style(&s_mode_chip, s_auto ? CHIP_NEUTRAL : CHIP_CAUTION);
    hmi_icon_set_color(s_mode_chip.icon, s_auto ? HMI_TEXT : HMI_CAUTION);

    lv_label_set_text(s_state_chip.label, s_running ? "Running" : "Stopped");
    chip_style(&s_state_chip, s_running ? CHIP_SUCCESS : CHIP_NEUTRAL);
    dot_color(s_state_chip.icon, s_running ? HMI_SUCCESS : HMI_TEXT);
}

static void update_bus_chip(void)
{
    hmi_bus_status_t st = {.state = HMI_BUS_STARTING};
    (void)hmi_bus_status_read(&st);

    char text[40];
    uint32_t dot = HMI_RING;
    switch (st.state) {
    case HMI_BUS_NO_LINK:
        snprintf(text, sizeof(text), "EtherCAT no link");
        dot = HMI_CRITICAL;
        break;
    case HMI_BUS_HELD:
        snprintf(text, sizeof(text), "EtherCAT PRE-OP");
        dot = HMI_CRITICAL;
        break;
    case HMI_BUS_OP:
    case HMI_BUS_OP_FAULT:
        if (st.cycle_us % 100 == 0) {
            snprintf(text, sizeof(text), "EtherCAT OP \xC2\xB7 %u.%u ms", (unsigned)(st.cycle_us / 1000),
                     (unsigned)(st.cycle_us % 1000 / 100));
        } else {
            snprintf(text, sizeof(text), "EtherCAT OP \xC2\xB7 %u \xC2\xB5s", (unsigned)st.cycle_us);
        }
        dot = st.state == HMI_BUS_OP ? HMI_SUCCESS : HMI_CAUTION;
        break;
    case HMI_BUS_STARTING:
    default:
        snprintf(text, sizeof(text), "EtherCAT starting");
        break;
    }
    if (strcmp(lv_label_get_text(s_bus_chip.label), text) != 0) {
        lv_label_set_text(s_bus_chip.label, text);
    }
    dot_color(s_bus_chip.icon, dot);
}

static uint32_t load_dot(unsigned pct)
{
    return pct >= CPU_CRITICAL_PCT ? HMI_CRITICAL : pct >= CPU_CAUTION_PCT ? HMI_CAUTION : HMI_SUCCESS;
}

/* Load of every CPU over the last sample: core 0 (HMI, Wi-Fi, SOEM mailbox) and core 1 (EtherCAT
 * cycle) on the ESP32-P4. On the Luckfox Lume the CPU chip shows the CPUs of Linux and the HMI, and
 * the CPU kept for EtherCAT has a chip of its own ("EtherCAT CPU 3 · n %"); a third chip shows the
 * real-time coprocessor (E907) while it runs or after it crashed. */
static void update_cpu_chip(void)
{
    hmi_cpu_t cpu;
    char text[48];
    const bool ok = hmi_cpu_get(&cpu);
    const int rt = ok ? cpu.rt_cpu : -1;
    if (!ok) {
        load_chip_set(&s_cpu_chip, NULL, 1);
        dot_color(s_cpu_chip.icon, HMI_RING);
    } else {
        unsigned pct[HMI_CPU_MAX] = { 0 }, worst = 0;
        int n = 0;
        for (int i = 0; i < cpu.ncpu && i < HMI_CPU_MAX; i++) {
            if (i != rt) {
                pct[n++] = cpu.cpu[i];
                worst = cpu.cpu[i] > worst ? cpu.cpu[i] : worst;
            }
        }
        load_chip_set(&s_cpu_chip, pct, n);
        dot_color(s_cpu_chip.icon, load_dot(worst));
    }

    hmi_show(s_rt_chip.obj, rt >= 0 && rt < HMI_CPU_MAX);
    if (rt >= 0 && rt < HMI_CPU_MAX) {
        snprintf(text, sizeof(text), "EtherCAT CPU %d", rt);
        hmi_set_text(s_rt_chip.label, text);
        const unsigned v = cpu.cpu[rt];
        load_chip_set(&s_rt_chip, &v, 1);
        dot_color(s_rt_chip.icon, load_dot(v));
    }

    const hmi_cop_state_t cop = ok ? cpu.cop : HMI_COP_NONE;
    const bool show_cop = cop == HMI_COP_RUNNING || cop == HMI_COP_CRASHED;
    hmi_show(s_cop_chip.obj, show_cop);
    if (show_cop) {
        snprintf(text, sizeof(text), "%s %s", cpu.cop_name,
                 cop == HMI_COP_RUNNING ? "running" : cop == HMI_COP_CRASHED ? "crashed" : "off");
        hmi_set_text(s_cop_chip.label, text);
        dot_color(s_cop_chip.icon, cop == HMI_COP_RUNNING   ? HMI_SUCCESS
                                   : cop == HMI_COP_CRASHED ? HMI_CRITICAL
                                                            : HMI_RING);
    }
}

static void update_clock(void)
{
    char t[16], d[24];
    time_t now = time(NULL);
    if (!machine_clock_valid()) {
        snprintf(t, sizeof(t), "--:--");
        snprintf(d, sizeof(d), "Clock not set");
    } else {
        struct tm tm;
        localtime_r(&now, &tm);
        strftime(t, sizeof(t), "%H:%M:%S", &tm);
        strftime(d, sizeof(d), "%Y-%m-%d", &tm);
    }
    if (strcmp(lv_label_get_text(s_time), t) != 0) {
        lv_label_set_text(s_time, t);
    }
    if (strcmp(lv_label_get_text(s_date), d) != 0) {
        lv_label_set_text(s_date, d);
    }
}

/* Number of alarms in the current list; red with errors, amber with warnings only. */
static void update_badge(void)
{
    int total, errors;
    machine_alarm_counts(&total, &errors, NULL);
    if (total == 0) {
        hmi_show(s_badge, false);
        return;
    }
    char t[8];
    snprintf(t, sizeof(t), total > 99 ? "99+" : "%d", total);
    hmi_set_text(s_badge_label, t);
    hmi_set_bg_color(s_badge, errors ? HMI_CRITICAL : HMI_CAUTION);
    hmi_show(s_badge, true);
}

/* The machine's live reading (the gauge now), on every page. */
static void live_timer_cb(lv_timer_t *t)
{
    (void)t;
    hmi_mc_status_t st;
    const bool show = hmi_machine_status(&st) && st.live.name[0];
    hmi_show(s_live, show);
    if (show) {
        hmi_set_text(s_live_name, st.live.name);
        hmi_set_text(s_live_value, st.live.value[0] ? st.live.value : "\xE2\x80\x94");
        hmi_set_text(s_live_unit, st.live.unit);
        static int shown_tone = -1; /* setting a style redraws, also with the same colour */
        if (shown_tone != st.live.tone) {
            shown_tone = st.live.tone;
            lv_obj_set_style_text_color(s_live_value, HMI_C(hmi_tone_color(st.live.tone)), 0);
        }
    }
}

static void mode_cb(lv_event_t *e)
{
    const bool to_auto = (bool)(uintptr_t)lv_event_get_user_data(e);
    char why[96];
    if (!hmi_machine_command(to_auto ? HMI_MC_CMD_AUTO : HMI_MC_CMD_MANUAL, why, sizeof(why))) {
        hmi_confirm("Not possible now", why[0] ? why : "The machine refused the command.", "OK", false, NULL, NULL);
        return;
    }
    hmi_mc_status_t st;
    if (hmi_machine_status(&st)) { /* at once if the machine already reports it, else with the timer */
        hmi_shell_set_machine(st.auto_mode, st.state == HMI_MC_RUNNING || st.state == HMI_MC_STOPPING);
    }
}

static void shell_timer_cb(lv_timer_t *t)
{
    hmi_mc_status_t st;
    if (hmi_machine_status(&st)) {
        const bool running = st.state == HMI_MC_RUNNING || st.state == HMI_MC_STOPPING;
        if (st.auto_mode != s_auto || running != s_running) {
            hmi_shell_set_machine(st.auto_mode, running);
        }
        update_lock(); /* a dialog that held the page back may be closed now */
    }
    update_clock();
    update_bus_chip();
    update_badge();
}

/* Faster than the shell timer: the Lume samples the CPU load every 250 ms. The setters change only
 * what differs, so an unchanged sample draws nothing. */
static void cpu_timer_cb(lv_timer_t *t)
{
    (void)t;
    update_cpu_chip();
}

/* ---- Title bar ---- */

/* White pill with a hairline stroke: the Auto / Manual switch, the only control of the title bar */
static lv_obj_t *bar_pill(lv_obj_t *bar, int32_t w, int32_t gap)
{
    lv_obj_t *p = hmi_box(bar, LV_FLEX_FLOW_ROW, gap);
    lv_obj_set_size(p, w, CHIP_H);
    lv_obj_set_style_radius(p, CHIP_H / 2, 0);
    lv_obj_set_style_bg_color(p, HMI_C(HMI_WHITE), 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(p, 1, 0);
    lv_obj_set_style_border_color(p, lv_color_black(), 0);
    lv_obj_set_style_border_opa(p, HMI_STROKE_OPA, 0);
    lv_obj_set_flex_align(p, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    return p;
}

/* Auto | Manual, only with a machine: the mode in force is filled (green, or amber for Manual) */
static void mode_switch_create(lv_obj_t *bar)
{
    s_mode_track = bar_pill(bar, LV_SIZE_CONTENT, 0);
    lv_obj_set_style_pad_hor(s_mode_track, 3, 0);
    static const char *const names[2] = {"Auto", "Manual"};
    for (int i = 0; i < 2; i++) {
        lv_obj_t *s = hmi_box(s_mode_track, LV_FLEX_FLOW_ROW, 0);
        lv_obj_set_clickable(s, true);
        lv_obj_set_ext_click_area(s, 8); /* the whole height of the title bar */
        lv_obj_set_size(s, MODE_SEG_W, CHIP_H - 8);
        lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_flex_align(s, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_add_event_cb(s, mode_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)(i == 0));
        hmi_label(s, names[i], HMI_FS_BODY, HMI_REGULAR, HMI_TEXT_2);
        s_seg[i] = s;
    }
    hmi_show(s_mode_track, false);
}

/* The machine's live reading: name, then value and unit at the right end */
static void live_create(lv_obj_t *bar)
{
    s_live = hmi_box(bar, LV_FLEX_FLOW_ROW, 5); /* plain text like the status items, no pill */
    lv_obj_set_size(s_live, LIVE_W, CHIP_H);
    lv_obj_set_flex_align(s_live, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    s_live_name = hmi_label(s_live, "", HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT_2);
    hmi_spacer(s_live);
    s_live_value = hmi_label(s_live, "", HMI_FS_LARGE, HMI_SEMIBOLD, HMI_TEXT);
    s_live_unit = hmi_label(s_live, "", HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT_2);
    hmi_show(s_live, false);
}

static void title_bar_create(lv_obj_t *scr)
{
    lv_obj_t *bar = hmi_box(scr, LV_FLEX_FLOW_ROW, 12);
    lv_obj_set_size(bar, BOARD_UI_H_RES, HMI_TITLE_H);
    lv_obj_set_style_pad_left(bar, 30, 0);
    lv_obj_set_style_pad_right(bar, 12, 0);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *tile = hmi_box(bar, LV_FLEX_FLOW_ROW, 0);
    lv_obj_set_size(tile, 30, 30);
    lv_obj_set_style_radius(tile, 6, 0);
    lv_obj_set_style_bg_color(tile, HMI_C(HMI_ACCENT), 0);
    lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, 0);
    lv_obj_set_flex_align(tile, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    hmi_icon(tile, HMI_ICON_APP, 18, HMI_WHITE);
    s_name = hmi_label(bar, CONFIG_HMI_MACHINE_NAME, HMI_FS_BODY, HMI_SEMIBOLD, HMI_TEXT);
    mode_switch_create(bar);
    live_create(bar);

    lv_obj_t *chips = hmi_box(bar, LV_FLEX_FLOW_ROW, 24);
    lv_obj_set_flex_grow(chips, 1);
    lv_obj_set_flex_align(chips, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    chip_create(&s_mode_chip, chips, true);
    chip_create(&s_state_chip, chips, false);
    chip_create(&s_bus_chip, chips, false);
    load_chip_create(&s_cpu_chip, chips, "CPU", HMI_CPU_MAX);
    load_chip_create(&s_rt_chip, chips, "EtherCAT CPU", 1);
    hmi_show(s_rt_chip.obj, false);
    chip_create(&s_cop_chip, chips, false);
    hmi_show(s_cop_chip.obj, false);

    lv_obj_t *clock = hmi_box(bar, LV_FLEX_FLOW_COLUMN, 0);
    lv_obj_set_flex_align(clock, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    s_time = hmi_label(clock, "", HMI_FS_BODY, HMI_SEMIBOLD, HMI_TEXT);
    s_date = hmi_label(clock, "", HMI_FS_TINY, HMI_REGULAR, HMI_TEXT_2);

    /* User level. There is no login yet, so this only shows the level of the mockup. */
    lv_obj_t *user = hmi_box(bar, LV_FLEX_FLOW_ROW, 8);
    lv_obj_set_flex_align(user, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(user, 8, 0);
    lv_obj_t *avatar = hmi_box(user, LV_FLEX_FLOW_ROW, 0);
    lv_obj_set_size(avatar, 38, 38);
    lv_obj_set_style_radius(avatar, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(avatar, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(avatar, 13, 0);
    lv_obj_set_style_border_width(avatar, 1, 0);
    lv_obj_set_style_border_color(avatar, lv_color_black(), 0);
    lv_obj_set_style_border_opa(avatar, 20, 0);
    lv_obj_set_flex_align(avatar, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    hmi_label(avatar, "EN", HMI_FS_SMALL, HMI_SEMIBOLD, HMI_TEXT);
    s_user_name = hmi_label(user, "Engineer", HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT);
}

/* ---- Navigation rail ---- */

static void nav_clicked_cb(lv_event_t *e)
{
    hmi_shell_show((hmi_page_t)(uintptr_t)lv_event_get_user_data(e));
}

static void nav_item_create(nav_item_t *it, lv_obj_t *rail, hmi_page_t page)
{
    it->obj = hmi_box(rail, LV_FLEX_FLOW_COLUMN, 4);
    lv_obj_set_clickable(it->obj, true);
    lv_obj_set_size(it->obj, NAV_ITEM_W, NAV_ITEM_H);
    lv_obj_set_style_radius(it->obj, 6, 0);
    lv_obj_set_style_bg_color(it->obj, HMI_C(HMI_WHITE), 0);
    lv_obj_set_style_bg_opa(it->obj, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_color(it->obj, lv_color_black(), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(it->obj, HMI_TINT_OPA, LV_STATE_PRESSED);
    lv_obj_set_flex_align(it->obj, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_event_cb(it->obj, nav_clicked_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)page);

    it->icon = hmi_icon(it->obj, s_pages[page].icon, 28, HMI_TEXT);
    it->label = hmi_label(it->obj, s_pages[page].name, NAV_LABEL_PX, HMI_REGULAR, HMI_TEXT_2);

    if (page == HMI_PAGE_ALARMS) {
        s_badge = hmi_box(it->obj, LV_FLEX_FLOW_ROW, 0);
        lv_obj_set_ignore_layout(s_badge, true);
        lv_obj_set_hidden(s_badge, true);
        lv_obj_set_pos(s_badge, NAV_ITEM_W / 2 + 6, 6);
        lv_obj_set_height(s_badge, 22);
        lv_obj_set_style_min_width(s_badge, 22, 0);
        lv_obj_set_style_pad_hor(s_badge, 5, 0);
        lv_obj_set_style_radius(s_badge, 11, 0);
        lv_obj_set_style_bg_color(s_badge, HMI_C(HMI_CRITICAL), 0);
        lv_obj_set_style_bg_opa(s_badge, LV_OPA_COVER, 0);
        lv_obj_set_flex_align(s_badge, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        s_badge_label = hmi_label(s_badge, "", HMI_FS_TINY, HMI_SEMIBOLD, HMI_WHITE);
    }
}

static void nav_select(hmi_page_t page)
{
    for (int i = 0; i < HMI_PAGE_COUNT; i++) {
        nav_item_t *it = &s_nav[i];
        bool sel = i == (int)page;
        lv_obj_set_style_bg_opa(it->obj, sel ? HMI_CARD_OPA : LV_OPA_TRANSP, 0); /* selected: like a card */
        hmi_icon_set_color(it->icon, sel ? HMI_ACCENT : HMI_TEXT);
        lv_obj_set_style_text_font(it->label, hmi_font(NAV_LABEL_PX, sel ? HMI_SEMIBOLD : HMI_REGULAR), 0);
        lv_obj_set_style_text_color(it->label, HMI_C(sel ? HMI_ACCENT : HMI_TEXT_2), 0);
    }
}

static void rail_create(lv_obj_t *scr)
{
    lv_obj_t *rail = hmi_box(scr, LV_FLEX_FLOW_COLUMN, 4);
    lv_obj_set_pos(rail, 0, HMI_TITLE_H);
    lv_obj_set_size(rail, HMI_RAIL_W, BOARD_UI_V_RES - HMI_TITLE_H);
    /* Level with the cards of the page: first item with their top edge (page padding 10 + header 44
     * + gap 12), Settings with their bottom edge (user, 2026-12-04). */
    lv_obj_set_style_pad_top(rail, 10 + 44 + 12, 0);
    lv_obj_set_style_pad_bottom(rail, 14, 0);
    lv_obj_set_flex_align(rail, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    for (int i = HMI_PAGE_MAIN; i < HMI_PAGE_SETTINGS; i++) {
        nav_item_create(&s_nav[i], rail, (hmi_page_t)i);
    }
    hmi_spacer(rail);
    nav_item_create(&s_nav[HMI_PAGE_SETTINGS], rail, HMI_PAGE_SETTINGS);
}

/* ---- Public ---- */

lv_obj_t *hmi_page_header(lv_obj_t *page, const char *title, const char *caption, uint32_t caption_color)
{
    lv_obj_t *row = hmi_box(page, LV_FLEX_FLOW_ROW, 12);
    lv_obj_set_size(row, LV_PCT(100), 44);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    hmi_label(row, title, HMI_TITLE_PX, HMI_SEMIBOLD, HMI_TEXT);
    if (caption) {
        lv_obj_t *c = hmi_label(row, caption, HMI_FS_BODY, HMI_REGULAR, caption_color);
        lv_obj_set_style_pad_top(c, 6, 0);
    }
    return row;
}

void hmi_shell_set_machine(bool auto_mode, bool running)
{
    s_auto = auto_mode;
    s_running = running;
    update_machine_chips();
}

bool hmi_shell_auto_mode(void)
{
    return s_auto;
}

bool hmi_shell_running(void)
{
    return s_running;
}

void hmi_shell_reload(void)
{
    if (s_page_area == NULL) {
        return;
    }
    hmi_mc_status_t st;
    if (hmi_machine_status(&st)) {
        s_auto = st.auto_mode;
        s_running = st.state == HMI_MC_RUNNING || st.state == HMI_MC_STOPPING;
        update_machine_chips();
    }
    const hmi_page_t page = page_locked(s_page) ? HMI_PAGE_MAIN : s_page;
    s_page = HMI_PAGE_COUNT; /* so hmi_shell_show() builds it again */
    hmi_shell_show(page);
}

void hmi_shell_show(hmi_page_t page)
{
    /* Selecting Settings again leaves its sub-page for the list, as in NavigationView. */
    if (page >= HMI_PAGE_COUNT || (page == s_page && page != HMI_PAGE_SETTINGS)) {
        return;
    }
    if (page_locked(page)) {
        return; /* Auto */
    }
    s_page = page;
    nav_select(page);
    lv_obj_clean(s_page_area);
    const hmi_machine_t *mc = hmi_machine();
    if (page == HMI_PAGE_MAIN) {
        if (mc) {
            hmi_page_main_mc_create(s_page_area);
        } else {
            hmi_page_main_create(s_page_area);
        }
    } else if (page == HMI_PAGE_MANUAL) {
        hmi_page_manual_create(s_page_area);
    } else if (page == HMI_PAGE_IO) {
        if (mc && (mc->n_in || mc->n_out)) {
            hmi_page_io_mc_create(s_page_area);
        } else {
            hmi_page_io_create(s_page_area);
        }
    } else if (page == HMI_PAGE_ALARMS) {
        hmi_page_alarms_create(s_page_area);
    } else {
        hmi_page_settings_create(s_page_area);
    }
}

/* ---- Page by name (console 'page' command, bench tests without touching the screen) ---- */

static const struct {
    const char *name;
    hmi_page_t page;
    int sub; /* hmi_settings_sub_t, or -1; for Manual: hmi_manual_view_t */
} s_page_names[] = {
    {"main", HMI_PAGE_MAIN, -1},
    {"manual", HMI_PAGE_MANUAL, HMI_MANUAL_JOG},
    {"jog", HMI_PAGE_MANUAL, HMI_MANUAL_JOG},
    {"teach", HMI_PAGE_MANUAL, HMI_MANUAL_TEACH},
#if CONFIG_ECAT_PATH
    {"interp", HMI_PAGE_MANUAL, HMI_MANUAL_INTERP},
#endif
    {"io", HMI_PAGE_IO, -1},
    {"alarms", HMI_PAGE_ALARMS, -1},
    {"settings", HMI_PAGE_SETTINGS, -1},
    {"time", HMI_PAGE_SETTINGS, HMI_SET_TIME},
    {"servo", HMI_PAGE_SETTINGS, HMI_SET_SERVO},
    {"measure", HMI_PAGE_SETTINGS, HMI_SET_MEASURE},
    {"ethercat", HMI_PAGE_SETTINGS, HMI_SET_ETHERCAT},
    {"system", HMI_PAGE_SETTINGS, HMI_SET_SYSTEM},
    {"network", HMI_PAGE_SETTINGS, HMI_SET_NETWORK},
    {"info", HMI_PAGE_SETTINGS, HMI_SET_INFO},
};

bool hmi_open_page(const char *name)
{
    size_t i = 0;
    while (i < sizeof(s_page_names) / sizeof(s_page_names[0]) && strcmp(s_page_names[i].name, name) != 0) {
        i++;
    }
    if (i == sizeof(s_page_names) / sizeof(s_page_names[0]) || s_page_area == NULL || !lvgl_port_lock(1000)) {
        return false;
    }
    if (page_locked(s_page_names[i].page)) {
        lvgl_port_unlock();
        return false;
    }
    if (s_page_names[i].page == HMI_PAGE_MANUAL) {
        hmi_manual_open((hmi_manual_view_t)s_page_names[i].sub);
    } else if (s_page_names[i].page == HMI_PAGE_SETTINGS && s_page_names[i].sub >= 0) {
        hmi_settings_open((hmi_settings_sub_t)s_page_names[i].sub);
    } else {
        hmi_shell_show(s_page_names[i].page);
    }
    lvgl_port_unlock();
    return true;
}

/* Background gradient (HMI_BG_GRADIENT_ON, hmi_internal.h): diagonal from the top left to the bottom
 * right through three soft tints, all about as dark as HMI_BG so the cards keep their contrast. */
#if HMI_BG_GRADIENT_ON
#define HMI_BG_GRAD_A 0xD3E2D9u /* top left: green, a hint of the accent */
#define HMI_BG_GRAD_B 0xCDD5DEu /* middle: cool blue grey */
#define HMI_BG_GRAD_C 0xDAD1D8u /* bottom right: warm rose grey */
static lv_grad_dsc_t s_bg_grad;
#endif

void hmi_shell_create(void)
{
    /* Bottom layer under title bar, rail and page: one solid grey (user, 2026-10-10: no gradient,
     * no dithering), or the gradient above. Cards are white on it, controls sit on the cards. */
    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_style_all(scr);
    lv_obj_set_scrollable(scr, false);
    lv_obj_set_style_bg_color(scr, HMI_C(HMI_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
#if HMI_BG_GRADIENT_ON
    static const uint32_t stops[3] = {HMI_BG_GRAD_A, HMI_BG_GRAD_B, HMI_BG_GRAD_C};
    lv_color_t c[3];
    for (int i = 0; i < 3; i++) {
        c[i] = HMI_C(stops[i]);
    }
    lv_grad_init_stops(&s_bg_grad, c, NULL, NULL, 3);
    lv_grad_linear_init(&s_bg_grad, LV_GRAD_LEFT, LV_GRAD_TOP, LV_GRAD_RIGHT, LV_GRAD_BOTTOM, LV_GRAD_EXTEND_PAD);
    lv_obj_set_style_bg_grad(scr, &s_bg_grad, 0);
#endif

    title_bar_create(scr);
    rail_create(scr);

    /* Page area: only a padding box on the background. */
    s_page_area = hmi_box(scr, LV_FLEX_FLOW_COLUMN, 12);
    lv_obj_set_pos(s_page_area, HMI_RAIL_W, HMI_TITLE_H);
    lv_obj_set_size(s_page_area, BOARD_UI_H_RES - HMI_RAIL_W, BOARD_UI_V_RES - HMI_TITLE_H);
    lv_obj_set_style_pad_top(s_page_area, 10, 0);
    lv_obj_set_style_pad_right(s_page_area, 16, 0);
    lv_obj_set_style_pad_bottom(s_page_area, 14, 0);
    lv_obj_set_style_pad_left(s_page_area, 16, 0);

#if CONFIG_HMI_DEMO_DATA
    hmi_shell_set_machine(true, true);
#else
    hmi_shell_set_machine(false, false);
#endif
    update_clock();
    update_bus_chip();
    update_cpu_chip();
    update_badge();
    lv_timer_create(shell_timer_cb, 500, NULL);
    lv_timer_create(cpu_timer_cb, 250, NULL);
    lv_timer_create(live_timer_cb, LIVE_MS, NULL);
    hmi_shell_show(HMI_PAGE_MAIN);
}
