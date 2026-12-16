/*
 * The rotary machine as the HMI sees it (hmi_machine.h): Main shows the cycle and its heights,
 * Teaching the four check positions of AX1, the IO monitor the PLC's IO list (rotary_io.h).
 */

#include "app_hmi.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "board_lcd_res.h"
#include "field.h"
#include "hmi_machine.h"
#include "lvgl.h"
#include "results.h"
#include "rotary_io.h"
#include "seq.h"

/* P01-P04 the check positions, P05 the work (load) position (seq.h SEQ_WORK) */
static const char *const s_point_names[SEQ_WORK + 1] = {
    "CHECK 1", "CHECK 2", "CHECK 3", "CHECK 4", "WORK / LOAD",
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

/* snprintf for screen texts that may be cut to their field (no format-truncation warning) */
static void fit(char *out, size_t len, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void fit(char *out, size_t len, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(out, len, fmt, ap);
    va_end(ap);
}

/* As mm_text with the sign always shown: a difference to the master, "+0.01" / "-0.06" */
static void sdev_text(int32_t v, char *out, size_t len)
{
    char t[16];
    mm_text(v, t, sizeof(t));
    fit(out, len, "%s%s", t[0] == '-' ? "" : "+", t);
}

/* The gauge's current reading (amplifier `id`), refreshed by field.c every CONFIG_ROTARY_GAUGE_POLL_MS */
static void live_gauge(hmi_mc_value_t *v, uint8_t id)
{
    field_status_t f;
    field_read(&f);
    snprintf(v->name, sizeof(v->name), "Gauge %02u", id);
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
    o->at_origin = s.at_origin;
    o->total = s.total;
    o->ok = s.ok;
    o->ng = s.ng;
    o->progress = s.progress;
    switch (s.state) {
    case SEQ_ST_RUNNING:
        if (s.org) {
            snprintf(o->step, sizeof(o->step), "ORG \xC2\xB7 %s", s.step);
        } else if (s.master_run) {
            snprintf(o->step, sizeof(o->step), "Master \xC2\xB7 P%02u \xC2\xB7 %s", s.point + 1, s.step);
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
        snprintf(o->step, sizeof(o->step), "Press Start or both start buttons");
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

    seq_master_t m;
    seq_master_get(&m);
    bool m_on = false, m_same = true; /* some point checked; every point the same tolerance */
    for (int i = 0; i < SEQ_POINTS; i++) {
        m_on = m_on || m.dev[i] > 0;
        m_same = m_same && m.dev[i] == m.dev[0];
    }

    /* Each height minus the master's at its position: of the finished cycle as judged, else live */
    const bool done = s.result == RIO_RESULT_OK || s.result == RIO_RESULT_NG;
    bool m_show = false;
    uint8_t m_bad = 0;
    int32_t m_dev[SEQ_POINTS] = {0};
    if (done && s.m_used) {
        m_show = true;
        m_bad = s.m_bad;
        memcpy(m_dev, s.m_dev, sizeof(m_dev));
    } else if (!done && m_on && m.valid && !s.master_run && s.result != RIO_RESULT_MASTER) {
        m_show = true;
        for (int i = 0; i < SEQ_POINTS; i++) {
            m_dev[i] = s.h[i] - m.m[i];
            if (s.h_valid[i] && m.dev[i] > 0 && (m_dev[i] > m.dev[i] || m_dev[i] < -m.dev[i])) {
                m_bad |= (uint8_t)(1u << i);
            }
        }
    }

    char a[16], b[16];
    switch (s.result) {
    case RIO_RESULT_OK:
    case RIO_RESULT_NG: {
        o->result = s.result == RIO_RESULT_OK ? HMI_MC_RES_OK : HMI_MC_RES_NG;
        mm_text(s.diff, a, sizeof(a));
        mm_text(cfg.tol, b, sizeof(b));
        const bool dh_bad = s.diff > cfg.tol;
        int first = -1;
        for (int i = 0; i < SEQ_POINTS && first < 0; i++) {
            if ((s.m_bad >> i) & 1) {
                first = i;
            }
        }
        if (first >= 0 && dh_bad) {
            fit(o->result_detail, sizeof(o->result_detail), "\xCE\x94H %s > %s\nP%02d off master", a, b,
                     first + 1);
        } else if (first >= 0) {
            sdev_text(s.m_dev[first], a, sizeof(a));
            mm_text(m.dev[first], b, sizeof(b));
            fit(o->result_detail, sizeof(o->result_detail), "P%02d %s mm\nvs master \xC2\xB1%s", first + 1, a, b);
        } else {
            fit(o->result_detail, sizeof(o->result_detail), "\xCE\x94H %s %s %s", a, dh_bad ? ">" : "\xE2\x89\xA4",
                     b);
        }
        break;
    }
    case RIO_RESULT_MASTER:
        o->result = HMI_MC_RES_MASTER;
        snprintf(o->result_detail, sizeof(o->result_detail), "Stored as master M1-M4");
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
        snprintf(o->result_detail, sizeof(o->result_detail), s.master_run ? "Measuring the master\xE2\x80\xA6" : "Measuring\xE2\x80\xA6");
        break;
    default:
        o->result = HMI_MC_RES_NONE;
        snprintf(o->result_detail, sizeof(o->result_detail), "No cycle yet");
        break;
    }

    /* Heights: of a finished cycle each one good or bad (its background on Main; user, 2026-12-04), the
     * one being measured in accent; with the master check, the difference to the master under each */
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
    const bool dh_bad = done && s.diff > cfg.tol;
    if (s.master_run || s.result == RIO_RESULT_MASTER) {
        snprintf(o->values_title, sizeof(o->values_title), "Master heights (mm)");
    } else if (m_show && m_same) {
        mm_text(m.dev[0], b, sizeof(b));
        fit(o->values_title, sizeof(o->values_title), "Heights, vs master \xC2\xB1%s (mm)", b);
    } else { /* points with different master tolerances: Settings > Measuring lists them */
        snprintf(o->values_title, sizeof(o->values_title), m_show ? "Heights, vs master (mm)" : "Heights (mm)");
    }
    snprintf(o->values2_title, sizeof(o->values2_title), "Spread (mm)");
    o->n_values = SEQ_POINTS + 2;
    for (int i = 0; i < SEQ_POINTS; i++) {
        hmi_mc_value_t *v = &o->values[i];
        const char *tag = done && i == imax ? " max" : done && i == imin ? " min" : "";
        v->unit[0] = '\0';
        snprintf(v->name, sizeof(v->name), "%s%d", s.master_run || s.result == RIO_RESULT_MASTER ? "M" : "H", i + 1);
        if (m_show && s.h_valid[i]) { /* and the difference to the master: "P03 · max +0.06" */
            char dv[16];
            sdev_text(m_dev[i], dv, sizeof(dv));
            fit(v->caption, sizeof(v->caption), "P%02d \xC2\xB7%s %s", i + 1, tag, dv);
        } else {
            snprintf(v->caption, sizeof(v->caption), "P%02d%s%s", i + 1, tag[0] ? " \xC2\xB7" : "", tag);
        }
        if (s.h_valid[i]) {
            mm_text(s.h[i], v->value, sizeof(v->value));
            const bool bad = ((m_bad >> i) & 1) || (done && dh_bad && (i == imax || i == imin)) ||
                             ((cfg.flags & SEQ_F_LIMITS) && done && (s.h[i] < cfg.lim_lo || s.h[i] > cfg.lim_hi));
            v->tone = bad ? HMI_MC_TONE_BAD : done ? HMI_MC_TONE_GOOD : HMI_MC_TONE_NORMAL;
        } else {
            v->value[0] = '\0';
            v->tone = s.state == SEQ_ST_RUNNING && s.point == i ? HMI_MC_TONE_ACCENT : HMI_MC_TONE_DIM;
        }
    }
    hmi_mc_value_t *d = &o->values[SEQ_POINTS];
    snprintf(d->name, sizeof(d->name), "\xCE\x94H");
    snprintf(d->caption, sizeof(d->caption), "Max \xE2\x88\x92 min");
    if (done) {
        mm_text(s.diff, d->value, sizeof(d->value));
        d->tone = dh_bad ? HMI_MC_TONE_BAD : HMI_MC_TONE_GOOD;
    } else {
        d->tone = HMI_MC_TONE_DIM;
    }
    hmi_mc_value_t *t = &o->values[SEQ_POINTS + 1];
    snprintf(t->name, sizeof(t->name), "Tol.");
    snprintf(t->caption, sizeof(t->caption), "Limit of \xCE\x94H");
    mm_text(cfg.tol, t->value, sizeof(t->value));
    t->unit[0] = '\0';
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
    case HMI_MC_CMD_MASTER: return seq_request(SEQ_REQ_MASTER, why, len);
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

/* Settings > Measuring: readings averaged per check position (T02 "Dwell before reading" is on Time). */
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

/* Settings > Measuring. Lengths in mm on the screen, 0.0001 mm in the settings. */
static double tol_get(void)
{
    seq_cfg_t c;
    seq_cfg_get(&c);
    return c.tol / 10000.0;
}

static bool tol_set(double v)
{
    seq_cfg_t c;
    seq_cfg_get(&c);
    c.tol = (int32_t)(v * 10000.0 + 0.5);
    (void)seq_cfg_set(&c);
    return true;
}

/* Master tolerance of point i: largest allowed |Hi - Mi|, 0 = point not checked */
static double mtol_get(int i)
{
    seq_master_t m;
    seq_master_get(&m);
    return m.dev[i] / 10000.0;
}

static bool mtol_set(int i, double v)
{
    seq_master_t m;
    seq_master_get(&m);
    m.dev[i] = (int32_t)(v * 10000.0 + 0.5);
    (void)seq_master_set(&m);
    return true;
}

/* Master height Mi; NAN (a dash) while no master is stored. Typing one stores the master as it is. */
static double mval_get(int i)
{
    seq_master_t m;
    seq_master_get(&m);
    return m.valid ? m.m[i] / 10000.0 : NAN;
}

static bool mval_set(int i, double v)
{
    seq_master_t m;
    seq_master_get(&m);
    m.m[i] = (int32_t)(v * 10000.0 + (v < 0 ? -0.5 : 0.5));
    m.valid = 1;
    m.when = 0; /* typed in, not measured */
    (void)seq_master_set(&m);
    return true;
}

#define POINT_FUNCS(n)                                                                                       \
    static double mtol_get_##n(void) { return mtol_get(n); }                                                 \
    static bool mtol_set_##n(double v) { return mtol_set(n, v); }                                            \
    static double mval_get_##n(void) { return mval_get(n); }                                                 \
    static bool mval_set_##n(double v) { return mval_set(n, v); }
POINT_FUNCS(0)
POINT_FUNCS(1)
POINT_FUNCS(2)
POINT_FUNCS(3)

#define TOL "Tolerances"
#define MST "Master part"
static const hmi_mc_param_t s_params[] = {
    {"Tolerance \xCE\x94H (max \xE2\x88\x92 min)", "mm", 0, 9.999, 3, tol_get, tol_set, TOL},
    {"P01 vs master M1 \xC2\xB1 (0 = off)", "mm", 0, 9.999, 3, mtol_get_0, mtol_set_0, TOL},
    {"P02 vs master M2 \xC2\xB1 (0 = off)", "mm", 0, 9.999, 3, mtol_get_1, mtol_set_1, TOL},
    {"P03 vs master M3 \xC2\xB1 (0 = off)", "mm", 0, 9.999, 3, mtol_get_2, mtol_set_2, TOL},
    {"P04 vs master M4 \xC2\xB1 (0 = off)", "mm", 0, 9.999, 3, mtol_get_3, mtol_set_3, TOL},
    {"Readings averaged", "", 1, 20, 0, samples_get, samples_set, TOL},
    {"M1 \xC2\xB7 master height at P01", "mm", -199.9999, 199.9999, 4, mval_get_0, mval_set_0, MST},
    {"M2 \xC2\xB7 master height at P02", "mm", -199.9999, 199.9999, 4, mval_get_1, mval_set_1, MST},
    {"M3 \xC2\xB7 master height at P03", "mm", -199.9999, 199.9999, 4, mval_get_2, mval_set_2, MST},
    {"M4 \xC2\xB7 master height at P04", "mm", -199.9999, 199.9999, 4, mval_get_3, mval_set_3, MST},
};

/* The jig seen from above, between the heights on Main (user, 2026-12-15): images/jig.png ->
 * images/jig.bin (ARGB8888, white made transparent) by
 * `tools/img2argb.ps1 -Src apps/rotary/main/images/jig.png -Width 344`. Sized for the 1280-wide
 * HMI (Waveshare board); on a smaller screen the heights stay 2 x 2 without it. */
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

static const hmi_machine_t s_machine = {
    .status = status_cb,
    .command = command_cb,
    .screen_start = true, /* START on Main as well as the two buttons on the machine (user, 2026-11-30) */
    .start_hint = "Start: press both start buttons on the machine",
    .org_text = "AX1 switches on, homes on the home sensor (if homing is on), turns to the work "
                "position P05 and makes it position 0. A newly taught P05 takes P01-P04 along, so the "
                "check positions stay where they are on the jig. Nothing is measured.",
    .master_text = "Put the master part on the jig. AX1 measures P01-P04 as in a cycle and stores the "
                   "heights as the master M1-M4. Nothing is judged or counted. Each later cycle is NG "
                   "when a height differs from its master by more than that point's master "
                   "tolerance (Settings \xE2\x80\xBA Measuring).",
    .values_image = JIG_IMAGE,
    .disk_status = results_disk_status,
    .disk_save = results_save_set,
    .disk_eject = results_eject,
    .disk_format = results_format,
    .disk_caption = "One CSV line per cycle, one file per day",
    /* H1-H4 divide the orange ring of jig.bin into four equal arcs (user, 2026-12-15): at 135, 225, 315
     * and 45 degrees on the middle of the band. Circles fitted to the band's inner and outer edges
     * (0.8 px at most off): centre (165.49, 164.20), radius 138.30 and 150.07, middle 144.19. */
    .values_mark = {{64, 62}, {64, 266}, {267, 266}, {267, 62}},
    .no_actuators = true,
    .no_homing = true,
    .teach_axis = "AX1",
    .teach_title = "AX1 \xC2\xB7 checks + work",
    .n_points = SEQ_WORK + 1,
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

void app_hmi_start(void)
{
    hmi_machine_register(&s_machine);
}
