/*
 * Simulator stand-in for the rotary app's machine (apps/rotary/main/app_hmi.c), registered when
 * the simulator is built with that app's configuration (FW_APP=rotary): a finished NG cycle, the
 * PLC's IO list with a few bits on, and the four check positions of AX1.
 */

#include <stdio.h>
#include <string.h>
#include "board_lcd_res.h"
#include "hmi_machine.h"
#include "lvgl.h"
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

static bool s_auto = true;

extern int sim_status_calls;

static void status_cb(hmi_mc_status_t *o)
{
    sim_status_calls++;
    o->state = s_auto ? HMI_MC_READY : HMI_MC_NOT_READY;
    o->auto_mode = s_auto;
    o->at_origin = s_auto; /* so main and main_manual show both looks of ORG */
    snprintf(o->step, sizeof(o->step),
             s_auto ? "Press Start or both start buttons" : "Manual mode \xC2\xB7 start disabled");
    o->cycle_ms = 6420;
    o->result = HMI_MC_RES_NG;
    snprintf(o->result_detail, sizeof(o->result_detail), "P03 +0.06 mm\nvs master \xC2\xB1" "0.05");
    snprintf(o->values_title, sizeof(o->values_title), "Heights, vs master \xC2\xB1" "0.05 (mm)");
    snprintf(o->values2_title, sizeof(o->values2_title), "Spread (mm)");
    static const char *const h[4] = {"-15.41", "-15.40", "-15.36", "-15.41"};
    static const char *const dev[4] = {"+0.01", "+0.02", "+0.06", "-0.01"};
    o->n_values = 6;
    for (int i = 0; i < 4; i++) {
        snprintf(o->values[i].name, sizeof(o->values[i].name), "H%d", i + 1);
        snprintf(o->values[i].caption, sizeof(o->values[i].caption), "P%02d \xC2\xB7%s %s", i + 1,
                 i == 2 ? " max" : i == 0 ? " min" : "", dev[i]);
        snprintf(o->values[i].value, sizeof(o->values[i].value), "%s", h[i]);
        o->values[i].tone = i == 2 ? HMI_MC_TONE_BAD : HMI_MC_TONE_GOOD;
    }
    snprintf(o->values[4].name, sizeof(o->values[4].name), "\xCE\x94H");
    snprintf(o->values[4].caption, sizeof(o->values[4].caption), "Max \xE2\x88\x92 min");
    snprintf(o->values[4].value, sizeof(o->values[4].value), "0.02");
    o->values[4].tone = HMI_MC_TONE_GOOD;
    snprintf(o->values[5].name, sizeof(o->values[5].name), "Tol.");
    snprintf(o->values[5].caption, sizeof(o->values[5].caption), "Limit of \xCE\x94H");
    snprintf(o->values[5].value, sizeof(o->values[5].value), "0.03");
    snprintf(o->live.name, sizeof(o->live.name), "Gauge 00");
    snprintf(o->live.value, sizeof(o->live.value), "12.34");
    snprintf(o->live.unit, sizeof(o->live.unit), "mm");
    o->live.tone = HMI_MC_TONE_ACCENT;
    o->total = 412;
    o->ok = 405;
    o->ng = 7;
}

static bool command_cb(hmi_mc_cmd_t cmd, char *why, size_t len)
{
    if (cmd == HMI_MC_CMD_AUTO || cmd == HMI_MC_CMD_MANUAL) {
        s_auto = cmd == HMI_MC_CMD_AUTO;
        return true;
    }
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

/* Settings > Measuring stand-ins: one value per setting, kept in RAM */
static double s_par[10] = {0.03, 0.05, 0.05, 0.08, 0.05, 3, -15.4012, -15.3987, -15.3951, -15.4020};

#define PAR_FUNCS(n)                                                                                         \
    static double par_get_##n(void) { return s_par[n]; }                                                     \
    static bool par_set_##n(double v) { s_par[n] = v; return true; }
PAR_FUNCS(0)
PAR_FUNCS(1)
PAR_FUNCS(2)
PAR_FUNCS(3)
PAR_FUNCS(4)
PAR_FUNCS(5)
PAR_FUNCS(6)
PAR_FUNCS(7)
PAR_FUNCS(8)
PAR_FUNCS(9)

#define TOL "Tolerances"
#define MST "Master part"
static const hmi_mc_param_t s_params[] = {
    {"Tolerance \xCE\x94H (max \xE2\x88\x92 min)", "mm", 0, 9.999, 3, par_get_0, par_set_0, TOL},
    {"P01 vs master M1 \xC2\xB1 (0 = off)", "mm", 0, 9.999, 3, par_get_1, par_set_1, TOL},
    {"P02 vs master M2 \xC2\xB1 (0 = off)", "mm", 0, 9.999, 3, par_get_2, par_set_2, TOL},
    {"P03 vs master M3 \xC2\xB1 (0 = off)", "mm", 0, 9.999, 3, par_get_3, par_set_3, TOL},
    {"P04 vs master M4 \xC2\xB1 (0 = off)", "mm", 0, 9.999, 3, par_get_4, par_set_4, TOL},
    {"Readings averaged", "", 1, 20, 0, par_get_5, par_set_5, TOL},
    {"M1 \xC2\xB7 master height at P01", "mm", -199.9999, 199.9999, 4, par_get_6, par_set_6, MST},
    {"M2 \xC2\xB7 master height at P02", "mm", -199.9999, 199.9999, 4, par_get_7, par_set_7, MST},
    {"M3 \xC2\xB7 master height at P03", "mm", -199.9999, 199.9999, 4, par_get_8, par_set_8, MST},
    {"M4 \xC2\xB7 master height at P04", "mm", -199.9999, 199.9999, 4, par_get_9, par_set_9, MST},
};

/* The jig picture, as in apps/rotary/main/app_hmi.c (sim_build.py embeds images/jig.bin). */
#define JIG_W 344
#define JIG_H 330
extern const uint8_t jig_start[] asm("_binary_jig_bin_start");
#if BOARD_UI_H_RES >= 1280
static const lv_image_dsc_t s_jig = {
    .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_ARGB8888, .w = JIG_W, .h = JIG_H,
               .stride = JIG_W * 4},
    .data_size = JIG_W * JIG_H * 4,
    .data = jig_start,
};
#define JIG_IMAGE (&s_jig)
#else
#define JIG_IMAGE NULL
#endif

/* Settings > USB disk: a disk mounted, a few results written */
static bool s_disk_save = true;

static void disk_status_cb(hmi_disk_status_t *out)
{
    memset(out, 0, sizeof(*out));
    out->state = HMI_DISK_OK;
    out->save = s_disk_save;
    out->total_mb = 7629;
    out->free_mb = 7412;
    out->written = 37;
    snprintf(out->file, sizeof(out->file), "20261216_Rotary.csv");
}

static bool disk_save_cb(bool on)
{
    s_disk_save = on;
    return true;
}

static void disk_nop_cb(void)
{
}

static const hmi_machine_t s_machine = {
    .status = status_cb,
    .command = command_cb,
    .screen_start = true,
    .start_hint = "Start: press both start buttons on the machine",
    .org_text = "AX1 switches on, homes on the home sensor (if homing is on), turns to the work "
                "position P05 and makes it position 0. A newly taught P05 takes P01-P04 along, so the "
                "check positions stay where they are on the jig. Nothing is measured.",
    .master_text = "Put the master part on the jig. AX1 measures P01-P04 as in a cycle and stores the "
                   "heights as the master M1-M4. Nothing is judged or counted. Each later cycle is NG "
                   "when a height differs from its master by more than that point's master "
                   "tolerance (Settings \xE2\x80\xBA Measuring).",
    .values_image = JIG_IMAGE,
    .disk_status = disk_status_cb,
    .disk_save = disk_save_cb,
    .disk_eject = disk_nop_cb,
    .disk_format = disk_nop_cb,
    .disk_caption = "One CSV line per cycle, one file per day",
    /* H1-H4 divide the orange ring of jig.bin into four equal arcs (user, 2026-12-15): at 135, 225, 315
     * and 45 degrees on the middle of the band. Circles fitted to the band's inner and outer edges
     * (0.8 px at most off): centre (165.49, 164.20), radius 138.30 and 150.07, middle 144.19. */
    .values_mark = {{64, 62}, {64, 266}, {267, 266}, {267, 62}},
    .no_actuators = true,
    .no_homing = true,
    .teach_axis = "AX1",
    .teach_title = "AX1 \xC2\xB7 checks + work",
    .n_points = 5,
    .point_names = s_point_names,
    .teach_endless = true,
    .n_params = sizeof(s_params) / sizeof(s_params[0]),
    .params = s_params,
    .params_title = "Measuring",
    .params_caption = "Tolerances, master part, readings",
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
