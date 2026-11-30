/*
 * Main page of a registered machine (hmi_machine.h): the same layout as the mockup's "MAIN — Auto"
 * (hmi_page_main.c), filled from the machine:
 *   left:  state card (state, step, note, live reading, progress), last result with the measured
 *          values, production figures (total, OK, NG, cycle time);
 *   right: Auto / Manual, Start (only if the machine allows a start from the screen, else a hint
 *          to use the machine's buttons), Stop, ORG (if the machine has it), Reset, Master (if
 *          the machine has it), Reset counters.
 *   The latest active alarm is shown in red on the state card's note line; a tap opens Alarms.
 * Polled every POLL_MS; texts change only when they differ (hmi_set_text).
 */

#include <stdio.h>
#include <string.h>
#include "hmi_internal.h"
#include "machine_alarm.h"

#define POLL_MS   200
#define LIVE_MS   50
#define KPI_H     100    /* the counter cards, and Counters 0 beside them */     /* the live reading only: a small label, redrawn when it changes */
#define RIGHT_W   256
#define RESULT_W  214
#define NONE      "\xE2\x80\x94" /* em dash */

typedef struct {
    lv_obj_t *root;
    lv_timer_t *poll, *live_poll;
    lv_obj_t *disc, *ic_play, *ic_stop, *ic_error;
    lv_obj_t *state, *step, *note, *progress;
    lv_obj_t *live_box, *live_name, *live_value, *live_unit;
    lv_obj_t *res_box, *res_label, *res_detail;
    lv_obj_t *val_title;
    lv_obj_t *val_tile[HMI_MC_VALUES], *val_name[HMI_MC_VALUES], *val_value[HMI_MC_VALUES], *val_unit[HMI_MC_VALUES];
    lv_obj_t *kpi_value[4], *kpi_sub[4];
    lv_obj_t *seg_auto, *seg_manual;
    lv_obj_t *run_btn[2], *run_icon[2], *run_label[2], *run_sub[2]; /* START, STOP */
    int8_t shown_state, shown_result, shown_mode, shown_run;
    bool note_is_alarm; /* the note line shows the latest alarm: a tap opens Alarms */
} ui_t;

static ui_t s_ui;

/* ---- Commands ---- */

static void command(hmi_mc_cmd_t cmd)
{
    char why[96];
    if (!hmi_machine_command(cmd, why, sizeof(why))) {
        hmi_confirm("Not possible now", why[0] ? why : "The machine refused the command.", "OK", false, NULL, NULL);
    }
}

static void on_auto(lv_event_t *e)
{
    (void)e;
    command(HMI_MC_CMD_AUTO);
}

static void on_manual(lv_event_t *e)
{
    (void)e;
    command(HMI_MC_CMD_MANUAL);
}

static void on_start(lv_event_t *e)
{
    (void)e;
    command(HMI_MC_CMD_START);
}

static void on_stop(lv_event_t *e)
{
    (void)e;
    command(HMI_MC_CMD_STOP);
}

/*
 * Reset on Main does all of it (user, 2026-11-30): the machine's own alarm, a fault reset of the
 * axes (as Reset on the Alarms page) and Acknowledge all. An acknowledged alarm leaves the list
 * as soon as its cause is gone, so the ones already fixed disappear at once and the others when
 * their condition clears.
 */
static void on_reset(lv_event_t *e)
{
    (void)e;
    hmi_alarms_reset_axes();
    machine_alarm_ack_all();
    command(HMI_MC_CMD_RESET);
}

static void count_reset_cb(bool ok, void *user)
{
    (void)user;
    if (ok) {
        command(HMI_MC_CMD_COUNT_RESET);
    }
}

static void on_count_reset(lv_event_t *e)
{
    (void)e;
    hmi_confirm("Reset the counters?", "Total, OK and NG start again from 0.", "Reset counters", true, count_reset_cb,
                NULL);
}

static void org_cb(bool ok, void *user)
{
    (void)user;
    if (ok) {
        command(HMI_MC_CMD_ORG);
    }
}

static void on_org(lv_event_t *e)
{
    (void)e;
    const hmi_machine_t *mc = hmi_machine();
    hmi_confirm("Return to origin?", mc && mc->org_text ? mc->org_text : "", "ORG", false, org_cb, NULL);
}

static void master_cb(bool ok, void *user)
{
    (void)user;
    if (ok) {
        command(HMI_MC_CMD_MASTER);
    }
}

static void on_master(lv_event_t *e)
{
    (void)e;
    const hmi_machine_t *mc = hmi_machine();
    hmi_confirm("Measure the master?", mc && mc->master_text ? mc->master_text : "", "Measure master", false,
                master_cb, NULL);
}

static void on_note(lv_event_t *e)
{
    (void)e;
    if (s_ui.note_is_alarm) {
        hmi_shell_show(HMI_PAGE_ALARMS);
    }
}

/* ---- Update ---- */

static uint32_t tone_color(uint8_t tone)
{
    switch (tone) {
    case HMI_MC_TONE_GOOD: return HMI_SUCCESS;
    case HMI_MC_TONE_BAD: return HMI_CRITICAL;
    case HMI_MC_TONE_ACCENT: return HMI_ACCENT;
    case HMI_MC_TONE_DIM: return HMI_TEXT_OFF;
    default: return HMI_TEXT;
    }
}

static void segment_style(lv_obj_t *seg, bool selected)
{
    lv_obj_t *label = lv_obj_get_child(seg, 0);
    lv_obj_set_style_bg_opa(seg, selected ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_opa(seg, selected ? HMI_STROKE_OPA : LV_OPA_TRANSP, 0);
    lv_obj_set_style_text_font(label, hmi_font(HMI_FS_BODY, selected ? HMI_SEMIBOLD : HMI_REGULAR), 0);
    lv_obj_set_style_text_color(label, HMI_C(selected ? HMI_ACCENT : HMI_TEXT_2), 0);
}

static void show_state(const hmi_mc_status_t *st)
{
    if (s_ui.shown_state == (int8_t)st->state) {
        return;
    }
    s_ui.shown_state = (int8_t)st->state;
    static const char *const names[] = {"Not ready", "Ready", "Running", "Stopping", "Alarm"};
    uint32_t bg = 0xEFEFEF;
    lv_obj_t *icon = s_ui.ic_stop;
    uint32_t icolor = HMI_TEXT_2;
    switch (st->state) {
    case HMI_MC_READY: icon = s_ui.ic_play; icolor = HMI_TEXT_2; break;
    case HMI_MC_RUNNING: bg = HMI_SUCCESS_BG; icon = s_ui.ic_play; icolor = HMI_SUCCESS; break;
    case HMI_MC_STOPPING: bg = HMI_CAUTION_BG; icolor = HMI_CAUTION; break;
    case HMI_MC_ALARM: bg = HMI_CRITICAL_BG; icon = s_ui.ic_error; break;
    default: break;
    }
    lv_obj_set_style_bg_color(s_ui.disc, HMI_C(bg), 0);
    lv_obj_set_hidden(s_ui.ic_play, icon != s_ui.ic_play);
    lv_obj_set_hidden(s_ui.ic_stop, icon != s_ui.ic_stop);
    lv_obj_set_hidden(s_ui.ic_error, icon != s_ui.ic_error);
    if (icon != s_ui.ic_error) {
        hmi_icon_set_color(icon, icolor);
    }
    hmi_set_text(s_ui.state, st->state < 5 ? names[st->state] : "?");
}

static void show_result(const hmi_mc_status_t *st)
{
    hmi_set_text(s_ui.res_detail, st->result_detail[0] ? st->result_detail : " ");
    if (s_ui.shown_result == (int8_t)st->result) {
        return;
    }
    s_ui.shown_result = (int8_t)st->result;
    const char *text = NONE;
    uint32_t bg = 0xF3F3F3, fg = HMI_TEXT_2;
    switch (st->result) {
    case HMI_MC_RES_OK: text = "OK"; bg = HMI_SUCCESS_BG; fg = HMI_SUCCESS; break;
    case HMI_MC_RES_NG: text = "NG"; bg = HMI_CRITICAL_BG; fg = HMI_CRITICAL; break;
    case HMI_MC_RES_ERROR: text = "Error"; bg = HMI_CAUTION_BG; fg = HMI_CAUTION; break;
    case HMI_MC_RES_ABORTED: text = "Stopped"; break;
    case HMI_MC_RES_MASTER: text = "Master"; fg = HMI_ACCENT; break;
    default: break;
    }
    lv_obj_set_style_bg_color(s_ui.res_box, HMI_C(bg), 0);
    lv_obj_set_style_text_color(s_ui.res_label, HMI_C(fg), 0);
    lv_obj_set_style_text_font(s_ui.res_label,
                               hmi_font(st->result == HMI_MC_RES_OK || st->result == HMI_MC_RES_NG ? HMI_FS_HUGE : HMI_FS_HEAD,
                                        HMI_SEMIBOLD),
                               0);
    hmi_set_text(s_ui.res_label, text);
}

static void show_live(const hmi_mc_status_t *st)
{
    lv_obj_set_hidden(s_ui.live_box, st->live.name[0] == '\0');
    if (st->live.name[0]) {
        hmi_set_text(s_ui.live_name, st->live.name);
        hmi_set_text(s_ui.live_value, st->live.value[0] ? st->live.value : NONE);
        hmi_set_text(s_ui.live_unit, st->live.unit[0] ? st->live.unit : " ");
        lv_obj_set_style_text_color(s_ui.live_value, HMI_C(tone_color(st->live.tone)), 0);
    }
}

/* Cycle time (Cycle time card): running, the time so far, else the last cycle. One decimal,
 * refreshed with the live reading every LIVE_MS so it counts up evenly. */
static void show_cycle(const hmi_mc_status_t *st)
{
    char t[24];
    if (st->cycle_ms) {
        const uint32_t ds = (st->cycle_ms + 50) / 100;
        snprintf(t, sizeof(t), "%lu.%lu s", (unsigned long)(ds / 10), (unsigned long)(ds % 10));
        hmi_set_text(s_ui.kpi_value[3], t);
    } else {
        hmi_set_text(s_ui.kpi_value[3], NONE);
    }
    const bool run = st->state == HMI_MC_RUNNING || st->state == HMI_MC_STOPPING;
    hmi_set_text(s_ui.kpi_sub[3], run ? "This cycle" : "Last cycle");
}

static void live_cb(lv_timer_t *t)
{
    (void)t;
    hmi_mc_status_t st;
    if (hmi_machine_status(&st)) {
        show_live(&st);
        show_cycle(&st);
    }
}

/*
 * The note line: the latest active alarm in red (a tap opens Alarms), else why the machine cannot
 * start (caution). While not ready with an alarm shown, the reason moves to the step line.
 */
static void show_note(const hmi_mc_status_t *st)
{
    char t[160];
    int total = 0;
    machine_alarm_counts(&total, NULL, NULL);
    machine_alarm_t a;
    s_ui.note_is_alarm = total > 0 && machine_alarm_list(&a, 1) == 1;
    if (s_ui.note_is_alarm) {
        if (total > 1) {
            snprintf(t, sizeof(t), "%s \xC2\xB7 %s  (+%d more)", a.code, a.title, total - 1);
        } else {
            snprintf(t, sizeof(t), "%s \xC2\xB7 %s", a.code, a.title);
        }
        hmi_set_text(s_ui.note, t);
        lv_obj_set_style_text_color(s_ui.note, HMI_C(HMI_CRITICAL), 0);
        if (st->state == HMI_MC_NOT_READY && st->note[0]) {
            snprintf(t, sizeof(t), "%s: %s", st->step, st->note);
            hmi_set_text(s_ui.step, t);
        } else {
            hmi_set_text(s_ui.step, st->step[0] ? st->step : " ");
        }
        return;
    }
    hmi_set_text(s_ui.step, st->step[0] ? st->step : " ");
    hmi_set_text(s_ui.note, st->note[0] ? st->note : " ");
    lv_obj_set_style_text_color(s_ui.note, HMI_C(st->state == HMI_MC_ALARM ? HMI_CRITICAL : HMI_CAUTION), 0);
}

/* START / STOP show the state: the one that applies is filled, the other outlined. */
static void show_run(const hmi_mc_status_t *st)
{
    if (s_ui.run_btn[0] == NULL) {
        return;
    }
    const bool running = st->state == HMI_MC_RUNNING;
    if (s_ui.shown_run == (int8_t)running) {
        return;
    }
    s_ui.shown_run = (int8_t)running;
    static const uint32_t colors[2] = {HMI_SUCCESS, HMI_CRITICAL};
    static const char *const subs[2] = {"Running", "Stopped"};
    for (int k = 0; k < 2; k++) {
        const bool on = (k == 0) == running;
        lv_obj_set_style_bg_color(s_ui.run_btn[k], HMI_C(on ? colors[k] : HMI_WHITE), 0);
        lv_obj_set_style_border_width(s_ui.run_btn[k], 2, 0);
        lv_obj_set_style_border_color(s_ui.run_btn[k], HMI_C(colors[k]), 0);
        lv_obj_set_style_border_opa(s_ui.run_btn[k], LV_OPA_COVER, 0);
        const uint32_t fg = on ? HMI_WHITE : colors[k];
        hmi_icon_set_color(s_ui.run_icon[k], fg);
        lv_obj_set_style_text_color(s_ui.run_label[k], HMI_C(fg), 0);
        lv_obj_set_style_text_color(s_ui.run_sub[k], HMI_C(fg), 0);
        hmi_set_text(s_ui.run_sub[k], on ? subs[k] : " ");
    }
}

static void refresh(void)
{
    hmi_mc_status_t st;
    if (!hmi_machine_status(&st)) {
        return;
    }
    char t[64];
    show_state(&st);
    show_note(&st);
    show_live(&st);
    const int pct = st.state == HMI_MC_RUNNING || st.state == HMI_MC_STOPPING ? (st.progress > 100 ? 100 : st.progress) : 0;
    lv_obj_set_width(s_ui.progress, lv_pct(pct));

    show_result(&st);
    hmi_set_text(s_ui.val_title, st.values_title[0] ? st.values_title : "Values");
    for (int i = 0; i < HMI_MC_VALUES; i++) {
        const bool used = i < st.n_values;
        lv_obj_set_hidden(s_ui.val_tile[i], !used);
        if (!used) {
            continue;
        }
        hmi_set_text(s_ui.val_name[i], st.values[i].name);
        hmi_set_text(s_ui.val_value[i], st.values[i].value[0] ? st.values[i].value : NONE);
        hmi_set_text(s_ui.val_unit[i], st.values[i].unit[0] ? st.values[i].unit : " ");
        lv_obj_set_style_text_color(s_ui.val_value[i], HMI_C(tone_color(st.values[i].tone)), 0);
    }

    snprintf(t, sizeof(t), "%lu", (unsigned long)st.total);
    hmi_set_text(s_ui.kpi_value[0], t);
    snprintf(t, sizeof(t), "%lu", (unsigned long)st.ok);
    hmi_set_text(s_ui.kpi_value[1], t);
    snprintf(t, sizeof(t), "%lu", (unsigned long)st.ng);
    hmi_set_text(s_ui.kpi_value[2], t);
    if (st.total) {
        snprintf(t, sizeof(t), "Yield %.1f %%", 100.0 * st.ok / st.total);
        hmi_set_text(s_ui.kpi_sub[1], t);
        snprintf(t, sizeof(t), "Rate %.1f %%", 100.0 * st.ng / st.total);
        hmi_set_text(s_ui.kpi_sub[2], t);
    } else {
        hmi_set_text(s_ui.kpi_sub[1], "Yield " NONE);
        hmi_set_text(s_ui.kpi_sub[2], "Rate " NONE);
    }
    show_cycle(&st);

    show_run(&st);
    if (s_ui.shown_mode != (int8_t)st.auto_mode) {
        s_ui.shown_mode = (int8_t)st.auto_mode;
        segment_style(s_ui.seg_auto, st.auto_mode);
        segment_style(s_ui.seg_manual, !st.auto_mode);
    }
}

static void poll_cb(lv_timer_t *t)
{
    (void)t;
    refresh();
}

/* ---- Layout ---- */

static void state_card(lv_obj_t *col)
{
    lv_obj_t *card = hmi_card(col, 14, 16, 10);
    lv_obj_set_width(card, LV_PCT(100));
    lv_obj_t *row = hmi_box(card, LV_FLEX_FLOW_ROW, 12);
    lv_obj_set_width(row, LV_PCT(100));
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    s_ui.disc = hmi_box(row, LV_FLEX_FLOW_ROW, 0);
    lv_obj_set_size(s_ui.disc, 48, 48);
    lv_obj_set_style_radius(s_ui.disc, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_ui.disc, LV_OPA_COVER, 0);
    lv_obj_set_flex_align(s_ui.disc, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    s_ui.ic_play = hmi_icon(s_ui.disc, HMI_ICON_PLAY, 22, HMI_SUCCESS);
    s_ui.ic_stop = hmi_icon(s_ui.disc, HMI_ICON_STOP, 20, HMI_TEXT_2);
    s_ui.ic_error = hmi_icon(s_ui.disc, HMI_ICON_ERROR, 26, HMI_CRITICAL);

    lv_obj_t *text = hmi_box(row, LV_FLEX_FLOW_COLUMN, 0);
    lv_obj_set_flex_grow(text, 1);
    s_ui.state = hmi_label(text, "", HMI_FS_HEAD, HMI_SEMIBOLD, HMI_TEXT);
    s_ui.step = hmi_label(text, "", HMI_FS_BODY, HMI_REGULAR, HMI_TEXT_2);
    lv_obj_set_width(s_ui.step, LV_PCT(100));
    lv_label_set_long_mode(s_ui.step, LV_LABEL_LONG_MODE_DOTS);

    /* Live reading (hmi_mc_status_t.live), hidden while the machine gives none */
    s_ui.live_box = hmi_box(row, LV_FLEX_FLOW_COLUMN, 0);
    lv_obj_set_flex_align(s_ui.live_box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_right(s_ui.live_box, 4, 0);
    s_ui.live_name = hmi_label(s_ui.live_box, "", HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT_2);
    lv_obj_t *lv = hmi_box(s_ui.live_box, LV_FLEX_FLOW_ROW, 4);
    lv_obj_set_flex_align(lv, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    s_ui.live_value = hmi_label(lv, NONE, HMI_FS_HEAD, HMI_SEMIBOLD, HMI_TEXT);
    s_ui.live_unit = hmi_label(lv, " ", HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT_2);
    lv_obj_set_style_pad_bottom(s_ui.live_unit, 3, 0);
    lv_obj_set_hidden(s_ui.live_box, true);


    s_ui.note = hmi_label(card, " ", HMI_FS_BODY, HMI_SEMIBOLD, HMI_CAUTION);
    lv_obj_set_width(s_ui.note, LV_PCT(100));
    lv_obj_set_clickable(s_ui.note, true);
    lv_obj_add_event_cb(s_ui.note, on_note, LV_EVENT_CLICKED, NULL);
    lv_label_set_long_mode(s_ui.note, LV_LABEL_LONG_MODE_DOTS);

    lv_obj_t *track = hmi_box(card, -1, 0);
    lv_obj_set_size(track, LV_PCT(100), 4);
    lv_obj_set_style_radius(track, 2, 0);
    lv_obj_set_style_bg_color(track, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_10, 0);
    s_ui.progress = hmi_box(track, -1, 0);
    lv_obj_set_size(s_ui.progress, 0, 4);
    lv_obj_set_style_radius(s_ui.progress, 2, 0);
    lv_obj_set_style_bg_color(s_ui.progress, HMI_C(HMI_ACCENT), 0);
    lv_obj_set_style_bg_opa(s_ui.progress, LV_OPA_COVER, 0);
}

static void result_row(lv_obj_t *col)
{
    lv_obj_t *row = hmi_box(col, LV_FLEX_FLOW_ROW, 10);
    lv_obj_set_width(row, LV_PCT(100));
    lv_obj_set_flex_grow(row, 1);

    /* Last result */
    lv_obj_t *c = hmi_card(row, 12, 14, 8);
    lv_obj_set_size(c, RESULT_W, LV_PCT(100));
    hmi_label(c, "Last result", HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT_2);
    s_ui.res_box = hmi_box(c, LV_FLEX_FLOW_ROW, 0);
    lv_obj_set_width(s_ui.res_box, LV_PCT(100));
    lv_obj_set_flex_grow(s_ui.res_box, 1);
    lv_obj_set_style_radius(s_ui.res_box, 8, 0);
    lv_obj_set_style_bg_opa(s_ui.res_box, LV_OPA_COVER, 0);
    lv_obj_set_flex_align(s_ui.res_box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    s_ui.res_label = hmi_label(s_ui.res_box, NONE, HMI_FS_HUGE, HMI_SEMIBOLD, HMI_TEXT_2);
    s_ui.res_detail = hmi_label(c, " ", HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT_2);
    lv_obj_set_width(s_ui.res_detail, LV_PCT(100));
    lv_label_set_long_mode(s_ui.res_detail, LV_LABEL_LONG_MODE_WRAP);

    /* Measured values: 3 x 2 tiles */
    c = hmi_card(row, 12, 14, 8);
    lv_obj_set_height(c, LV_PCT(100));
    lv_obj_set_flex_grow(c, 1);
    s_ui.val_title = hmi_label(c, "Values", HMI_FS_BODY, HMI_SEMIBOLD, HMI_TEXT);
    static const int32_t cols[] = {LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_TEMPLATE_LAST};
    static const int32_t rows[] = {LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_TEMPLATE_LAST};
    lv_obj_t *grid = hmi_box(c, -1, 0);
    lv_obj_set_width(grid, LV_PCT(100));
    lv_obj_set_flex_grow(grid, 1);
    lv_obj_set_grid_dsc_array(grid, cols, rows);
    lv_obj_set_style_pad_column(grid, 8, 0);
    lv_obj_set_style_pad_row(grid, 8, 0);
    for (int i = 0; i < HMI_MC_VALUES; i++) {
        lv_obj_t *tile = hmi_box(grid, LV_FLEX_FLOW_COLUMN, 0);
        lv_obj_set_grid_cell(tile, LV_GRID_ALIGN_STRETCH, i % 3, 1, LV_GRID_ALIGN_STRETCH, i / 3, 1);
        lv_obj_set_style_pad_hor(tile, 10, 0);
        lv_obj_set_style_pad_ver(tile, 6, 0);
        lv_obj_set_style_radius(tile, 6, 0);
        lv_obj_set_style_bg_color(tile, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(tile, 8, 0); /* black at 3 % */
        lv_obj_set_flex_align(tile, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        s_ui.val_tile[i] = tile;
        s_ui.val_name[i] = hmi_label(tile, "", HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT_2);
        lv_obj_t *vr = hmi_box(tile, LV_FLEX_FLOW_ROW, 4);
        lv_obj_set_flex_align(vr, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
        s_ui.val_value[i] = hmi_label(vr, "", HMI_FS_HEAD, HMI_SEMIBOLD, HMI_TEXT);
        s_ui.val_unit[i] = hmi_label(vr, "", HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT_2);
        lv_obj_set_style_pad_bottom(s_ui.val_unit[i], 3, 0);
    }
}

static void kpi(lv_obj_t *parent, int i, const char *caption, uint32_t color)
{
    lv_obj_t *c = hmi_card(parent, 10, 12, 2);
    lv_obj_set_flex_grow(c, 1);
    lv_obj_set_size(c, 0, LV_PCT(100)); /* share the row equally, whatever the text */
    hmi_label(c, caption, HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT_2);
    s_ui.kpi_value[i] = hmi_label(c, NONE, HMI_TITLE_PX, HMI_SEMIBOLD, color);
    s_ui.kpi_sub[i] = hmi_label(c, " ", HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT_2);
}

static lv_obj_t *segment(lv_obj_t *track, const char *text, lv_event_cb_t cb)
{
    lv_obj_t *s = hmi_box(track, LV_FLEX_FLOW_ROW, 0);
    lv_obj_set_clickable(s, true);
    lv_obj_set_height(s, HMI_TOUCH_H);
    lv_obj_set_flex_grow(s, 1);
    lv_obj_set_style_radius(s, 4, 0);
    lv_obj_set_style_bg_color(s, HMI_C(HMI_WHITE), 0);
    lv_obj_set_style_border_width(s, 1, 0);
    lv_obj_set_style_border_color(s, lv_color_black(), 0);
    lv_obj_set_flex_align(s, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_event_cb(s, cb, LV_EVENT_CLICKED, NULL);
    hmi_label(s, text, HMI_FS_BODY, HMI_REGULAR, HMI_TEXT_2);
    return s;
}

/* A row of the right column that takes a share of the free height (at least min_h). */
static lv_obj_t *grow_row(lv_obj_t *col, int32_t min_h, int grow)
{
    lv_obj_t *row = hmi_box(col, LV_FLEX_FLOW_ROW, 8);
    lv_obj_set_width(row, LV_PCT(100));
    lv_obj_set_style_min_height(row, min_h, 0);
    lv_obj_set_flex_grow(row, grow);
    return row;
}

#define NO_ICON (-1)

static lv_obj_t *row_button(lv_obj_t *row, int icon, const char *text, bool strong, lv_event_cb_t cb)
{
    lv_obj_t *b = hmi_control(row, 0, LV_PCT(100));
    lv_obj_set_flex_grow(b, 1);
    if (icon != NO_ICON) {
        hmi_icon(b, (hmi_icon_t)icon, HMI_ICON_BTN, HMI_TEXT);
    }
    hmi_label(b, text, HMI_FS_LARGE, strong ? HMI_SEMIBOLD : HMI_REGULAR, HMI_TEXT);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return b;
}

/* START or STOP: icon over the word, and the state ("Running" / "Stopped") under it when it applies. */
static void run_button(lv_obj_t *row, int k, hmi_icon_t icon, const char *text, lv_event_cb_t cb)
{
    lv_obj_t *b = hmi_filled_button(row, LV_PCT(100), k == 0 ? HMI_SUCCESS : HMI_CRITICAL, 8);
    lv_obj_set_flex_grow(b, 1);
    lv_obj_set_width(b, 0);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(b, 4, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    s_ui.run_btn[k] = b;
    s_ui.run_icon[k] = hmi_icon(b, icon, 26, HMI_WHITE);
    s_ui.run_label[k] = hmi_label(b, text, HMI_TITLE_PX, HMI_SEMIBOLD, HMI_WHITE);
    s_ui.run_sub[k] = hmi_label(b, " ", HMI_FS_SMALL, HMI_SEMIBOLD, HMI_WHITE);
}

/*
 * Right column: Auto / Manual on top; START and STOP side by side (a machine without a start from
 * the screen gets its start hint and Stop instead); ORG and Reset; Counters 0 at the bottom, as
 * high as the counter cards beside it. START / STOP and ORG / Reset share the free height.
 */
static void build_right(lv_obj_t *col, const hmi_machine_t *mc)
{
    lv_obj_t *track = hmi_box(col, LV_FLEX_FLOW_ROW, 4);
    lv_obj_set_width(track, LV_PCT(100));
    lv_obj_set_style_pad_all(track, 3, 0);
    lv_obj_set_style_radius(track, 6, 0);
    lv_obj_set_style_bg_color(track, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(track, HMI_TINT_OPA, 0);
    lv_obj_set_style_border_width(track, 1, 0);
    lv_obj_set_style_border_color(track, lv_color_black(), 0);
    lv_obj_set_style_border_opa(track, HMI_STROKE_OPA, 0);
    s_ui.seg_auto = segment(track, "Auto", on_auto);
    s_ui.seg_manual = segment(track, "Manual", on_manual);

    if (mc->screen_start) {
        lv_obj_t *run = grow_row(col, 120, 3);
        run_button(run, 0, HMI_ICON_PLAY, "START", on_start);
        run_button(run, 1, HMI_ICON_STOP, "STOP", on_stop);
    } else {
        lv_obj_t *hint = hmi_card(col, 10, 14, 0);
        lv_obj_set_width(hint, LV_PCT(100));
        lv_obj_set_style_min_height(hint, 84, 0);
        lv_obj_set_flex_grow(hint, 2);
        lv_obj_set_flex_flow(hint, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(hint, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(hint, 12, 0);
        hmi_icon(hint, HMI_ICON_PLAY, 28, HMI_SUCCESS);
        lv_obj_t *l = hmi_label(hint, mc->start_hint ? mc->start_hint : "Start on the machine", HMI_FS_LARGE,
                                HMI_SEMIBOLD, HMI_TEXT);
        lv_obj_set_flex_grow(l, 1);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_t *b = hmi_filled_button(col, 68, HMI_CRITICAL, 8);
        lv_obj_set_style_min_height(b, 68, 0);
        lv_obj_set_flex_grow(b, 3);
        lv_obj_add_event_cb(b, on_stop, LV_EVENT_CLICKED, NULL);
        hmi_icon(b, HMI_ICON_STOP, 26, HMI_WHITE);
        hmi_label(b, "Stop", HMI_TITLE_PX, HMI_SEMIBOLD, HMI_WHITE);
    }

    lv_obj_t *row = grow_row(col, 56, 2);
    if (mc->org_text) {
        row_button(row, HMI_ICON_HOME, "ORG", true, on_org);
    }
    row_button(row, HMI_ICON_RESET, "Reset", false, on_reset);

    row = hmi_box(col, LV_FLEX_FLOW_ROW, 8);
    lv_obj_set_size(row, LV_PCT(100), KPI_H); /* level with the counter cards */
    if (mc->master_text) {
        row_button(row, NO_ICON, "Master", false, on_master);
    }
    row_button(row, NO_ICON, "Counters 0", false, on_count_reset);
}
static void deleted_cb(lv_event_t *e)
{
    (void)e;
    if (s_ui.poll) {
        lv_timer_delete(s_ui.poll);
    }
    if (s_ui.live_poll) {
        lv_timer_delete(s_ui.live_poll);
    }
    memset(&s_ui, 0, sizeof(s_ui));
}

void hmi_page_main_mc_create(lv_obj_t *page)
{
    const hmi_machine_t *mc = hmi_machine();
    memset(&s_ui, 0, sizeof(s_ui));
    s_ui.shown_state = s_ui.shown_result = s_ui.shown_mode = s_ui.shown_run = -1;
    s_ui.root = hmi_box(page, LV_FLEX_FLOW_COLUMN, 12);
    lv_obj_set_size(s_ui.root, LV_PCT(100), LV_PCT(100));
    lv_obj_add_event_cb(s_ui.root, deleted_cb, LV_EVENT_DELETE, NULL);

    lv_obj_t *header = hmi_page_header(s_ui.root, "Main", CONFIG_HMI_MACHINE_NAME, HMI_TEXT_2);
    (void)header;

    lv_obj_t *body = hmi_box(s_ui.root, LV_FLEX_FLOW_ROW, 12);
    lv_obj_set_width(body, LV_PCT(100));
    lv_obj_set_flex_grow(body, 1);

    lv_obj_t *left = hmi_box(body, LV_FLEX_FLOW_COLUMN, 10);
    lv_obj_set_height(left, LV_PCT(100));
    lv_obj_set_flex_grow(left, 1);
    state_card(left);
    result_row(left);
    lv_obj_t *kpis = hmi_box(left, LV_FLEX_FLOW_ROW, 10);
    lv_obj_set_size(kpis, LV_PCT(100), KPI_H);
    kpi(kpis, 0, "Total", HMI_TEXT);
    kpi(kpis, 1, "OK", HMI_SUCCESS);
    kpi(kpis, 2, "NG", HMI_CRITICAL);
    kpi(kpis, 3, "Cycle time", HMI_TEXT);
    hmi_set_text(s_ui.kpi_sub[0], "Since the last reset");
    hmi_set_text(s_ui.kpi_sub[3], "Last cycle");

    lv_obj_t *right = hmi_box(body, LV_FLEX_FLOW_COLUMN, 10);
    lv_obj_set_size(right, RIGHT_W, LV_PCT(100));
    build_right(right, mc);

    refresh();
    s_ui.poll = lv_timer_create(poll_cb, POLL_MS, NULL);
    s_ui.live_poll = lv_timer_create(live_cb, LIVE_MS, NULL);
}
