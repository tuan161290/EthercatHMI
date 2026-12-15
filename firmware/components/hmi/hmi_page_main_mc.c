/*
 * Main page of a registered machine (hmi_machine.h): the same layout as the mockup's "MAIN — Auto"
 * (hmi_page_main.c), filled from the machine:
 *   left:  state card (state, step, note, progress), and cards with the last result, the
 *          measured values and the production figures (total, OK, NG, cycle time);
 *   right: Start (only if the machine allows a start from the screen, else a hint
 *          to use the machine's buttons), Stop, ORG (if the machine has it), Reset, Master (if
 *          the machine has it), Reset counters.
 *   The latest active alarm is shown in red on the state card's note line; a tap opens Alarms.
 *   The Auto / Manual switch and the live reading are in the title bar (hmi_shell.c).
 * Polled every POLL_MS; texts change only when they differ (hmi_set_text).
 */

#include <stdio.h>
#include <string.h>
#include "hmi_internal.h"
#include "machine_alarm.h"

#define POLL_MS   200
#define CYCLE_MS  50     /* the running cycle time only */
#define KPI_H     100    /* the counter cards, and Master and Counters 0 beside them */
#define RIGHT_W   256
#define MARK_R    9      /* dot on a measuring point of the machine's picture (px) */
#define MARK_EDGE 2      /* its white edge, so it stands out on any part of the picture */
#define MARK_W    3      /* width of its leader line */
#define MARK_IDLE 0x4682B4 /* dot and line without a verdict: steel blue, the complement of the jig's orange */
#define BTN_W11   0xFDFDFD /* a Windows 11 standard button: near-white, hairline stroke, darker bottom edge */
#define C_ORG     0x4682B4 /* SteelBlue */
#define C_RESET   0xE06C00 /* orange */
#define NONE      "\xE2\x80\x94" /* em dash */

enum { ACT_START, ACT_STOP, ACT_ORG, ACT_RESET, ACT_COUNT };

typedef struct {
    lv_obj_t *root;
    lv_timer_t *poll, *cycle_poll;
    lv_obj_t *disc, *ic_play, *ic_stop, *ic_error;
    lv_obj_t *state, *step, *note, *progress;
    lv_obj_t *res_box, *res_label, *res_detail;
    lv_obj_t *val_title, *val2_card, *val2_title;
    lv_obj_t *val_tile[HMI_MC_VALUES], *val_name[HMI_MC_VALUES], *val_value[HMI_MC_VALUES], *val_unit[HMI_MC_VALUES];
    lv_obj_t *val_caption[HMI_MC_VALUES];
    lv_obj_t *kpi_value[4], *kpi_sub[4];
    lv_obj_t *act_btn[ACT_COUNT], *act_icon[ACT_COUNT], *act_label[ACT_COUNT], *act_sub[ACT_COUNT];
    int8_t shown_state, shown_result, shown_act[ACT_COUNT]; /* -1 = nothing shown yet */
    uint8_t shown_tone[HMI_MC_VALUES]; /* hmi_mc_tone_t; 0 = normal, as the tiles are built */
    bool note_is_alarm; /* the note line shows the latest alarm: a tap opens Alarms */
    bool stacked;       /* the first values beside the machine's picture: their caption on two lines */
    lv_obj_t *pic;      /* the machine's picture, NULL = none */
    lv_obj_t *pic_grid; /* the grid holding it and values 1-4, redrawn when a verdict changes a mark's colour */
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

/* The look of the last result's box and of a height's tile: no grey fill (user, 2026-12-14), the
 * cards' hairline stroke, and with a verdict (`on`) its light colour `bg` as the fill (user,
 * 2026-12-15: no glow, the colour only). Set only when the verdict changes. */
static void verdict_style(lv_obj_t *o, bool on, uint32_t bg)
{
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, lv_color_black(), 0);
    lv_obj_set_style_border_opa(o, HMI_STROKE_OPA, 0);
    lv_obj_set_style_bg_color(o, HMI_C(on ? bg : HMI_WHITE), 0);
    lv_obj_set_style_bg_opa(o, on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
}

static void show_result(const hmi_mc_status_t *st)
{
    hmi_set_text(s_ui.res_detail, st->result_detail[0] ? st->result_detail : " ");
    if (s_ui.shown_result == (int8_t)st->result) {
        return;
    }
    s_ui.shown_result = (int8_t)st->result;
    const char *text = NONE;
    uint32_t bg = 0, fg = HMI_TEXT_2; /* bg: the verdict's fill, 0 = none */
    switch (st->result) {
    case HMI_MC_RES_OK: text = "OK"; bg = HMI_SUCCESS_BG; fg = HMI_SUCCESS; break;
    case HMI_MC_RES_NG: text = "NG"; bg = HMI_CRITICAL_BG; fg = HMI_CRITICAL; break;
    case HMI_MC_RES_ERROR: text = "Error"; bg = HMI_CAUTION_BG; fg = HMI_CAUTION; break;
    case HMI_MC_RES_ABORTED: text = "Stopped"; break;
    case HMI_MC_RES_MASTER: text = "Master"; fg = HMI_ACCENT; break;
    default: break;
    }
    verdict_style(s_ui.res_box, bg != 0, bg);
    lv_obj_set_style_text_color(s_ui.res_label, HMI_C(fg), 0);
    lv_obj_set_style_text_font(s_ui.res_label,
                               hmi_font(st->result == HMI_MC_RES_OK || st->result == HMI_MC_RES_NG ? HMI_FS_HUGE : HMI_FS_HEAD,
                                        HMI_SEMIBOLD),
                               0);
    hmi_set_text(s_ui.res_label, text);
}

/* Cycle time (Cycle time card): running, the time so far, else the last cycle. One decimal,
 * refreshed every CYCLE_MS so it counts up evenly. */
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

static void cycle_cb(lv_timer_t *t)
{
    (void)t;
    hmi_mc_status_t st;
    if (hmi_machine_status(&st)) {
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
        hmi_set_text_color(s_ui.note, HMI_CRITICAL);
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
    hmi_set_text_color(s_ui.note, st->state == HMI_MC_ALARM ? HMI_CRITICAL : HMI_CAUTION);
}

/* START, STOP, ORG and RESET show the state: the ones that apply are filled, the others outlined in
 * their colour (ORG and RESET: user, 2026-12-04). */
/* A Windows 11 button (user, 2026-12-15): standard (near-white, hairline stroke, darker bottom edge),
 * or with `fill` an accent button filled in that colour. Pressed: shaded, as hmi_filled_button(). */
static void w11_style(lv_obj_t *b, uint32_t fill)
{
    hmi_set_bg_color(b, fill ? fill : BTN_W11);
    hmi_style_num(b, LV_STYLE_BORDER_OPA, fill ? LV_OPA_20 : HMI_STROKE_OPA, 0);
    hmi_button_edge(b, fill ? LV_OPA_40 : HMI_ELEV_OPA);
}

static void show_actions(const hmi_mc_status_t *st)
{
    static const uint32_t colors[ACT_COUNT] = {HMI_SUCCESS, HMI_CRITICAL, C_ORG, C_RESET};
    static const char *const subs[ACT_COUNT] = {"Running", "Stopped", "At origin", "Alarm"};
    int alarms = 0;
    machine_alarm_counts(&alarms, NULL, NULL);
    const bool running = st->state == HMI_MC_RUNNING;
    const bool on[ACT_COUNT] = {running, !running, st->at_origin, alarms > 0 || st->state == HMI_MC_ALARM};
    for (int k = 0; k < ACT_COUNT; k++) {
        if (s_ui.act_btn[k] == NULL || s_ui.shown_act[k] == (int8_t)on[k]) {
            continue;
        }
        s_ui.shown_act[k] = (int8_t)on[k];
        /* the state that applies: filled in the button's colour; otherwise a standard button
         * with the icon in that colour */
        w11_style(s_ui.act_btn[k], on[k] ? colors[k] : 0);
        hmi_icon_set_color(s_ui.act_icon[k], on[k] ? HMI_WHITE : colors[k]);
        hmi_set_text_color(s_ui.act_label[k], on[k] ? HMI_WHITE : HMI_TEXT);
        hmi_set_text_color(s_ui.act_sub[k], on[k] ? HMI_WHITE : HMI_TEXT_2);
        hmi_set_text(s_ui.act_sub[k], on[k] ? subs[k] : " ");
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
    const int pct = st.state == HMI_MC_RUNNING || st.state == HMI_MC_STOPPING ? (st.progress > 100 ? 100 : st.progress) : 0;
    lv_obj_set_width(s_ui.progress, lv_pct(pct));

    show_result(&st);
    hmi_set_text(s_ui.val_title, st.values_title[0] ? st.values_title : "Values");
    hmi_set_text(s_ui.val2_title, st.values2_title[0] ? st.values2_title : " ");
    lv_obj_set_hidden(s_ui.val2_card, st.n_values <= HMI_MC_VALUES_1);
    for (int i = 0; i < HMI_MC_VALUES; i++) {
        const bool used = i < st.n_values;
        lv_obj_set_hidden(s_ui.val_tile[i], !used);
        if (!used) {
            continue;
        }
        hmi_set_text(s_ui.val_name[i], st.values[i].name);
        hmi_set_text(s_ui.val_value[i], st.values[i].value[0] ? st.values[i].value : NONE);
        hmi_set_text(s_ui.val_unit[i], st.values[i].unit);
        lv_obj_set_hidden(s_ui.val_unit[i], !st.values[i].unit[0]);
        if (s_ui.stacked && i < HMI_MC_VALUES_1) { /* "P03 · max +0.06" as "P03" over "max +0.06" */
            char cap[sizeof(st.values[i].caption)];
            snprintf(cap, sizeof(cap), "%s", st.values[i].caption);
            char *dot = strstr(cap, " \xC2\xB7 ");
            if (dot != NULL) {
                *dot = '\n';
                memmove(dot + 1, dot + 4, strlen(dot + 4) + 1);
            }
            hmi_set_text(s_ui.val_caption[i], cap[0] ? cap : " ");
        } else {
            hmi_set_text(s_ui.val_caption[i], st.values[i].caption[0] ? st.values[i].caption : " ");
        }
        const uint8_t tone = st.values[i].tone;
        if (tone != s_ui.shown_tone[i]) {
            s_ui.shown_tone[i] = tone;
            lv_obj_set_style_text_color(s_ui.val_value[i], HMI_C(hmi_tone_color(tone)), 0);
            if (i < HMI_MC_VALUES_1) { /* the heights; the values of the second card show it in the text only */
                if (s_ui.pic_grid != NULL) {
                    lv_obj_invalidate(s_ui.pic_grid); /* the mark's line and dot take the new colour */
                }
                verdict_style(s_ui.val_tile[i], tone == HMI_MC_TONE_GOOD || tone == HMI_MC_TONE_BAD,
                              tone == HMI_MC_TONE_GOOD ? HMI_SUCCESS_BG : HMI_CRITICAL_BG);
            }
        }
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

    show_actions(&st);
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

/* A value of a values card, its lines stacked from the top left; `filled`: with a background. */
static lv_obj_t *tile_create(lv_obj_t *grid, int col, int row, bool filled)
{
    lv_obj_t *t = hmi_box(grid, LV_FLEX_FLOW_COLUMN, 0);
    lv_obj_set_grid_cell(t, LV_GRID_ALIGN_STRETCH, col, 1, LV_GRID_ALIGN_STRETCH, row, 1);
    lv_obj_set_style_pad_hor(t, filled ? 10 : 0, 0); /* without one, level with the card title */
    lv_obj_set_style_pad_ver(t, 6, 0);
    lv_obj_set_style_radius(t, 6, 0);
    if (filled) {
        verdict_style(t, false, 0);
    }
    lv_obj_set_flex_align(t, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    return t;
}

/* A card on the figures grid, with a title. */
static lv_obj_t *figure_card(lv_obj_t *grid, int col, int cols, const char *title, lv_obj_t **title_label)
{
    lv_obj_t *c = hmi_card(grid, 12, 12, 8);
    lv_obj_set_grid_cell(c, LV_GRID_ALIGN_STRETCH, col, cols, LV_GRID_ALIGN_STRETCH, 0, 1);
    lv_obj_t *l = hmi_label(c, title, HMI_FS_BODY, HMI_SEMIBOLD, HMI_TEXT);
    if (title_label) {
        *title_label = l;
    }
    return c;
}

/* The tiles' grid of a values card: two rows. */
static lv_obj_t *tile_grid(lv_obj_t *card, const int32_t *cols)
{
    static const int32_t rows[] = {LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_TEMPLATE_LAST};
    lv_obj_t *g = hmi_box(card, -1, 0);
    lv_obj_set_width(g, LV_PCT(100));
    lv_obj_set_flex_grow(g, 1);
    lv_obj_set_grid_dsc_array(g, cols, rows);
    lv_obj_set_style_pad_column(g, 8, 0);
    lv_obj_set_style_pad_row(g, 8, 0);
    return g;
}

static void kpi(lv_obj_t *grid, int i, const char *caption, uint32_t color)
{
    lv_obj_t *c = hmi_card(grid, 10, 12, 2);
    lv_obj_set_grid_cell(c, LV_GRID_ALIGN_STRETCH, i, 1, LV_GRID_ALIGN_STRETCH, 1, 1);
    hmi_label(c, caption, HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT_2);
    s_ui.kpi_value[i] = hmi_label(c, NONE, HMI_TITLE_PX, HMI_SEMIBOLD, color);
    s_ui.kpi_sub[i] = hmi_label(c, " ", HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT_2);
}

/* The name, then the value (larger) and the caption under it, at the left of a tile, or at its right
 * (`right`: the tiles right of the machine's picture, so the values frame it). */
static void tile_lines_stacked(lv_obj_t *tile, int i, bool right)
{
    const lv_flex_align_t side = right ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START;
    lv_obj_set_flex_align(tile, LV_FLEX_ALIGN_CENTER, side, side);
    s_ui.val_name[i] = hmi_label(tile, "", HMI_FS_HEAD, HMI_SEMIBOLD, HMI_TEXT);
    lv_obj_t *vr = hmi_box(tile, LV_FLEX_FLOW_ROW, 4);
    lv_obj_set_flex_align(vr, side, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    s_ui.val_value[i] = hmi_label(vr, "", HMI_TITLE_PX, HMI_SEMIBOLD, HMI_TEXT);
    s_ui.val_unit[i] = hmi_label(vr, "", HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT_2);
    lv_obj_set_style_pad_bottom(s_ui.val_unit[i], 4, 0);
    s_ui.val_caption[i] = hmi_label(tile, " ", HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT_2); /* two lines: refresh() */
    lv_obj_set_style_text_align(s_ui.val_caption[i], right ? LV_TEXT_ALIGN_RIGHT : LV_TEXT_ALIGN_LEFT, 0);
    s_ui.stacked = true;
}

/* Colour of a value's mark: the verdict's (green, red, accent while measured), else MARK_IDLE. */
static uint32_t mark_color(uint8_t tone)
{
    switch (tone) {
    case HMI_MC_TONE_GOOD: return HMI_SUCCESS;
    case HMI_MC_TONE_BAD: return HMI_CRITICAL;
    case HMI_MC_TONE_ACCENT: return HMI_ACCENT;
    default: return MARK_IDLE;
    }
}

/*
 * The measuring points on the machine's picture (hmi_machine_t.values_mark, user 2026-12-15): a dot
 * on each point and a leader line from its value's tile, both in the value's colour (mark_color),
 * drawn over the tiles and the picture once they are drawn. The line leaves the tile's side that
 * faces the picture, a fifth of the tile's height from its outer end (top for the upper tiles,
 * bottom for the lower ones), runs level, then turns at 45 degrees to the dot.
 */
static void marks_draw_cb(lv_event_t *e)
{
    const hmi_machine_t *mc = hmi_machine();
    if (mc == NULL || s_ui.pic == NULL) {
        return;
    }
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t pa;
    lv_obj_get_coords(s_ui.pic, &pa);
    lv_draw_line_dsc_t ld;
    lv_draw_line_dsc_init(&ld);
    ld.width = MARK_W;
    ld.round_start = 1;
    ld.round_end = 1;
    lv_draw_rect_dsc_t dd;
    lv_draw_rect_dsc_init(&dd);
    dd.radius = LV_RADIUS_CIRCLE;
    dd.bg_opa = LV_OPA_COVER;
    dd.border_color = HMI_C(HMI_WHITE);
    dd.border_width = MARK_EDGE;
    dd.border_opa = LV_OPA_COVER;
    for (int i = 0; i < HMI_MC_VALUES_1; i++) {
        const int16_t *m = mc->values_mark[i];
        if ((m[0] == 0 && m[1] == 0) || s_ui.val_tile[i] == NULL || lv_obj_is_hidden(s_ui.val_tile[i])) {
            continue;
        }
        const lv_color_t c = HMI_C(mark_color(s_ui.shown_tone[i]));
        const int32_t cx = pa.x1 + m[0], cy = pa.y1 + m[1];
        lv_area_t ta;
        lv_obj_get_coords(s_ui.val_tile[i], &ta);
        const bool left = ta.x2 < cx;
        const bool upper = (ta.y1 + ta.y2) / 2 < (pa.y1 + pa.y2) / 2;
        const int32_t sx = left ? ta.x2 : ta.x1;
        const int32_t sy = upper ? ta.y1 + lv_area_get_height(&ta) / 5 : ta.y2 - lv_area_get_height(&ta) / 5;
        /* the bend: 45 degrees from the dot, but not inside the tile */
        const int32_t dy = cy > sy ? cy - sy : sy - cy;
        int32_t bx = left ? cx - dy : cx + dy;
        if (left ? bx < sx + 8 : bx > sx - 8) {
            bx = left ? sx + 8 : sx - 8;
        }
        ld.color = c;
        ld.p1.x = sx;
        ld.p1.y = sy;
        ld.p2.x = bx;
        ld.p2.y = sy;
        lv_draw_line(layer, &ld);
        ld.p1.x = bx;
        ld.p2.x = cx; /* to the centre: the dot covers the end */
        ld.p2.y = cy;
        lv_draw_line(layer, &ld);
        dd.bg_color = c;
        const lv_area_t dot = {cx - MARK_R, cy - MARK_R, cx + MARK_R, cy + MARK_R};
        lv_draw_rect(layer, &dd, &dot);
    }
}

/*
 * The figures in cards of their own, on one grid of four columns so their edges line up (user,
 * 2026-12-04; one card for all of them was tried and not wanted):
 *   Last result | Heights: values 1-4, 2 x 2 | Spread: values 5, 6
 *   Total       | OK          | NG           | Cycle time
 * With the machine's picture (hmi_machine_t.values_image, user 2026-12-15: as large as possible) the
 * Heights card is wider (columns 9 : 20 : 20 : 9) and holds three columns: values 1 and 2 (top down),
 * the picture, values 4 and 3, so the values go round the picture like the points round the jig.
 */
static void figures(lv_obj_t *col)
{
    static const int32_t cols[] = {LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_TEMPLATE_LAST};
    static const int32_t cols_pic[] = {LV_GRID_FR(9), LV_GRID_FR(20), LV_GRID_FR(20), LV_GRID_FR(9), LV_GRID_TEMPLATE_LAST};
    static const int32_t rows[] = {LV_GRID_FR(1), KPI_H, LV_GRID_TEMPLATE_LAST};
    const hmi_machine_t *mc = hmi_machine();
    const lv_image_dsc_t *pic = mc ? (const lv_image_dsc_t *)mc->values_image : NULL;
    lv_obj_t *grid = hmi_box(col, -1, 0);
    lv_obj_set_width(grid, LV_PCT(100));
    lv_obj_set_flex_grow(grid, 1);
    lv_obj_set_grid_dsc_array(grid, pic ? cols_pic : cols, rows);
    lv_obj_set_style_pad_column(grid, 10, 0);
    lv_obj_set_style_pad_row(grid, 10, 0);

    lv_obj_t *c = figure_card(grid, 0, 1, "Last result", NULL);
    s_ui.res_box = hmi_box(c, LV_FLEX_FLOW_COLUMN, 4);
    lv_obj_set_width(s_ui.res_box, LV_PCT(100));
    lv_obj_set_flex_grow(s_ui.res_box, 1);
    lv_obj_set_style_pad_hor(s_ui.res_box, 2, 0);
    lv_obj_set_style_radius(s_ui.res_box, 6, 0);
    verdict_style(s_ui.res_box, false, 0);
    lv_obj_set_flex_align(s_ui.res_box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    s_ui.res_label = hmi_label(s_ui.res_box, NONE, HMI_FS_HUGE, HMI_SEMIBOLD, HMI_TEXT_2);
    s_ui.res_detail = hmi_label(s_ui.res_box, " ", HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT_2);
    lv_obj_set_width(s_ui.res_detail, LV_PCT(100));
    lv_obj_set_style_text_align(s_ui.res_detail, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_ui.res_detail, LV_LABEL_LONG_MODE_WRAP);

    static const int32_t cols1[] = {LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_TEMPLATE_LAST};
    static const int32_t cols1_pic[] = {LV_GRID_FR(1), LV_GRID_CONTENT, LV_GRID_FR(1), LV_GRID_TEMPLATE_LAST};
    static const int32_t cols2[] = {LV_GRID_FR(1), LV_GRID_TEMPLATE_LAST};
    lv_obj_t *grid1 = tile_grid(figure_card(grid, 1, 2, "Values", &s_ui.val_title), pic ? cols1_pic : cols1);
    if (pic) {
        lv_obj_t *im = lv_image_create(grid1);
        lv_image_set_src(im, pic);
        lv_obj_set_grid_cell(im, LV_GRID_ALIGN_CENTER, 1, 1, LV_GRID_ALIGN_CENTER, 0, 2);
        s_ui.pic = im;
        s_ui.pic_grid = grid1;
        lv_obj_add_event_cb(grid1, marks_draw_cb, LV_EVENT_DRAW_POST, NULL);
    }
    s_ui.val2_card = figure_card(grid, 3, 1, "", &s_ui.val2_title);
    lv_obj_t *grid2 = tile_grid(s_ui.val2_card, cols2);
    for (int i = 0; i < HMI_MC_VALUES; i++) {
        const bool first = i < HMI_MC_VALUES_1;
        /* with the picture: 1 at the top left, 2 under it, 3 at the bottom right, 4 over it */
        static const uint8_t pic_col[HMI_MC_VALUES_1] = {0, 0, 2, 2}, pic_row[HMI_MC_VALUES_1] = {0, 1, 1, 0};
        lv_obj_t *tile = !first ? tile_create(grid2, 0, i - HMI_MC_VALUES_1, false)
                         : pic  ? tile_create(grid1, pic_col[i], pic_row[i], true)
                                : tile_create(grid1, i % 2, i / 2, true);
        s_ui.val_tile[i] = tile;
        if (first && pic) {
            lv_obj_set_style_pad_hor(tile, 8, 0);
            tile_lines_stacked(tile, i, pic_col[i] != 0);
            continue;
        }
        /* Name as large as the value, at the left of its line (user, 2026-12-04) */
        lv_obj_t *vr = hmi_box(tile, LV_FLEX_FLOW_ROW, 4);
        lv_obj_set_width(vr, LV_PCT(100));
        lv_obj_set_flex_align(vr, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
        s_ui.val_name[i] = hmi_label(vr, "", HMI_FS_HEAD, HMI_SEMIBOLD, HMI_TEXT);
        lv_obj_set_flex_grow(s_ui.val_name[i], 1);
        s_ui.val_value[i] = hmi_label(vr, "", HMI_FS_HEAD, HMI_SEMIBOLD, HMI_TEXT);
        s_ui.val_unit[i] = hmi_label(vr, "", HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT_2);
        lv_obj_set_style_pad_bottom(s_ui.val_unit[i], 3, 0);
        s_ui.val_caption[i] = hmi_label(tile, " ", HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT_2);
    }

    kpi(grid, 0, "Total", HMI_TEXT);
    kpi(grid, 1, "OK", HMI_SUCCESS);
    kpi(grid, 2, "NG", HMI_CRITICAL);
    kpi(grid, 3, "Cycle time", HMI_TEXT);
    hmi_set_text(s_ui.kpi_sub[0], "Since reset");
    hmi_set_text(s_ui.kpi_sub[3], "Last cycle");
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

static void row_button(lv_obj_t *row, const char *text, lv_event_cb_t cb)
{
    lv_obj_t *b = hmi_filled_button(row, LV_PCT(100), BTN_W11, 8);
    w11_style(b, 0);
    lv_obj_set_flex_grow(b, 1);
    lv_obj_set_width(b, 0);
    hmi_label(b, text, HMI_FS_LARGE, HMI_REGULAR, HMI_TEXT);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
}

/* Start, Stop, ORG or Reset: icon over the word, and the state ("Running", ...) under it when it applies. */
static void action_button(lv_obj_t *row, int k, hmi_icon_t icon, const char *text, lv_event_cb_t cb)
{
    lv_obj_t *b = hmi_filled_button(row, LV_PCT(100), BTN_W11, 8); /* colours: show_actions() */
    lv_obj_set_flex_grow(b, 1);
    lv_obj_set_width(b, 0);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(b, 4, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    s_ui.act_btn[k] = b;
    s_ui.act_icon[k] = hmi_icon(b, icon, 26, HMI_WHITE);
    s_ui.act_label[k] = hmi_label(b, text, HMI_TITLE_PX, HMI_SEMIBOLD, HMI_WHITE);
    s_ui.act_sub[k] = hmi_label(b, " ", HMI_FS_SMALL, HMI_SEMIBOLD, HMI_WHITE);
}

/*
 * Right column: START and STOP side by side (a machine without a start from
 * the screen gets its start hint and Stop instead); ORG and Reset; Counters 0 at the bottom, as
 * level with the counter cards beside it. Start / Stop and ORG / Reset share the free height.
 */
static void build_right(lv_obj_t *col, const hmi_machine_t *mc)
{
    if (mc->screen_start) {
        lv_obj_t *run = grow_row(col, 120, 3);
        action_button(run, ACT_START, HMI_ICON_PLAY, "Start", on_start);
        action_button(run, ACT_STOP, HMI_ICON_STOP, "Stop", on_stop);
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
        action_button(row, ACT_ORG, HMI_ICON_HOME, "ORG", on_org);
    }
    action_button(row, ACT_RESET, HMI_ICON_RESET, "Reset", on_reset);

    row = hmi_box(col, LV_FLEX_FLOW_ROW, 8);
    lv_obj_set_size(row, LV_PCT(100), KPI_H); /* level with the counter cards */
    if (mc->master_text) {
        row_button(row, "Master", on_master);
    }
    row_button(row, "Counters 0", on_count_reset);
}
static void deleted_cb(lv_event_t *e)
{
    (void)e;
    if (s_ui.poll) {
        lv_timer_delete(s_ui.poll);
    }
    if (s_ui.cycle_poll) {
        lv_timer_delete(s_ui.cycle_poll);
    }
    memset(&s_ui, 0, sizeof(s_ui));
}

void hmi_page_main_mc_create(lv_obj_t *page)
{
    const hmi_machine_t *mc = hmi_machine();
    memset(&s_ui, 0, sizeof(s_ui));
    s_ui.shown_state = s_ui.shown_result = -1;
    memset(s_ui.shown_act, -1, sizeof(s_ui.shown_act));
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
    figures(left);

    lv_obj_t *right = hmi_box(body, LV_FLEX_FLOW_COLUMN, 10);
    lv_obj_set_size(right, RIGHT_W, LV_PCT(100));
    build_right(right, mc);

    refresh();
    s_ui.poll = lv_timer_create(poll_cb, POLL_MS, NULL);
    s_ui.cycle_poll = lv_timer_create(cycle_cb, CYCLE_MS, NULL);
}
