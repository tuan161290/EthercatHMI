/*
 * The rotary machine as the HMI sees it (hmi_machine.h): Main shows the cycle and its heights,
 * Teaching the four check positions of AX1, the IO monitor the PLC's IO list (rotary_io.h).
 */

#include "app_hmi.h"

#include <stdio.h>
#include <string.h>
#include "field.h"
#include "hmi_machine.h"
#include "rotary_io.h"
#include "seq.h"

static const char *const s_point_names[SEQ_POINTS] = {
    "CHECK 1 / LOAD", "CHECK 2", "CHECK 3", "CHECK 4",
};

/* docs/ROTARY_CYCLE_IO.md section 3 */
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

/*
 * 0.0001 mm to "12.35" / "-0.01": the screen shows two decimals, rounded half away from zero
 * (user, 2026-11-30). The cycle still measures and compares in 0.0001 mm, so a difference just
 * over the tolerance can show as equal to it (0.0204 > 0.0200 reads "0.02 > 0.02").
 */
static void mm_text(int32_t v, char *out, size_t len)
{
    const int32_t a = ((v < 0 ? -v : v) + 50) / 100; /* hundredths of a mm */
    snprintf(out, len, "%s%ld.%02ld", v < 0 && a ? "-" : "", (long)(a / 100), (long)(a % 100));
}

/* The gauge's current reading (amplifier `id`), refreshed by field.c every CONFIG_ROTARY_GAUGE_POLL_MS */
static void live_gauge(hmi_mc_value_t *v, uint8_t id)
{
    field_status_t f;
    field_read(&f);
    snprintf(v->name, sizeof(v->name), "Gauge %02u now", id);
    v->tone = HMI_MC_TONE_DIM;
    if (f.gauge_slot < 0 || !f.gauge_ok) {
        snprintf(v->value, sizeof(v->value), "No gauge");
        v->tone = HMI_MC_TONE_BAD;
        return;
    }
    if (id >= f.n_values) {
        snprintf(v->value, sizeof(v->value), "No ID %02u", id);
        v->tone = HMI_MC_TONE_BAD;
        return;
    }
    const dl_value_t d = f.values[id];
    switch (d.state) {
    case DL_VAL_OK:
        mm_text(d.value, v->value, sizeof(v->value));
        snprintf(v->unit, sizeof(v->unit), "mm");
        v->tone = HMI_MC_TONE_ACCENT;
        break;
    case DL_VAL_OVER: snprintf(v->value, sizeof(v->value), "Over range"); v->tone = HMI_MC_TONE_BAD; break;
    case DL_VAL_UNDER: snprintf(v->value, sizeof(v->value), "Under range"); v->tone = HMI_MC_TONE_BAD; break;
    case DL_VAL_ERROR: snprintf(v->value, sizeof(v->value), "Amp error"); v->tone = HMI_MC_TONE_BAD; break;
    case DL_VAL_INVALID: snprintf(v->value, sizeof(v->value), "------"); break;
    default: snprintf(v->value, sizeof(v->value), "?"); break;
    }
}

static void status_cb(hmi_mc_status_t *o)
{
    seq_status_t s;
    seq_read(&s);
    seq_cfg_t cfg;
    seq_cfg_get(&cfg);

    o->state = s.state; /* same order as hmi_mc_state_t */
    o->auto_mode = s.auto_mode;
    o->force = s.force;
    o->total = s.total;
    o->ok = s.ok;
    o->ng = s.ng;
    o->progress = s.progress;
    switch (s.state) {
    case SEQ_ST_RUNNING:
        if (s.org) {
            snprintf(o->step, sizeof(o->step), "ORG \xC2\xB7 %s", s.step);
        } else {
            snprintf(o->step, sizeof(o->step), "P%02u \xC2\xB7 %s", s.point + 1, s.step);
        }
        o->cycle_ms = s.elapsed_ms;
        break;
    case SEQ_ST_STOPPING:
        snprintf(o->step, sizeof(o->step), "%s", s.step);
        o->cycle_ms = s.elapsed_ms;
        break;
    case SEQ_ST_READY:
        snprintf(o->step, sizeof(o->step), "Press START or both start buttons");
        o->cycle_ms = s.cycle_ms;
        break;
    case SEQ_ST_ALARM:
        snprintf(o->step, sizeof(o->step), "Remove the cause, then press Reset here");
        strlcpy(o->note, s.alarm, sizeof(o->note));
        o->cycle_ms = s.cycle_ms;
        break;
    default:
        snprintf(o->step, sizeof(o->step), s.auto_mode ? "Waiting for" : "Manual mode \xC2\xB7 start disabled");
        if (s.auto_mode) {
            strlcpy(o->note, s.not_ready, sizeof(o->note));
        }
        o->cycle_ms = s.cycle_ms;
        break;
    }

    char a[16], b[16];
    switch (s.result) {
    case RIO_RESULT_OK:
    case RIO_RESULT_NG:
        o->result = s.result == RIO_RESULT_OK ? HMI_MC_RES_OK : HMI_MC_RES_NG;
        mm_text(s.diff, a, sizeof(a));
        mm_text(cfg.tol, b, sizeof(b));
        snprintf(o->result_detail, sizeof(o->result_detail), "\xCE\x94H %s %s %s mm", a,
                 s.result == RIO_RESULT_OK ? "\xE2\x89\xA4" : ">", b);
        break;
    case RIO_RESULT_ERROR:
        o->result = HMI_MC_RES_ERROR;
        snprintf(o->result_detail, sizeof(o->result_detail), "No result: see the alarm");
        break;
    case RIO_RESULT_ABORTED:
        o->result = HMI_MC_RES_ABORTED;
        snprintf(o->result_detail, sizeof(o->result_detail), "Stopped by the operator");
        break;
    case RIO_RESULT_RUNNING:
        o->result = HMI_MC_RES_NONE;
        snprintf(o->result_detail, sizeof(o->result_detail), "Measuring\xE2\x80\xA6");
        break;
    default:
        o->result = HMI_MC_RES_NONE;
        snprintf(o->result_detail, sizeof(o->result_detail), "No cycle yet");
        break;
    }

    /* Heights: the max and min of a finished cycle marked, the one being measured in accent */
    const bool done = s.result == RIO_RESULT_OK || s.result == RIO_RESULT_NG;
    int imax = -1, imin = -1;
    for (int i = 0; i < SEQ_POINTS; i++) {
        if (!s.h_valid[i]) {
            continue;
        }
        if (imax < 0 || s.h[i] > s.h[imax]) {
            imax = i;
        }
        if (imin < 0 || s.h[i] < s.h[imin]) {
            imin = i;
        }
    }
    snprintf(o->values_title, sizeof(o->values_title), "Heights (mm)");
    o->n_values = SEQ_POINTS + 2;
    for (int i = 0; i < SEQ_POINTS; i++) {
        hmi_mc_value_t *v = &o->values[i];
        snprintf(v->name, sizeof(v->name), "H%d \xC2\xB7 P%02d%s", i + 1, i + 1,
                 done && i == imax ? " max" : done && i == imin ? " min" : "");
        if (s.h_valid[i]) {
            mm_text(s.h[i], v->value, sizeof(v->value));
            v->tone = done && (i == imax || i == imin) ? (s.result == RIO_RESULT_NG ? HMI_MC_TONE_BAD : HMI_MC_TONE_ACCENT)
                                                        : HMI_MC_TONE_NORMAL;
        } else {
            v->value[0] = '\0';
            v->tone = s.state == SEQ_ST_RUNNING && s.point == i ? HMI_MC_TONE_ACCENT : HMI_MC_TONE_DIM;
        }
    }
    hmi_mc_value_t *d = &o->values[SEQ_POINTS];
    snprintf(d->name, sizeof(d->name), "\xCE\x94H max \xE2\x88\x92 min");
    if (done) {
        mm_text(s.diff, d->value, sizeof(d->value));
        d->tone = s.result == RIO_RESULT_OK ? HMI_MC_TONE_GOOD : HMI_MC_TONE_BAD;
    } else {
        d->tone = HMI_MC_TONE_DIM;
    }
    hmi_mc_value_t *t = &o->values[SEQ_POINTS + 1];
    snprintf(t->name, sizeof(t->name), "Tolerance");
    mm_text(cfg.tol, t->value, sizeof(t->value));
    t->tone = HMI_MC_TONE_NORMAL;

    live_gauge(&o->live, cfg.gauge_id);
}

static bool command_cb(hmi_mc_cmd_t cmd, char *why, size_t len)
{
    switch (cmd) {
    case HMI_MC_CMD_START: return seq_request(SEQ_REQ_START, why, len);
    case HMI_MC_CMD_STOP: return seq_request(SEQ_REQ_STOP, why, len);
    case HMI_MC_CMD_RESET: return seq_request(SEQ_REQ_RESET, why, len);
    case HMI_MC_CMD_AUTO: return seq_request(SEQ_REQ_AUTO, why, len);
    case HMI_MC_CMD_MANUAL: return seq_request(SEQ_REQ_MANUAL, why, len);
    case HMI_MC_CMD_COUNT_RESET: return seq_request(SEQ_REQ_COUNT_RESET, why, len);
    case HMI_MC_CMD_ORG: return seq_request(SEQ_REQ_ORG, why, len);
    }
    return false;
}

static bool io_read_cb(uint32_t *in, uint32_t *out, char *why, size_t len)
{
    seq_cfg_t cfg;
    seq_cfg_get(&cfg);
    if (cfg.flags & SEQ_F_NO_PLC) {
        snprintf(why, len, "PLC switched off (bench test: seq cfg plc off)");
        return false;
    }
    field_status_t f;
    field_read(&f);
    if (f.plc_slot < 0 || !f.plc_ok) {
        snprintf(why, len, "PLC not answering");
        return false;
    }
    *in = f.plc_regs[RIO_R_INPUTS];
    *out = f.plc_regs[RIO_R_OUT_ECHO];
    return true;
}

static bool io_force_cb(bool on, uint32_t out, char *why, size_t len)
{
    return seq_force_outputs(on, (uint16_t)out, why, len);
}

/* Settings > Time, under T02 "Dwell before reading": readings averaged per check position. */
static double samples_get(void)
{
    seq_cfg_t c;
    seq_cfg_get(&c);
    return c.samples;
}

static bool samples_set(double v)
{
    seq_cfg_t c;
    seq_cfg_get(&c);
    c.samples = (uint8_t)(v + 0.5);
    (void)seq_cfg_set(&c); /* in use at once; in OP the machine store may write it a little later */
    return true;
}

static const hmi_mc_param_t s_params[] = {
    {"Readings averaged", "", 1, 20, 0, samples_get, samples_set},
};

static const hmi_machine_t s_machine = {
    .status = status_cb,
    .command = command_cb,
    .screen_start = true, /* START on Main as well as the two buttons on the machine (user, 2026-11-30) */
    .start_hint = "Start: press both start buttons on the machine",
    .org_text = "AX1 switches on, homes with the drive's method (if homing is on) and goes back to "
                "P01 (load position). Nothing is measured.",
    .no_actuators = true,
    .no_homing = true,
    .teach_axis = "AX1",
    .teach_title = "AX1 \xC2\xB7 4 check positions",
    .n_points = SEQ_POINTS,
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

void app_hmi_start(void)
{
    hmi_machine_register(&s_machine);
}
