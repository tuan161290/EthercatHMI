/*
 * The machine an app registered (hmi_machine.h) and the helpers the pages share.
 */

#include <stdio.h>
#include <string.h>
#include "esp_lvgl_port.h"
#include "hmi_internal.h"

static const hmi_machine_t *s_mc;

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
    memset(out, 0, sizeof(*out));
    if (s_mc == NULL || s_mc->status == NULL) {
        return false;
    }
    s_mc->status(out);
    return true;
}

bool hmi_machine_command(hmi_mc_cmd_t cmd, char *why, size_t len)
{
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
