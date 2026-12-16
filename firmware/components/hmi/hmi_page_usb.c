/*
 * Settings > USB disk (user, 2026-12-16; after WatchButtonInspect's Settings > Results and USB): a
 * registered machine's results on a USB flash disk (hmi_machine_t.disk_status ...).
 *   left:  Save to USB (switch, stored at once), the file written last, results written since
 *          start-up, waiting in memory and lost;
 *   right: the disk (state tag, free space or what to do), Eject, and Format for a disk that is not
 *          readable (asks first: it erases the disk).
 * Read again every POLL_MS; texts change only when they differ.
 */

#include <stdio.h>
#include <string.h>
#include "hmi_internal.h"

#define POLL_MS 500
#define ROW_H   64
#define BTN_W   132

static struct {
    lv_obj_t *save, *file, *written, *waiting, *waiting_sub, *lost;
    lv_obj_t *tag, *space, *eject, *format;
    lv_timer_t *poll;
} s_us;

static const hmi_machine_t *disk_mc(void)
{
    const hmi_machine_t *mc = hmi_machine();
    return mc && mc->disk_status ? mc : NULL;
}

bool hmi_usb_available(void)
{
    return disk_mc() != NULL;
}

static void update(void);

/* ---- Actions ---- */

static void save_cb(lv_event_t *e)
{
    (void)e;
    const hmi_machine_t *mc = disk_mc();
    if (mc == NULL || mc->disk_save == NULL) {
        return;
    }
    hmi_disk_status_t st;
    mc->disk_status(&st);
    if (!mc->disk_save(!st.save)) {
        hmi_confirm("Not saved", "The setting could not be stored: see the console log.", "OK", false, NULL, NULL);
    }
    update();
}

static void eject_cb(lv_event_t *e)
{
    (void)e;
    const hmi_machine_t *mc = disk_mc();
    if (mc && mc->disk_eject) {
        mc->disk_eject();
    }
}

static void format_confirm_cb(bool ok, void *user)
{
    (void)user;
    const hmi_machine_t *mc = disk_mc();
    if (ok && mc && mc->disk_format) {
        mc->disk_format();
    }
}

static void format_cb(lv_event_t *e)
{
    (void)e;
    hmi_confirm("Format the flash disk?",
                "It is not readable here (FAT32 is needed). Formatting erases everything on it, then the "
                "results are written to it.",
                "Format", true, format_confirm_cb, NULL);
}

/* ---- Layout ---- */

static lv_obj_t *row(lv_obj_t *card, bool divider)
{
    lv_obj_t *r = hmi_box(card, LV_FLEX_FLOW_ROW, 12);
    lv_obj_set_size(r, LV_PCT(100), ROW_H);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    if (divider) {
        hmi_divider_top(r);
    }
    return r;
}

/* Name with a small line under it, filling the row. @return the small line */
static lv_obj_t *two_lines(lv_obj_t *r, const char *name, const char *sub)
{
    lv_obj_t *c = hmi_box(r, LV_FLEX_FLOW_COLUMN, 2);
    lv_obj_set_width(c, 0);
    lv_obj_set_flex_grow(c, 1);
    hmi_label(c, name, HMI_FS_BODY, HMI_REGULAR, HMI_TEXT);
    lv_obj_t *s = hmi_label(c, sub, HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT_2);
    lv_obj_set_width(s, LV_PCT(100));
    lv_label_set_long_mode(s, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_height(s, lv_font_get_line_height(hmi_font(HMI_FS_SMALL, HMI_REGULAR)));
    return s;
}

/* A row with a name and a value at its right. @return the value */
static lv_obj_t *value_row(lv_obj_t *card, const char *name, const char *sub, lv_obj_t **sub_out)
{
    lv_obj_t *r = row(card, true);
    lv_obj_t *s = two_lines(r, name, sub);
    if (sub_out) {
        *sub_out = s;
    }
    return hmi_label(r, "", HMI_FS_LARGE, HMI_SEMIBOLD, HMI_TEXT);
}

static lv_obj_t *button(lv_obj_t *r, const char *text, lv_event_cb_t cb)
{
    lv_obj_t *b = hmi_control(r, BTN_W, HMI_TOUCH_H);
    hmi_label(b, text, HMI_FS_BODY, HMI_REGULAR, HMI_TEXT);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return b;
}

/* A button that cannot be used now: dimmed and not tappable */
static void enable(lv_obj_t *b, bool on)
{
    if (lv_obj_is_clickable(b) == on) {
        return;
    }
    lv_obj_set_clickable(b, on);
    lv_obj_set_style_opa(b, on ? LV_OPA_COVER : LV_OPA_40, 0);
}

static lv_obj_t *card(lv_obj_t *body, hmi_icon_t icon, const char *title, lv_obj_t **top_out)
{
    lv_obj_t *c = hmi_card(body, 10, 16, 0);
    lv_obj_set_style_pad_bottom(c, 12, 0);
    lv_obj_set_size(c, 0, LV_PCT(100));
    lv_obj_set_flex_grow(c, 1);
    lv_obj_t *top = hmi_box(c, LV_FLEX_FLOW_ROW, 10);
    lv_obj_set_size(top, LV_PCT(100), 44);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    hmi_icon(top, icon, 20, HMI_TEXT);
    hmi_label(top, title, HMI_FS_BODY, HMI_SEMIBOLD, HMI_TEXT);
    hmi_spacer(top);
    if (top_out) {
        *top_out = top;
    }
    return c;
}

/* ---- Update ---- */

static void count_show(lv_obj_t *l, uint32_t n, bool bad)
{
    char t[16];
    snprintf(t, sizeof(t), "%lu", (unsigned long)n);
    hmi_set_text(l, t);
    hmi_set_text_color(l, bad && n ? HMI_CRITICAL : HMI_TEXT);
}

static void update(void)
{
    const hmi_machine_t *mc = disk_mc();
    if (mc == NULL || s_us.save == NULL) {
        return;
    }
    hmi_disk_status_t st;
    mc->disk_status(&st);
    char t[96];
    hmi_switch_set(s_us.save, st.save);
    hmi_set_text(s_us.file, st.file[0] ? st.file : "Nothing written yet");
    count_show(s_us.written, st.written, false);
    count_show(s_us.waiting, st.waiting, true);
    count_show(s_us.lost, st.lost, true);
    hmi_set_text(s_us.waiting_sub, st.waiting ? "Written when a disk is ready; lost at power off"
                                              : "Written as soon as a disk is ready");

    if (st.state == HMI_DISK_OK && st.write_error) {
        hmi_tag_set(s_us.tag, "Write error", HMI_CRITICAL_BG, HMI_CRITICAL);
    } else if (st.state == HMI_DISK_OK) {
        hmi_tag_set(s_us.tag, "Ready", HMI_SUCCESS_BG, HMI_SUCCESS);
    } else if (st.state == HMI_DISK_BAD) {
        hmi_tag_set(s_us.tag, "Not FAT32", HMI_CRITICAL_BG, HMI_CRITICAL);
    } else if (st.state == HMI_DISK_FORMATTING) {
        hmi_tag_set(s_us.tag, "Formatting", HMI_CAUTION_BG, HMI_CAUTION);
    } else if (st.state == HMI_DISK_EJECTED) {
        hmi_tag_set(s_us.tag, "Ejected", HMI_WHITE, HMI_TEXT_2);
    } else {
        hmi_tag_set(s_us.tag, "No disk", st.save ? HMI_CAUTION_BG : HMI_WHITE, st.save ? HMI_CAUTION : HMI_TEXT_2);
    }
    uint32_t color = HMI_TEXT_2;
    if (st.state == HMI_DISK_OK && st.write_error) {
        snprintf(t, sizeof(t), "Writing failed: is it full or write protected?");
        color = HMI_CRITICAL;
    } else if (st.state == HMI_DISK_OK) {
        snprintf(t, sizeof(t), "%.1f GB free of %.1f GB", st.free_mb / 1024.0, st.total_mb / 1024.0);
    } else if (st.state == HMI_DISK_BAD) {
        snprintf(t, sizeof(t), "%s", st.format_failed ? "Format failed: try another disk"
                                                       : "Not readable: Format makes it FAT32");
        color = HMI_CRITICAL;
    } else if (st.state == HMI_DISK_FORMATTING) {
        snprintf(t, sizeof(t), "Formatting... do not pull it out");
    } else if (st.state == HMI_DISK_EJECTED) {
        snprintf(t, sizeof(t), "It can be pulled out now");
    } else {
        snprintf(t, sizeof(t), "Plug a FAT32 flash disk into a USB port");
    }
    hmi_set_text(s_us.space, t);
    hmi_set_text_color(s_us.space, color);
    enable(s_us.eject, st.state == HMI_DISK_OK && mc->disk_eject);
    enable(s_us.format, st.state == HMI_DISK_BAD && mc->disk_format); /* only a disk that is not readable */
}

static void poll_cb(lv_timer_t *t)
{
    (void)t;
    update();
}

static void deleted_cb(lv_event_t *e)
{
    (void)e;
    if (s_us.poll) {
        lv_timer_delete(s_us.poll);
    }
    memset(&s_us, 0, sizeof(s_us));
}

void hmi_usb_create(lv_obj_t *root, lv_obj_t *head)
{
    (void)head;
    memset(&s_us, 0, sizeof(s_us));
    const hmi_machine_t *mc = disk_mc();
    if (mc == NULL) {
        hmi_todo_card(root);
        return;
    }
    lv_obj_t *body = hmi_box(root, LV_FLEX_FLOW_ROW, 16);
    lv_obj_set_width(body, LV_PCT(100));
    lv_obj_set_flex_grow(body, 1);
    lv_obj_add_event_cb(body, deleted_cb, LV_EVENT_DELETE, NULL);

    /* Results */
    lv_obj_t *c = card(body, HMI_ICON_DOCUMENT, "Results", NULL);
    lv_obj_t *r = row(c, true);
    two_lines(r, "Save to USB", mc->disk_caption ? mc->disk_caption : "One line per result");
    lv_obj_set_clickable(r, true);
    lv_obj_add_event_cb(r, save_cb, LV_EVENT_CLICKED, NULL);
    s_us.save = hmi_switch(r, false);
    r = row(c, true);
    s_us.file = two_lines(r, "Last file", "");
    s_us.written = value_row(c, "Written", "Since start-up", NULL);
    s_us.waiting = value_row(c, "Waiting in memory", "", &s_us.waiting_sub);
    s_us.lost = value_row(c, "Lost", "More waited than fit in memory (500)", NULL);

    /* The disk */
    lv_obj_t *top;
    c = card(body, HMI_ICON_SAVE, "USB flash disk", &top);
    s_us.tag = hmi_tag(top, true);
    r = row(c, true);
    s_us.space = two_lines(r, "Space", "");
    r = row(c, true);
    two_lines(r, "Eject", "Before pulling it out");
    s_us.eject = button(r, "Eject", eject_cb);
    r = row(c, true);
    two_lines(r, "Format", "Only a disk that is not FAT32; erases it");
    s_us.format = button(r, "Format...", format_cb);
    hmi_spacer(c);
    lv_obj_t *note = hmi_label(c,
                               "Each result is written and its file closed at once, so the disk may also be pulled "
                               "out between two cycles. Without a disk the results wait in memory and are "
                               "written when one is plugged in.",
                               HMI_FS_SMALL, HMI_REGULAR, HMI_TEXT_2);
    lv_obj_set_width(note, LV_PCT(100));

    update();
    s_us.poll = lv_timer_create(poll_cb, POLL_MS, NULL);
}
