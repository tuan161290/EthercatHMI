/*
 * IO monitor of a machine with its own IO list (hmi_machine.h: n_in / n_out), for example a PLC
 * used as remote IO. Same look as the coupler view (hmi_page_io.c): an Inputs and an Outputs card,
 * each channel a lamp, its address and its name, two columns.
 *
 * Force mode: needs Manual with no cycle running (hmi_machine_motion_ok()) and is confirmed in a
 * dialog. Every output row then toggles its output through the machine's io_force(). It ends when
 * switched off or when the page is left; the machine then drives the outputs again.
 */

#include <stdio.h>
#include <string.h>
#include "hmi_internal.h"

#define POLL_MS   100
#define MAX_CH    32
#define ROW_H     44
#define FORCE_BG  0x9D5D00

typedef struct {
    lv_obj_t *row, *lamp, *addr, *name;
    int8_t state; /* last shown: -1 unknown */
} ch_t;

typedef struct {
    lv_obj_t *root;
    lv_timer_t *poll;
    lv_obj_t *force_sw, *banner, *out_card, *notice;
    ch_t in[MAX_CH], out[MAX_CH];
    int n_in, n_out;
    bool force, force_shown;
    uint32_t out_word; /* outputs as last read, or as forced */
} io_t;

static io_t *s_io; /* LVGL heap (PSRAM) */

static void row_style(ch_t *c, bool tappable)
{
    if (tappable) {
        lv_obj_add_style(c->row, &hmi_st_control, 0);
        lv_obj_add_style(c->row, &hmi_st_pressed, LV_STATE_PRESSED);
        lv_obj_set_clickable(c->row, true);
    } else {
        lv_obj_remove_style(c->row, &hmi_st_control, 0);
        lv_obj_remove_style(c->row, &hmi_st_pressed, LV_STATE_PRESSED);
        lv_obj_set_clickable(c->row, false);
        lv_obj_set_style_bg_color(c->row, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(c->row, 8, 0); /* black at 3 % */
        lv_obj_set_style_radius(c->row, 4, 0);
    }
}

static void ch_show(ch_t *c, int on)
{
    if (c->state == (int8_t)on) {
        return;
    }
    c->state = (int8_t)on;
    hmi_lamp_set(c->lamp, on > 0, HMI_SUCCESS);
    lv_obj_set_style_text_color(c->addr, HMI_C(on > 0 ? HMI_TEXT : HMI_TEXT_2), 0);
    lv_obj_set_style_text_color(c->name, HMI_C(on > 0 ? HMI_TEXT : HMI_TEXT_2), 0);
}

static void force_off(void)
{
    const hmi_machine_t *mc = hmi_machine();
    if (s_io && s_io->force && mc && mc->io_force) {
        (void)mc->io_force(false, 0, NULL, 0);
    }
    if (s_io) {
        s_io->force = false;
    }
}

static void out_clicked_cb(lv_event_t *e)
{
    const int i = (int)(intptr_t)lv_event_get_user_data(e);
    const hmi_machine_t *mc = hmi_machine();
    if (!s_io->force || mc == NULL || mc->io_force == NULL || i >= s_io->n_out) {
        return;
    }
    const uint32_t w = s_io->out_word ^ (1u << i);
    char why[96];
    if (mc->io_force(true, w, why, sizeof(why))) {
        s_io->out_word = w;
    } else {
        hmi_confirm("Output not switched", why, "OK", false, NULL, NULL);
    }
}

static void force_confirm_cb(bool ok, void *user)
{
    (void)user;
    const hmi_machine_t *mc = hmi_machine();
    if (!ok || s_io == NULL || s_io->root == NULL || mc == NULL || mc->io_force == NULL) {
        return;
    }
    char why[96];
    if (!hmi_machine_motion_ok(why, sizeof(why)) || !mc->io_force(true, s_io->out_word, why, sizeof(why))) {
        hmi_confirm("Force mode not available", why, "OK", false, NULL, NULL);
        return;
    }
    s_io->force = true;
}

static void force_cb(lv_event_t *e)
{
    (void)e;
    if (s_io->force) {
        force_off();
        return;
    }
    char why[96];
    const hmi_machine_t *mc = hmi_machine();
    if (mc->io_force == NULL) {
        hmi_confirm("Force mode not available", "This machine does not allow forcing its outputs.", "OK", false, NULL, NULL);
        return;
    }
    if (!hmi_machine_motion_ok(why, sizeof(why))) {
        hmi_confirm("Force mode not available", why, "OK", false, NULL, NULL);
        return;
    }
    hmi_confirm("Force outputs?",
                "Outputs follow this page until force mode is switched off or you leave the page; then the machine "
                "drives them again. Make sure nobody is inside the machine.",
                "Force outputs", true, force_confirm_cb, NULL);
}

static void force_show(void)
{
    if (s_io->force == s_io->force_shown) {
        return;
    }
    const bool on = s_io->force;
    s_io->force_shown = on;
    hmi_switch_set(s_io->force_sw, on);
    hmi_show(s_io->banner, on);
    lv_obj_set_style_border_width(s_io->out_card, on ? 2 : 1, 0);
    lv_obj_set_style_border_color(s_io->out_card, on ? HMI_C(FORCE_BG) : lv_color_black(), 0);
    lv_obj_set_style_border_opa(s_io->out_card, on ? LV_OPA_COVER : HMI_STROKE_OPA, 0);
    for (int i = 0; i < s_io->n_out; i++) {
        row_style(&s_io->out[i], on);
    }
}

static void update(void)
{
    const hmi_machine_t *mc = hmi_machine();
    uint32_t in = 0, out = 0;
    char why[96] = "";
    const bool ok = mc->io_read && mc->io_read(&in, &out, why, sizeof(why));
    hmi_mc_status_t st;
    if (s_io->force && hmi_machine_status(&st) && !st.force) {
        s_io->force = false; /* the machine ended it (for example a switch to Auto) */
    }
    if (!s_io->force) {
        s_io->out_word = out;
    }
    hmi_set_text(s_io->notice, ok ? " " : (why[0] ? why : "IO not available"));
    for (int i = 0; i < s_io->n_in; i++) {
        ch_show(&s_io->in[i], ok ? (int)((in >> i) & 1) : 0);
    }
    for (int i = 0; i < s_io->n_out; i++) {
        ch_show(&s_io->out[i], ok ? (int)((out >> i) & 1) : 0);
    }
    force_show();
}

static void poll_cb(lv_timer_t *t)
{
    (void)t;
    update();
}

static ch_t *ch_row(lv_obj_t *col, ch_t *c, const hmi_io_ch_t *def)
{
    c->row = hmi_box(col, LV_FLEX_FLOW_ROW, 8);
    lv_obj_set_size(c->row, LV_PCT(100), ROW_H);
    lv_obj_set_style_pad_hor(c->row, 8, 0);
    lv_obj_set_flex_align(c->row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    c->lamp = hmi_lamp(c->row);
    c->addr = hmi_label(c->row, def->addr ? def->addr : "", HMI_FS_SMALL, HMI_SEMIBOLD, HMI_TEXT_2);
    lv_obj_set_width(c->addr, 52);
    c->name = hmi_label(c->row, def->name ? def->name : "", HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT_2);
    lv_obj_set_flex_grow(c->name, 1);
    lv_label_set_long_mode(c->name, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_height(c->name, lv_font_get_line_height(hmi_font(HMI_FS_SMALL, HMI_REGULAR)));
    c->state = -1;
    row_style(c, false);
    return c;
}

static lv_obj_t *io_card(lv_obj_t *body, bool out, const hmi_machine_t *mc)
{
    const int n = out ? mc->n_out : mc->n_in;
    const hmi_io_ch_t *defs = out ? mc->out : mc->in;
    lv_obj_t *card = hmi_card(body, 12, 12, 10);
    lv_obj_set_height(card, LV_PCT(100));
    lv_obj_set_flex_grow(card, 1);
    lv_obj_set_width(card, 0);

    lv_obj_t *title = hmi_box(card, LV_FLEX_FLOW_ROW, 10);
    lv_obj_set_width(title, LV_PCT(100));
    lv_obj_set_flex_align(title, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    hmi_label(title, out ? "Outputs" : "Inputs", HMI_FS_BODY, HMI_SEMIBOLD, HMI_TEXT);
    char t[48];
    if (n > 0) {
        snprintf(t, sizeof(t), "%d %s \xC2\xB7 %s\xE2\x80\x93%s", n, out ? "DO" : "DI", defs[0].addr, defs[n - 1].addr);
    } else {
        snprintf(t, sizeof(t), "none");
    }
    hmi_label(title, t, HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT_2);

    lv_obj_t *list = hmi_box(card, LV_FLEX_FLOW_ROW, 10);
    hmi_scroll_area(list);
    lv_obj_set_width(list, LV_PCT(100));
    lv_obj_set_flex_grow(list, 1);
    const int rows = (n + 1) / 2;
    lv_obj_t *col[2];
    for (int k = 0; k < 2; k++) {
        col[k] = hmi_box(list, LV_FLEX_FLOW_COLUMN, 4);
        lv_obj_set_flex_grow(col[k], 1);
        lv_obj_set_width(col[k], 0);
    }
    for (int i = 0; i < n && i < MAX_CH; i++) {
        ch_t *c = out ? &s_io->out[i] : &s_io->in[i];
        ch_row(col[rows ? i / rows : 0], c, &defs[i]);
        if (out) {
            lv_obj_add_event_cb(c->row, out_clicked_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        }
    }
    if (out) {
        s_io->n_out = n < MAX_CH ? n : MAX_CH;
    } else {
        s_io->n_in = n < MAX_CH ? n : MAX_CH;
    }
    return card;
}

static void header(const hmi_machine_t *mc)
{
    lv_obj_t *row = hmi_page_header(s_io->root, "IO monitor", mc->io_source, HMI_TEXT_2);
    s_io->notice = hmi_label(row, " ", HMI_FS_BODY, HMI_SEMIBOLD, HMI_CAUTION);
    lv_obj_set_style_pad_top(s_io->notice, 6, 0);
    hmi_spacer(row);
    lv_obj_t *b = hmi_control(row, LV_SIZE_CONTENT, 44);
    lv_obj_set_style_pad_hor(b, 16, 0);
    lv_obj_set_style_pad_column(b, 14, 0);
    hmi_label(b, "Force mode", HMI_FS_BODY, HMI_REGULAR, HMI_TEXT);
    s_io->force_sw = hmi_switch(b, false);
    lv_obj_add_event_cb(b, force_cb, LV_EVENT_CLICKED, NULL);

    s_io->banner = hmi_box(s_io->root, LV_FLEX_FLOW_ROW, 10);
    lv_obj_set_size(s_io->banner, LV_PCT(100), 44);
    lv_obj_set_style_pad_hor(s_io->banner, 12, 0);
    lv_obj_set_style_radius(s_io->banner, 8, 0);
    lv_obj_set_style_bg_color(s_io->banner, HMI_C(HMI_CAUTION_BG), 0);
    lv_obj_set_style_bg_opa(s_io->banner, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_io->banner, 1, 0);
    lv_obj_set_style_border_color(s_io->banner, HMI_C(HMI_CAUTION), 0);
    lv_obj_set_style_border_opa(s_io->banner, LV_OPA_20, 0);
    lv_obj_set_flex_align(s_io->banner, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    hmi_icon(s_io->banner, HMI_ICON_WARNING, 20, HMI_CAUTION);
    hmi_label(s_io->banner, "Force active", HMI_FS_BODY, HMI_SEMIBOLD, HMI_TEXT);
    hmi_label(s_io->banner, "Outputs are driven from the HMI. Tap an output to switch it.", HMI_FS_BODY, HMI_REGULAR,
              HMI_TEXT);
    hmi_show(s_io->banner, false);
}

static void deleted_cb(lv_event_t *e)
{
    (void)e;
    if (s_io == NULL) {
        return;
    }
    if (s_io->poll) {
        lv_timer_delete(s_io->poll);
    }
    force_off(); /* leaving the page ends force mode */
    memset(s_io, 0, sizeof(*s_io));
}

void hmi_page_io_mc_create(lv_obj_t *page)
{
    const hmi_machine_t *mc = hmi_machine();
    if (s_io == NULL) {
        s_io = lv_malloc(sizeof(*s_io));
        LV_ASSERT_MALLOC(s_io);
    }
    memset(s_io, 0, sizeof(*s_io));
    s_io->root = hmi_box(page, LV_FLEX_FLOW_COLUMN, 12);
    lv_obj_set_size(s_io->root, LV_PCT(100), LV_PCT(100));
    lv_obj_add_event_cb(s_io->root, deleted_cb, LV_EVENT_DELETE, NULL);
    header(mc);

    lv_obj_t *body = hmi_box(s_io->root, LV_FLEX_FLOW_ROW, 16);
    lv_obj_set_width(body, LV_PCT(100));
    lv_obj_set_flex_grow(body, 1);
    io_card(body, false, mc);
    s_io->out_card = io_card(body, true, mc);
    update();
    s_io->poll = lv_timer_create(poll_cb, POLL_MS, NULL);
}
