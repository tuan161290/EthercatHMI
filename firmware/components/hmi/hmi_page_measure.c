/*
 * Settings > Measuring (no mockup, 2026-11-30): a registered machine's own numeric settings
 * (hmi_machine_t.params), one card per group (hmi_mc_param_t.group), edited with the keypad and
 * stored with Save through each setting's set(). The Settings tile shows only when the machine
 * has settings; its title and caption come from the machine (params_title, params_caption).
 *
 * Values not being edited are read again every POLL_MS, so a value the machine changes itself
 * (a master cycle storing new master heights, say) shows at once. get() may return NAN for "not
 * set", shown as a dash.
 */

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "esp_attr.h"
#include "hmi_internal.h"

#define POLL_MS   500
#define VALUE_W   150
#define MAX_CARDS 3
#define NONE      "\xE2\x80\x94" /* em dash */

static EXT_RAM_BSS_ATTR struct {
    lv_obj_t *unsaved;
    lv_obj_t *box[HMI_MC_PARAMS], *val[HMI_MC_PARAMS];
    double v[HMI_MC_PARAMS];
    bool changed[HMI_MC_PARAMS];
    lv_timer_t *poll;
    uint8_t n;
    bool dirty;
} s_ms;

static const hmi_mc_param_t *par(int i)
{
    const hmi_machine_t *mc = hmi_machine();
    return mc && mc->params && i < s_ms.n ? &mc->params[i] : NULL;
}

static void value_show(int i)
{
    const hmi_mc_param_t *p = par(i);
    if (p == NULL) {
        return;
    }
    char t[24];
    if (isnan(s_ms.v[i])) {
        snprintf(t, sizeof(t), NONE);
    } else {
        snprintf(t, sizeof(t), "%.*f", p->decimals, s_ms.v[i]);
    }
    hmi_set_text(s_ms.val[i], t);
    hmi_field_style(s_ms.box[i], s_ms.val[i], s_ms.changed[i] ? HMI_FIELD_CHANGED : HMI_FIELD_EDIT);
}

static void unsaved_show(void)
{
    hmi_show(s_ms.unsaved, s_ms.dirty);
}

static void set_cb(double value, void *user)
{
    const int i = (int)(intptr_t)user;
    if (s_ms.poll == NULL) {
        return; /* the page was left while the keypad was open */
    }
    if (isnan(s_ms.v[i]) || value != s_ms.v[i]) {
        s_ms.v[i] = value;
        s_ms.changed[i] = true;
        s_ms.dirty = true;
    }
    value_show(i);
    unsaved_show();
}

static void edit_cb(lv_event_t *e)
{
    const int i = (int)(intptr_t)lv_event_get_user_data(e);
    const hmi_mc_param_t *p = par(i);
    if (p) {
        const double start = isnan(s_ms.v[i]) ? (p->min > 0 ? p->min : 0) : s_ms.v[i];
        hmi_keypad(p->name, p->unit ? p->unit : "", start, p->min, p->max, p->decimals, set_cb, (void *)(intptr_t)i);
    }
}

static void save_cb(lv_event_t *e)
{
    (void)e;
    for (int i = 0; i < s_ms.n; i++) {
        const hmi_mc_param_t *p = par(i);
        if (s_ms.changed[i] && p && !p->set(s_ms.v[i])) {
            char t[96];
            snprintf(t, sizeof(t), "Saving \"%s\" failed: see the console log.", p->name);
            hmi_confirm("Not saved", t, "OK", false, NULL, NULL);
            return;
        }
    }
    s_ms.dirty = false;
    for (int i = 0; i < s_ms.n; i++) {
        const hmi_mc_param_t *p = par(i);
        s_ms.changed[i] = false;
        s_ms.v[i] = p ? p->get() : 0;
        value_show(i);
    }
    unsaved_show();
}

static void poll_cb(lv_timer_t *t)
{
    (void)t;
    for (int i = 0; i < s_ms.n; i++) {
        const hmi_mc_param_t *p = par(i);
        if (p && !s_ms.changed[i]) {
            const double v = p->get();
            if (!(isnan(v) && isnan(s_ms.v[i])) && v != s_ms.v[i]) {
                s_ms.v[i] = v;
                value_show(i);
            }
        }
    }
}

static void deleted_cb(lv_event_t *e)
{
    (void)e;
    if (s_ms.poll) {
        lv_timer_delete(s_ms.poll);
    }
    memset(&s_ms, 0, sizeof(s_ms));
}

static void row(lv_obj_t *list, int i)
{
    const hmi_mc_param_t *p = par(i);
    lv_obj_t *r = hmi_box(list, LV_FLEX_FLOW_ROW, 12);
    lv_obj_set_size(r, LV_PCT(100), HMI_ROW_H);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    hmi_divider_top(r);

    lv_obj_t *col = hmi_box(r, LV_FLEX_FLOW_COLUMN, 0);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_t *name = hmi_label(col, p->name, HMI_FS_BODY, HMI_REGULAR, HMI_TEXT);
    lv_obj_set_width(name, LV_PCT(100));
    lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
    char t[64];
    snprintf(t, sizeof(t), "Range %.*f \xE2\x80\x93 %.*f%s%s", p->decimals, p->min, p->decimals, p->max,
             p->unit && p->unit[0] ? " " : "", p->unit ? p->unit : "");
    hmi_label(col, t, HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT_2);

    s_ms.box[i] = hmi_control(r, VALUE_W, 40);
    lv_obj_set_flex_align(s_ms.box[i], LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(s_ms.box[i], 12, 0);
    lv_obj_set_style_pad_column(s_ms.box[i], 6, 0);
    s_ms.val[i] = hmi_label(s_ms.box[i], "", HMI_FS_LARGE, HMI_REGULAR, HMI_TEXT);
    hmi_label(s_ms.box[i], p->unit ? p->unit : "", HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT_2);
    lv_obj_add_event_cb(s_ms.box[i], edit_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    value_show(i);
}

bool hmi_measure_available(void)
{
    const hmi_machine_t *mc = hmi_machine();
    return mc && mc->params && mc->n_params > 0;
}

void hmi_measure_create(lv_obj_t *root, lv_obj_t *head)
{
    memset(&s_ms, 0, sizeof(s_ms));
    const hmi_machine_t *mc = hmi_machine();
    s_ms.n = hmi_measure_available() ? (mc->n_params < HMI_MC_PARAMS ? mc->n_params : HMI_MC_PARAMS) : 0;
    for (int i = 0; i < s_ms.n; i++) {
        s_ms.v[i] = mc->params[i].get();
    }

    hmi_spacer(head);
    s_ms.unsaved = hmi_unsaved_tag(head, "Unsaved changes");
    lv_obj_t *save = hmi_filled_button(head, 44, HMI_ACCENT, 4);
    lv_obj_set_width(save, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(save, 20, 0);
    hmi_icon(save, HMI_ICON_SAVE, HMI_ICON_BTN, HMI_WHITE);
    hmi_label(save, "Save", HMI_FS_BODY, HMI_SEMIBOLD, HMI_WHITE);
    lv_obj_add_event_cb(save, save_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *body = hmi_box(root, LV_FLEX_FLOW_ROW, 16);
    lv_obj_set_width(body, LV_PCT(100));
    lv_obj_set_flex_grow(body, 1);
    lv_obj_add_event_cb(body, deleted_cb, LV_EVENT_DELETE, NULL);

    /* One card per group, in the order the groups first appear; rows of a group in list order */
    const char *groups[MAX_CARDS] = {0};
    int n_groups = 0;
    for (int i = 0; i < s_ms.n; i++) {
        const char *g = mc->params[i].group ? mc->params[i].group : "";
        bool seen = false;
        for (int k = 0; k < n_groups; k++) {
            seen = seen || strcmp(groups[k], g) == 0;
        }
        if (!seen && n_groups < MAX_CARDS) {
            groups[n_groups++] = g;
        }
    }
    for (int k = 0; k < n_groups; k++) {
        lv_obj_t *c = hmi_card(body, 10, 16, 6);
        lv_obj_set_style_pad_bottom(c, 4, 0);
        lv_obj_set_size(c, 0, LV_PCT(100));
        lv_obj_set_flex_grow(c, 1);
        lv_obj_t *title = hmi_label(c, groups[k][0] ? groups[k] : "Settings", HMI_FS_BODY, HMI_SEMIBOLD, HMI_TEXT);
        lv_obj_set_height(title, 24);
        lv_obj_t *list = hmi_box(c, LV_FLEX_FLOW_COLUMN, 0);
        lv_obj_set_width(list, LV_PCT(100));
        lv_obj_set_flex_grow(list, 1);
        hmi_scroll_area(list);
        for (int i = 0; i < s_ms.n; i++) {
            const char *g = mc->params[i].group ? mc->params[i].group : "";
            /* a group past MAX_CARDS goes into the last card */
            int gk = n_groups - 1;
            for (int j = 0; j < n_groups; j++) {
                if (strcmp(groups[j], g) == 0) {
                    gk = j;
                    break;
                }
            }
            if (gk == k) {
                row(list, i);
            }
        }
    }
    if (n_groups == 0) {
        hmi_todo_card(root);
    }
    unsaved_show();
    s_ms.poll = lv_timer_create(poll_cb, POLL_MS, NULL);
}
