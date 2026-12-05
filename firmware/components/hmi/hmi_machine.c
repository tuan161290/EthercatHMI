/*
 * The machine an app registered (hmi_machine.h) and the helpers the pages share.
 */

#include <stdio.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_lvgl_port.h"
#include "hmi_internal.h"

static const hmi_machine_t *s_mc;

/*
 * The title bar's live reading (50 ms), the Main page (200 ms) and its cycle time (50 ms) each asked
 * the app for its whole status: 47 times a second on Main (simulator, 2026-12-05). One status serves
 * every caller for STATUS_CACHE_MS. All callers are LVGL timers or events (one task), and a command
 * drops it, so a mode change shows at once.
 */
#define STATUS_CACHE_MS 40
static EXT_RAM_BSS_ATTR hmi_mc_status_t s_status;
static uint32_t s_status_tick;
static bool s_status_ok;

const hmi_machine_t *hmi_machine(void)
{
    return s_mc;
}

uint32_t hmi_tone_color(uint8_t tone)
{
    switch (tone) {
    case HMI_MC_TONE_GOOD: return HMI_SUCCESS;
    case HMI_MC_TONE_BAD: return HMI_CRITICAL;
    case HMI_MC_TONE_ACCENT: return HMI_ACCENT;
    case HMI_MC_TONE_DIM: return HMI_TEXT_OFF;
    default: return HMI_TEXT;
    }
}

bool hmi_machine_status(hmi_mc_status_t *out)
{
    if (s_mc == NULL || s_mc->status == NULL) {
        memset(out, 0, sizeof(*out));
        return false;
    }
    if (!s_status_ok || lv_tick_elaps(s_status_tick) >= STATUS_CACHE_MS) {
        memset(&s_status, 0, sizeof(s_status));
        s_mc->status(&s_status);
        s_status_tick = lv_tick_get();
        s_status_ok = true;
    }
    *out = s_status;
    return true;
}

bool hmi_machine_command(hmi_mc_cmd_t cmd, char *why, size_t len)
{
    s_status_ok = false; /* the next status shows what the command changed */
    if (why && len) {
        why[0] = '\0';
    }
    if (s_mc == NULL || s_mc->command == NULL) {
        if (why && len) {
            snprintf(why, len, "No machine logic in this firmware.");
        }
        return false;
    }
    return s_mc->command(cmd, why, len);
}

bool hmi_machine_motion_ok(char *why, size_t len)
{
    hmi_mc_status_t st;
    if (!hmi_machine_status(&st)) {
        return true; /* no machine: the axes are free to move */
    }
    if (st.state == HMI_MC_RUNNING || st.state == HMI_MC_STOPPING) {
        snprintf(why, len, "A cycle is running. Stop it on the Main page first.");
        return false;
    }
    if (st.auto_mode) {
        snprintf(why, len, "The machine is in Auto. Switch to Manual in the title bar first.");
        return false;
    }
    return true;
}

void hmi_machine_register(const hmi_machine_t *m)
{
    if (!lvgl_port_lock(1000)) {
        s_mc = m;
        return;
    }
    s_mc = m;
    hmi_shell_reload();
    lvgl_port_unlock();
}
