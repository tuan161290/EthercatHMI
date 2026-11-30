/*
 * Simulator stand-in for the rotary app's machine (apps/rotary/main/app_hmi.c), registered when
 * the simulator is built with that app's configuration (FW_APP=rotary): a finished NG cycle, the
 * PLC's IO list with a few bits on, and the four check positions of AX1.
 */

#include <stdio.h>
#include <string.h>
#include "hmi_machine.h"
#include "sdkconfig.h"

#ifdef CONFIG_ROTARY_PLC_BAUD

static const char *const s_point_names[5] = {"CHECK 1", "CHECK 2", "CHECK 3", "CHECK 4", "WORK / LOAD"};

static const hmi_io_ch_t s_in[16] = {
    {"P0000", "EMG (NC)"}, {"P0001", "Start button 1"}, {"P0002", "Start button 2"},
    {"P0003", "Spare"},    {"P0004", "Spare"},          {"P0005", "Spare"},
    {"P0006", "Spare"},    {"P0007", "Spare"},          {"P0008", "Spare"},
    {"P0009", "Spare"},    {"P000A", "Spare"},          {"P000B", "Spare"},
    {"P000C", "Spare"},    {"P000D", "Spare"},          {"P000E", "Spare"},
    {"P000F", "Spare"},
};

static const hmi_io_ch_t s_out[16] = {
    {"P0020", "LED OK"}, {"P0021", "LED NG"}, {"P0022", "LED busy"},
    {"P0023", "Spare"},  {"P0024", "Spare"},  {"P0025", "Spare"},
    {"P0026", "Spare"},  {"P0027", "Spare"},  {"P0028", "LED start"},
    {"P0029", "Buzzer"}, {"P002A", "Spare"},  {"P002B", "Spare"},
    {"P002C", "Spare"},  {"P002D", "Spare"},  {"P002E", "Spare"},
    {"P002F", "Spare"},
};

static void status_cb(hmi_mc_status_t *o)
{
    o->state = HMI_MC_READY;
    o->auto_mode = true;
    snprintf(o->step, sizeof(o->step), "Press START or both start buttons");
    o->cycle_ms = 6420;
    o->result = HMI_MC_RES_NG;
    snprintf(o->result_detail, sizeof(o->result_detail), "P03 +0.06 mm vs master (\xC2\xB1" "0.05)");
    snprintf(o->values_title, sizeof(o->values_title), "Heights, vs master (mm)");
    static const char *const h[4] = {"-15.41", "-15.40", "-15.36", "-15.41"};
    static const char *const dev[4] = {"+0.01", "+0.02", "+0.06", "-0.01"};
    o->n_values = 6;
    for (int i = 0; i < 4; i++) {
        snprintf(o->values[i].name, sizeof(o->values[i].name), "H%d%s \xC2\xB7 %s", i + 1,
                 i == 2 ? " max" : i == 0 ? " min" : "", dev[i]);
        snprintf(o->values[i].value, sizeof(o->values[i].value), "%s", h[i]);
        o->values[i].tone = i == 2 ? HMI_MC_TONE_BAD : i == 0 ? HMI_MC_TONE_ACCENT : HMI_MC_TONE_NORMAL;
    }
    snprintf(o->values[4].name, sizeof(o->values[4].name), "\xCE\x94H max \xE2\x88\x92 min");
    snprintf(o->values[4].value, sizeof(o->values[4].value), "0.02");
    o->values[4].tone = HMI_MC_TONE_GOOD;
    snprintf(o->values[5].name, sizeof(o->values[5].name), "Tol. \xC2\xB7 master");
    snprintf(o->values[5].value, sizeof(o->values[5].value), "0.03");
    snprintf(o->values[5].unit, sizeof(o->values[5].unit), "\xC2\xB1" "0.05");
    snprintf(o->live.name, sizeof(o->live.name), "Gauge 00 now");
    snprintf(o->live.value, sizeof(o->live.value), "12.34");
    snprintf(o->live.unit, sizeof(o->live.unit), "mm");
    o->live.tone = HMI_MC_TONE_ACCENT;
    o->total = 412;
    o->ok = 405;
    o->ng = 7;
}

static bool command_cb(hmi_mc_cmd_t cmd, char *why, size_t len)
{
    (void)cmd;
    snprintf(why, len, "Simulator");
    return false;
}

static bool io_read_cb(uint32_t *in, uint32_t *out, char *why, size_t len)
{
    (void)why;
    (void)len;
    *in = 0x0001;  /* EMG released */
    *out = 0x0102; /* LED NG, LED start buttons */
    return true;
}

static bool io_force_cb(bool on, uint32_t out, char *why, size_t len)
{
    (void)on;
    (void)out;
    snprintf(why, len, "Simulator");
    return false;
}

static double s_par[3] = {3, 0.03, 0.05};

static double samples_get(void)
{
    return s_par[0];
}

static bool samples_set(double v)
{
    s_par[0] = v;
    return true;
}

static double tol_get(void)
{
    return s_par[1];
}

static bool tol_set(double v)
{
    s_par[1] = v;
    return true;
}

static double mdev_get(void)
{
    return s_par[2];
}

static bool mdev_set(double v)
{
    s_par[2] = v;
    return true;
}

static const hmi_mc_param_t s_params[] = {
    {"Readings averaged", "", 1, 20, 0, samples_get, samples_set},
    {"Tolerance (max \xE2\x88\x92 min)", "mm", 0, 9.999, 3, tol_get, tol_set},
    {"Master deviation \xC2\xB1 (0 = off)", "mm", 0, 9.999, 3, mdev_get, mdev_set},
};

static const hmi_machine_t s_machine = {
    .status = status_cb,
    .command = command_cb,
    .screen_start = true,
    .start_hint = "Start: press both start buttons on the machine",
    .org_text = "AX1 switches on, homes with the drive's method (if homing is on) and goes back to "
                "P05 (work position; P01 if P05 is not taught). Nothing is measured.",
    .master_text = "Put the master part on the jig. AX1 measures P01-P04 as in a cycle and stores the "
                   "heights as the master M1-M4. Nothing is judged or counted. Each later cycle is NG "
                   "when a height differs from its master by more than the master deviation "
                   "(Settings \xE2\x80\xBA Time).",
    .no_actuators = true,
    .no_homing = true,
    .teach_axis = "AX1",
    .teach_title = "AX1 \xC2\xB7 checks + work",
    .n_points = 5,
    .point_names = s_point_names,
    .teach_endless = true,
    .n_params = sizeof(s_params) / sizeof(s_params[0]),
    .params = s_params,
    .io_source = "PLC XBM-DN32S",
    .n_in = 16,
    .n_out = 16,
    .in = s_in,
    .out = s_out,
    .io_read = io_read_cb,
    .io_force = io_force_cb,
};

void sim_rotary_register(void)
{
    hmi_machine_register(&s_machine);
}

#else

void sim_rotary_register(void)
{
}

#endif
