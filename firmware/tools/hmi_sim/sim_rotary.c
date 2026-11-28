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

static const char *const s_point_names[4] = {"CHECK 1 / LOAD", "CHECK 2", "CHECK 3", "CHECK 4"};

static const hmi_io_ch_t s_in[16] = {
    {"P0000", "Start button 1"},    {"P0001", "Start button 2"},    {"P0002", "Stop (NC)"},
    {"P0003", "Reset"},             {"P0004", "E-stop OK (NC)"},    {"P0005", "Part present"},
    {"P0006", "Guard (NC)"}, {"P0007", "Probe up"},          {"P0008", "Probe down"},
    {"P0009", "Spare"},             {"P000A", "Spare"},             {"P000B", "Spare"},
    {"P000C", "Spare"},             {"P000D", "Spare"},             {"P000E", "Spare"},
    {"P000F", "Spare"},
};

static const hmi_io_ch_t s_out[16] = {
    {"P0020", "Lamp green"},  {"P0021", "Lamp yellow"}, {"P0022", "Lamp red"},
    {"P0023", "Buzzer"},            {"P0024", "OK lamp"},           {"P0025", "NG lamp"},
    {"P0026", "Start lamps"}, {"P0027", "Probe valve"}, {"P0028", "Result OK"},
    {"P0029", "Result NG"},         {"P002A", "Spare"},             {"P002B", "Spare"},
    {"P002C", "Spare"},             {"P002D", "Spare"},             {"P002E", "Spare"},
    {"P002F", "Spare"},
};

static void status_cb(hmi_mc_status_t *o)
{
    o->state = HMI_MC_READY;
    o->auto_mode = true;
    snprintf(o->step, sizeof(o->step), "Press both start buttons");
    o->cycle_ms = 6420;
    o->result = HMI_MC_RES_NG;
    snprintf(o->result_detail, sizeof(o->result_detail), "\xCE\x94H 0.0263 > 0.0200 mm");
    snprintf(o->values_title, sizeof(o->values_title), "Heights (mm)");
    static const char *const h[4] = {"12.3418", "12.3541", "12.3612", "12.3349"};
    o->n_values = 6;
    for (int i = 0; i < 4; i++) {
        snprintf(o->values[i].name, sizeof(o->values[i].name), "H%d \xC2\xB7 P%02d%s", i + 1, i + 1,
                 i == 2 ? " max" : i == 3 ? " min" : "");
        snprintf(o->values[i].value, sizeof(o->values[i].value), "%s", h[i]);
        o->values[i].tone = i >= 2 ? HMI_MC_TONE_BAD : HMI_MC_TONE_NORMAL;
    }
    snprintf(o->values[4].name, sizeof(o->values[4].name), "\xCE\x94H max \xE2\x88\x92 min");
    snprintf(o->values[4].value, sizeof(o->values[4].value), "0.0263");
    o->values[4].tone = HMI_MC_TONE_BAD;
    snprintf(o->values[5].name, sizeof(o->values[5].name), "Tolerance");
    snprintf(o->values[5].value, sizeof(o->values[5].value), "0.0200");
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
    *in = 0x0034;  /* Stop OK, E-stop OK, part present */
    *out = 0x0262; /* yellow, NG lamp, start lamps, result NG */
    return true;
}

static bool io_force_cb(bool on, uint32_t out, char *why, size_t len)
{
    (void)on;
    (void)out;
    snprintf(why, len, "Simulator");
    return false;
}

static const hmi_machine_t s_machine = {
    .status = status_cb,
    .command = command_cb,
    .screen_start = false,
    .start_hint = "Start: press both start buttons on the machine",
    .no_actuators = true,
    .no_homing = true,
    .teach_axis = "AX1",
    .teach_title = "AX1 \xC2\xB7 4 check positions",
    .n_points = 4,
    .point_names = s_point_names,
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
