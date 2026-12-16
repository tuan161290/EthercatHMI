/*
 * Machine sequence of the rotary app (seq.h).
 *
 * One task on core 0 runs every SEQ_PERIOD_MS: it reads the PLC inputs and the gauge (field.c)
 * and the axis status (ecat_axis.h), steps the state machine, and sets the PLC outputs.
 *
 * Timers (Settings > Time): T01 two-hand window, T02 dwell before reading, T03 move time-out,
 * T04 NG buzzer, T05 alarm buzzer, T06 PLC heartbeat time-out, T07 homing time-out,
 * T08 reading time-out.
 */

#include "seq.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "esp_attr.h"
#include "esp_console.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ecat_axis.h"
#include "ecat_busview.h"
#include "ecat_sdo_service.h"
#include "esp_heap_caps.h"
#include "field.h"
#include "hmi.h"
#include "results.h"
#include "machine_alarm.h"
#include "machine_clock.h"
#include "machine_params.h"
#include "machine_store.h"
#include "rotary_io.h"

static const char *TAG = "seq";

#define SEQ_PERIOD_MS   20
#define SEQ_PRIO        3
#define CFG_KEY         "rot_cfg"
#define CNT_KEY         "rot_cnt"
#define MST_KEY         "rot_mst"
#define CFG_VERSION     1
#define MST_VERSION     2       /* 1: one deviation for all points (taken over) */
/* Counters are saved after this many cycles, or an hour after the last save if a cycle was counted
 * since (user, 2026-12-13: fewer flash writes; up to 99 cycles may be lost at a power cut). */
#define CNT_SAVE_EVERY  100
#define CNT_SAVE_US     (3600LL * 1000000)
#define DEFAULT_UPR     10000u  /* units per revolution when the drive reports none (as hmi_axis.c) */
#define ENABLE_TIMEOUT_MS 3000
#define RECOVER_MS      1000
#define FAULT_RETRY_MS  2000
#define MOVE_MIN_MS     60      /* before a move can count as done (the status may still be the old one) */

enum { T_TWOHAND, T_SETTLE, T_MOVE, T_BUZZER, T_ALARM_BUZZ, T_PLC_HB, T_HOME, T_READ };

static const machine_timer_def_t s_timer_defs[MACHINE_TIMER_COUNT] = {
    { "Two-hand window", 100, 2000, 500 },
    { "Dwell before reading", 0, 10000, 300 },
    { "Move time-out", 500, 60000, 10000 },
    { "NG buzzer", 0, 10000, 2000 },
    { "Alarm buzzer", 0, 60000, 5000 },
    { "PLC heartbeat time-out", 200, 10000, 1000 },
    { "Homing time-out", 1000, 60000, 30000 },
    { "Reading time-out", 200, 10000, 2000 },
};

typedef enum {
    ST_IDLE,          /* NOT_READY or READY */
    ST_ENABLE,
    ST_HOME,          /* homing with the home sensor */
    ST_TO_REF,        /* to the work position, then ST_PRESET */
    ST_PRESET_WAIT,   /* until the actual position equals the target (the stepper settles a step late) */
    ST_PRESET,        /* homing method 35: the work position becomes 0 */
    ST_MOVE,
    ST_SETTLE,
    ST_READ,
    ST_RETURN,
    ST_STOP,          /* operator stop: decelerate */
    ST_ALARM,
} step_t;

static const char *const s_step_text[] = {
    [ST_IDLE] = "Idle",
    [ST_ENABLE] = "Servo on",
    [ST_HOME] = "Homing",
    [ST_TO_REF] = "Homing: to work position",
    [ST_PRESET_WAIT] = "Setting position 0",
    [ST_PRESET] = "Setting position 0",
    [ST_MOVE] = "Moving to check position",
    [ST_SETTLE] = "Settling",
    [ST_READ] = "Reading height",
    [ST_RETURN] = "To work position",
    [ST_STOP] = "Stopping",
    [ST_ALARM] = "Alarm",
};

typedef struct {
    uint16_t version;
    uint16_t reserved;
    uint32_t total, ok, ng;
} counters_t;

/* Console requests */
static volatile bool s_req_start, s_req_stop, s_req_reset, s_req_org, s_req_master;
static bool s_org; /* the running sequence is ORG: no measuring, no result, no counting */
static bool s_master_run; /* the running cycle measures the master part: stored, not judged */
static volatile int32_t s_force_out = -1; /* "seq out": output word while idle, -1 = off */
static volatile bool s_auto = true;       /* Auto: two-hand start; Manual: no start, HMI motion allowed */

static SemaphoreHandle_t s_lock;
static seq_cfg_t s_cfg;
static seq_master_t s_master;  /* under s_lock */
static EXT_RAM_BSS_ATTR seq_status_t s_pub;      /* what seq_read() returns */
static EXT_RAM_BSS_ATTR ecat_axes_status_t s_axes;
static EXT_RAM_BSS_ATTR field_status_t s_field;
static EXT_RAM_BSS_ATTR machine_points_t s_pts;

/* State of the task */
static step_t s_step;
static int64_t s_t_step;        /* when s_step was entered, us */
static int s_point;             /* 0..3 */
static int32_t s_target;        /* drive units of the move in progress */
static bool s_seen_moving;
static uint32_t s_enable_ms;    /* ST_ENABLE: next servo-on try, ms in the step */
static int s_axis = -1;         /* index into s_axes.axis[] */
static int64_t s_cycle_t0;
static uint32_t s_unsaved;      /* cycles since the counters were saved */
static int64_t s_cnt_saved_us;  /* when the counters were last saved (or start-up) */
static int64_t s_buzz_until;    /* NG buzzer */
static int64_t s_alarm_t;       /* when the alarm came, for the alarm buzzer */
static uint32_t s_read_seq;     /* field gauge_seq at the last sample */
static int s_read_n;
static int64_t s_read_sum;
static const char *s_alarm_code;
static char s_alarm_title[48], s_alarm_cause[96];
static bool s_estop_alarm;
static int64_t s_plc_back;      /* ST_ALARM: since when the PLC answers again, 0 = it does not */
static int64_t s_fault_reset_t; /* last automatic reset of a communication fault of the drive */

/* PLC heartbeat */
static uint16_t s_plc_hb;
static int64_t s_plc_hb_t;
static bool s_plc_hb_used;      /* D0001 was seen to change: the PLC runs a heartbeat */

/* Two-hand */
static bool s_th_armed;         /* both buttons were released since the last start */
static int64_t s_th_first;      /* first press of a try, 0 = none */

/* ------------------------------------------------------------------------------------------ */
/* Settings                                                                                    */
/* ------------------------------------------------------------------------------------------ */

static void cfg_defaults(seq_cfg_t *c)
{
    memset(c, 0, sizeof *c);
    c->version = CFG_VERSION;
    strlcpy(c->axis, "AX1", sizeof c->axis);
    c->tol = 200;           /* 0.0200 mm: a placeholder until the part's tolerance is known */
    c->lim_lo = -1999999;
    c->lim_hi = 1999999;
    c->samples = 3;
    c->gauge_id = 0;
    c->flags = SEQ_F_HOME;
}

void seq_cfg_get(seq_cfg_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_cfg;
    xSemaphoreGive(s_lock);
}

esp_err_t seq_cfg_set(const seq_cfg_t *cfg)
{
    seq_cfg_t c = *cfg;
    c.version = CFG_VERSION;
    c.axis[sizeof c.axis - 1] = '\0';
    c.samples = c.samples < 1 ? 1 : c.samples > 20 ? 20 : c.samples;
    c.gauge_id = c.gauge_id > 14 ? 14 : c.gauge_id;
    c.tol = c.tol < 0 ? 0 : c.tol;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cfg = c;
    xSemaphoreGive(s_lock);
    return machine_store_save(CFG_KEY, &c, sizeof c);
}

void seq_master_get(seq_master_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_master;
    xSemaphoreGive(s_lock);
}

esp_err_t seq_master_set(const seq_master_t *m)
{
    seq_master_t c = *m;
    c.version = MST_VERSION;
    c.valid = c.valid ? 1 : 0;
    for (int i = 0; i < SEQ_POINTS; i++) {
        c.dev[i] = c.dev[i] < 0 ? 0 : c.dev[i];
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_master = c;
    xSemaphoreGive(s_lock);
    return machine_store_save(MST_KEY, &c, sizeof c);
}

/* The master check is on: a master tolerance is set for at least one point. Without a stored master a cycle cannot start. */
static bool master_on(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool on = false;
    for (int i = 0; i < SEQ_POINTS; i++) {
        on = on || s_master.dev[i] > 0;
    }
    xSemaphoreGive(s_lock);
    return on;
}

static bool master_valid(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool v = s_master.valid;
    xSemaphoreGive(s_lock);
    return v;
}

static int64_t now_us(void);

static void counters_save(void)
{
    counters_t c = { .version = 1 };
    xSemaphoreTake(s_lock, portMAX_DELAY);
    c.total = s_pub.total;
    c.ok = s_pub.ok;
    c.ng = s_pub.ng;
    xSemaphoreGive(s_lock);
    if (machine_store_save(CNT_KEY, &c, sizeof c) == ESP_OK) {
        s_unsaved = 0;
        s_cnt_saved_us = now_us();
    }
}

/* ------------------------------------------------------------------------------------------ */
/* Helpers                                                                                     */
/* ------------------------------------------------------------------------------------------ */

static int64_t now_us(void)
{
    return esp_timer_get_time();
}

static uint32_t ms_in_step(void)
{
    return (uint32_t)((now_us() - s_t_step) / 1000);
}

static void go(step_t st)
{
    s_step = st;
    s_t_step = now_us();
}

static const ecat_axis_status_t *axis(void)
{
    return s_axis >= 0 ? &s_axes.axis[s_axis] : NULL;
}

static uint32_t upr(void)
{
    const ecat_axis_status_t *a = axis();
    return a && a->units_per_rev ? a->units_per_rev : DEFAULT_UPR;
}

static uint32_t sat_u32(double v)
{
    return v < 1.0 ? 1u : v > 2.0e9 ? 2000000000u : (uint32_t)(v + 0.5);
}

/* A command with the speed and ramps of Settings > Servo, as the HMI sends them (hmi_axis.c). */
static bool axis_cmd(uint8_t code, int32_t pos, uint8_t speed_pct)
{
    const ecat_axis_status_t *a = axis();
    if (a == NULL) {
        return false;
    }
    machine_axis_cfg_t cfg;
    machine_axis_get(a->name, &cfg);
    double rpm = cfg.jog_high_rpm * (speed_pct ? speed_pct : 100) / 100.0;
    rpm = rpm < 1.0 ? 1.0 : rpm > cfg.max_rpm ? cfg.max_rpm : rpm;
    const double max_units = cfg.max_rpm / 60.0 * (double)upr();
    const ecat_axis_cmd_t c = {
        .axis = (uint8_t)s_axis,
        .code = code,
        .position = pos,
        .velocity = sat_u32(rpm / 60.0 * (double)upr()),
        .accel = sat_u32(max_units * 1000.0 / cfg.acc_ms),
        .decel = sat_u32(max_units * 1000.0 / cfg.dec_ms),
    };
    return ecat_axis_command(&c);
}

static void axis_simple(uint8_t code)
{
    if (s_axis >= 0) {
        const ecat_axis_cmd_t c = { .axis = (uint8_t)s_axis, .code = code };
        (void)ecat_axis_command(&c);
    }
}

static void raise_alarm(const char *code, const char *title, const char *cause)
{
    if (s_alarm_code) {
        return; /* the first error stands */
    }
    s_alarm_code = code;
    s_alarm_t = now_us();
    strlcpy(s_alarm_title, title, sizeof s_alarm_title);
    strlcpy(s_alarm_cause, cause ? cause : "", sizeof s_alarm_cause);
    const machine_alarm_spec_t spec = {
        .code = code,
        .sev = MACHINE_ALARM_ERROR,
        .title = s_alarm_title,
        .source = "Sequence",
        .cause = s_alarm_cause,
        .remedy = "Remove the cause, then press Reset on the Main page.",
    };
    machine_alarm_update(&spec, true);
    ESP_LOGW(TAG, "alarm %s: %s (%s)", code, title, s_alarm_cause);
}

static void clear_alarm(void)
{
    if (s_alarm_code) {
        const machine_alarm_spec_t spec = { .code = s_alarm_code, .sev = MACHINE_ALARM_ERROR,
                                            .title = s_alarm_title, .source = "Sequence", .cause = s_alarm_cause };
        machine_alarm_update(&spec, false);
    }
    s_alarm_code = NULL;
    s_estop_alarm = false;
}

static void set_result(uint8_t r)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_pub.result = r;
    xSemaphoreGive(s_lock);
}

/* An error during a cycle: stop the axis, no result (ORG keeps the last cycle's result). */
static void fail(const char *code, const char *title, const char *cause, bool quick)
{
    raise_alarm(code, title, cause);
    s_plc_back = 0;
    axis_simple(quick ? ECAT_AXIS_QUICK_STOP : ECAT_AXIS_STOP);
    if (!s_org) {
        set_result(RIO_RESULT_ERROR); /* a master cycle stores nothing */
    }
    s_org = false;
    s_master_run = false;
    go(ST_ALARM);
}

static bool running(void)
{
    return s_step != ST_IDLE && s_step != ST_ALARM && s_step != ST_STOP;
}

/* ------------------------------------------------------------------------------------------ */
/* Readiness                                                                                   */
/* ------------------------------------------------------------------------------------------ */

static bool plc_alive(const seq_cfg_t *c)
{
    if (c->flags & SEQ_F_NO_PLC) {
        return true;
    }
    if (s_field.plc_slot < 0 || !s_field.plc_ok) {
        return false;
    }
    uint16_t hb = s_field.plc_regs[RIO_R_HEARTBEAT];
    int64_t t = now_us();
    const int64_t limit = (int64_t)machine_timer_ms(T_PLC_HB) * 1000;
    if (hb != s_plc_hb || s_plc_hb_t == 0) {
        s_plc_hb_used |= s_plc_hb_t != 0;
        s_plc_hb = hb;
        s_plc_hb_t = t;
    }
    if (!s_plc_hb_used) {
        /* No heartbeat in the PLC program: an answer within T06 is enough. */
        return t - s_field.plc_time_us <= limit;
    }
    return t - s_plc_hb_t <= limit;
}

static uint16_t inputs(const seq_cfg_t *c)
{
    if (c->flags & SEQ_F_NO_PLC) {
        /* Bench test: the E-stop reads released. */
        return RIO_IN_ESTOP_OK;
    }
    return s_field.plc_ok ? s_field.plc_regs[RIO_R_INPUTS] : 0;
}

/* @return NULL when a cycle may start, else why not */
static const char s_no_master[] = "No master: measure the master part";
static bool work_moved(void);

static const char *not_ready(const seq_cfg_t *c, uint16_t in, bool plc_ok)
{
    if (!s_auto) {
        return "Manual mode";
    }
    if (!plc_ok) {
        return "PLC not answering";
    }
    if (!(in & RIO_IN_ESTOP_OK)) {
        return "Emergency stop";
    }
    if (!s_axes.in_op) {
        return "EtherCAT not in OP";
    }
    const ecat_axis_status_t *a = axis();
    if (a == NULL) {
        return "Axis not found";
    }
    if (!a->available) {
        return "Axis not available";
    }
    if (s_field.gauge_slot < 0 || !s_field.gauge_ok) {
        return "Height gauge not answering";
    }
    if (c->gauge_id >= s_field.n_values) {
        return "Gauge amplifier ID not present";
    }
    if (s_pts.n_axes != 1 || s_pts.n_points < SEQ_POINTS) {
        return "Teach P01-P04 first";
    }
    if (work_moved()) {
        return "Work position P05 changed: press ORG";
    }
    if (master_on() && !master_valid()) {
        return s_no_master; /* the only reason a master cycle may still start */
    }
    return NULL;
}

/* ORG needs less than a cycle: no gauge and no teach points (without P01 it only homes). */
static const char *org_not_ready(const seq_cfg_t *c, uint16_t in, bool plc_ok)
{
    if (!plc_ok) {
        return "PLC not answering";
    }
    if (!(in & RIO_IN_ESTOP_OK)) {
        return "Emergency stop";
    }
    if (!s_axes.in_op) {
        return "EtherCAT not in OP";
    }
    const ecat_axis_status_t *a = axis();
    if (a == NULL) {
        return "Axis not found";
    }
    if (!a->available) {
        return "Axis not available";
    }
    return NULL;
}

static void find_axis(const seq_cfg_t *c)
{
    s_axis = -1;
    for (int i = 0; i < s_axes.n_axes; i++) {
        if (strcmp(s_axes.axis[i].name, c->axis) == 0) {
            s_axis = i;
            return;
        }
    }
}

/* ------------------------------------------------------------------------------------------ */
/* Two-hand start                                                                              */
/* ------------------------------------------------------------------------------------------ */

/*
 * Both buttons pressed within T01 of each other, after both were released. Holding one down
 * (tied down) or pressing them far apart never starts. Logic only, not a safety function: a
 * two-hand control that protects the operator needs a two-hand safety relay (ISO 13851).
 */
static bool two_hand(uint16_t in)
{
    const bool b1 = in & RIO_IN_START1, b2 = in & RIO_IN_START2;
    if (!b1 && !b2) {
        s_th_armed = true;
        s_th_first = 0;
        return false;
    }
    if (!s_th_armed) {
        return false;
    }
    int64_t t = now_us();
    if (s_th_first == 0) {
        s_th_first = t;
    }
    if (b1 && b2) {
        bool ok = t - s_th_first <= (int64_t)machine_timer_ms(T_TWOHAND) * 1000;
        s_th_armed = false;
        return ok;
    }
    if (t - s_th_first > (int64_t)machine_timer_ms(T_TWOHAND) * 1000) {
        s_th_armed = false; /* too late: release both and try again */
    }
    return false;
}

/* ------------------------------------------------------------------------------------------ */
/* Steps                                                                                       */
/* ------------------------------------------------------------------------------------------ */

static void rotary_setup(void);

static void start_cycle(bool master)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memset(s_pub.h_valid, 0, sizeof s_pub.h_valid);
    s_pub.diff = 0;
    s_pub.result = RIO_RESULT_RUNNING;
    s_pub.point = 0;
    s_pub.m_used = false;
    s_pub.m_bad = 0;
    xSemaphoreGive(s_lock);
    s_cycle_t0 = now_us();
    s_point = 0;
    s_buzz_until = 0;
    s_force_out = -1;
    s_org = false;
    s_master_run = master;
    s_req_stop = false; /* a Stop pressed while idle must not end this cycle */
    const ecat_axis_status_t *a = axis();
    if (a->error != ECAT_AXERR_NONE) {
        axis_simple(ECAT_AXIS_RESET); /* clear a stale error (for example a jog time-out) */
    }
    rotary_setup();
    ESP_LOGI(TAG, "%s start", master ? "master cycle" : "cycle");
    s_enable_ms = 0;
    go(ST_ENABLE);
}

/* ORG: servo on, homing (if set, also when already homed), to the work position (if taught). */
static void start_org(void)
{
    s_cycle_t0 = now_us();
    s_force_out = -1;
    s_org = true;
    s_master_run = false;
    s_req_stop = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_pub.point = 0;
    xSemaphoreGive(s_lock);
    const ecat_axis_status_t *a = axis();
    if (a->error != ECAT_AXERR_NONE) {
        axis_simple(ECAT_AXIS_RESET);
    }
    rotary_setup();
    ESP_LOGI(TAG, "ORG start");
    s_enable_ms = 0;
    go(ST_ENABLE);
}

static void org_done(void)
{
    s_org = false;
    ESP_LOGI(TAG, "ORG done in %lu ms", (unsigned long)((now_us() - s_cycle_t0) / 1000));
    go(ST_IDLE);
}

/* ------------------------------------------------------------------------------------------ */
/* Rotary jig: one direction only, the work position is position 0                             */
/* ------------------------------------------------------------------------------------------ */

/*
 * The jig is round, so every move goes the cycle's way round (user, 2026-11-30): from P04 to the
 * work position it turns on into the next turn instead of back. That needs the units of one jig turn,
 * known when the axis' Unit is deg with a Distance/Rev (Settings > Servo); otherwise moves stay
 * plain absolute ones.
 *
 * Position 0 is the work position P05 (user, 2026-11-30), so the position does not grow by a turn
 * per cycle and the teach points stay within one turn:
 *   - Reference (first cycle after start-up and every ORG, with home on): homing with the home
 *     sensor (method stored here, written to 0x6098 first), a move to the work position (`off`
 *     units from the sensor's origin), then homing method 35, which makes the actual position 0.
 *     The CL3B-EC ignores the home offset 0x607C, so 0 is the only position method 35 can set
 *     (docs/ROTARY_CYCLE_IO.md, tested 2026-11-30).
 *   - End of every cycle and ORG (user, 2026-11-30: reset the actual position once per cycle): the
 *     axis stands a whole number of turns from 0 and method 35 sets 0 again. The CL3B-EC is a
 *     closed-loop stepper whose position may flicker by one encoder step (9 units) at a standstill
 *     and reach the target a moment after the move is reported done (seen 2026-11-30); a preset on
 *     a flickered value would shift the origin by that step. So it waits until the position reads
 *     the target exactly for PRESET_STABLE cycles in a row, and skips this cycle's preset (no shift)
 *     if that does not happen within PRESET_WAIT_MS. To bound whatever could still add up, a cycle
 *     references again from the sensor every REHOME_CYCLES cycles (about 3 s), and past
 *     REHOME_TURNS when presets are off (`seq cfg preset off`) or keep being skipped.
 *     Without home (bench) the position may grow until R08 (about 59000 turns).
 *   - P05 taught anywhere but 0 (Teaching, `seq work`) means a new work position: no cycle until
 *     ORG, which presets 0 there and moves P01-P05 by the same amount, so the check positions keep
 *     their place on the jig. A P05 stored by older firmware is taken over the same way.
 */
#define WRK_KEY       "rot_wrk"
#define WRK_VERSION   1
#define PRESET_METHOD 35 /* CiA402: actual position becomes the home position, no motion */
#define REHOME_TURNS  1000
#define REHOME_CYCLES 1000 /* cycles between two references from the sensor (home on) */
#define PRESET_STABLE 5    /* cycles of SEQ_PERIOD_MS at the target exactly before a preset: 100 ms */

typedef struct {
    uint16_t version;
    int8_t method;  /* homing method of the home sensor, 0 = the drive's (0x6098 read at start-up) */
    uint8_t reserved;
    int32_t off;    /* drive units from the sensor's origin to the work position */
} work_ref_t;

static work_ref_t s_wrk;     /* under s_lock */
static int64_t s_turn;       /* drive units per jig turn, 0 = plain absolute moves */
static int s_fwd = 1;        /* +1 / -1: the way P01 -> P02 goes round */
static bool s_ref;           /* referenced (sensor, work position, preset) since the bus came up */
static uint32_t s_since_ref; /* cycles since that reference */
static bool s_m35;           /* 0x6098 may still hold method 35: write the sensor's method back */
static int32_t s_shift;      /* P05 of a new work position: P01-P05 move by -s_shift after the preset */
static enum { AFTER_REF, AFTER_ORG, AFTER_END } s_after;

/* One jig turn in drive units, or 0 when unknown (Unit not deg, or not a whole number of units). */
static int64_t jig_turn(const ecat_axis_status_t *a)
{
    if (a == NULL) {
        return 0;
    }
    machine_axis_cfg_t cfg;
    machine_axis_get(a->name, &cfg);
    if (cfg.unit != MACHINE_UNIT_DEG || cfg.dist_per_rev <= 0.0f) {
        return 0;
    }
    /* Every target is a teach point plus whole turns, never the last target plus a step, so
     * nothing adds up from cycle to cycle, as long as one turn is a whole number of drive units
     * (upr = Pulse/Rev; 360 deg per motor turn: exactly upr). A gear ratio that gives a fraction
     * would drift a little every turn: then the moves stay plain absolute ones. */
    const uint32_t u = a->units_per_rev ? a->units_per_rev : DEFAULT_UPR;
    const double exact = (double)u * 360.0 / cfg.dist_per_rev;
    const int64_t whole = (int64_t)(exact + 0.5);
    if (whole > 0 && (exact - (double)whole) < 1e-6 && ((double)whole - exact) < 1e-6) {
        return whole;
    }
    return 0;
}

static int64_t mod_turn(int64_t v)
{
    const int64_t r = v % s_turn;
    return r < 0 ? r + s_turn : r;
}

/* At the start of a cycle or ORG: the jig turn and the direction from the teach points. */
static void rotary_setup(void)
{
    s_turn = jig_turn(axis());
    s_fwd = 1;
    if (s_turn > 0 && s_pts.n_points >= 2) {
        int64_t d = mod_turn((int64_t)s_pts.pt[1].pos[0] - s_pts.pt[0].pos[0]);
        s_fwd = d > s_turn / 2 ? -1 : 1; /* the shorter way from P01 to P02 is the cycle's way */
    }
}

/* Drive target for teach point position `pos`: the nearest equivalent the cycle's way round. */
static bool target_of(int32_t pos, int32_t *out)
{
    const int64_t cur = axis()->position;
    if (s_turn <= 0) {
        *out = pos;
        return true;
    }
    int64_t d = s_fwd > 0 ? mod_turn((int64_t)pos - cur) : -mod_turn(cur - (int64_t)pos);
    const int64_t band = s_turn / 360; /* 1 degree: a point just behind is not a whole turn away */
    if (s_fwd > 0 && d > s_turn - band) {
        d -= s_turn;
    } else if (s_fwd < 0 && d < -(s_turn - band)) {
        d += s_turn;
    }
    const int64_t t = cur + d;
    if (t > INT32_MAX - 2 * s_turn || t < INT32_MIN + 2 * s_turn) {
        return false;
    }
    *out = (int32_t)t;
    return true;
}

/* The work position P05 is taught (else P01 is the work position and nothing is preset). */
static bool p05_taught(void)
{
    return s_pts.n_axes == 1 && s_pts.n_points > SEQ_WORK;
}

/* P05 is not 0: a new work position (or one from older firmware) waits for ORG. */
static bool work_moved(void)
{
    return p05_taught() && s_pts.pt[SEQ_WORK].pos[0] != 0;
}

static int8_t sensor_method(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int8_t m = s_wrk.method;
    xSemaphoreGive(s_lock);
    const ecat_axis_status_t *a = axis();
    if (m == 0 && a && a->home_method_valid && a->home_method != PRESET_METHOD) {
        m = a->home_method;
    }
    return m ? m : 19; /* 19: the CL3B-EC's setting on the machine (0x6098 read 2026-11-30) */
}

static void work_ref_save(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    work_ref_t w = s_wrk;
    xSemaphoreGive(s_lock);
    w.version = WRK_VERSION;
    (void)machine_store_save(WRK_KEY, &w, sizeof w);
}

/* Write 0x6098 (homing method) through the SDO worker and read it back. Blocks up to 1.5 s; only
 * called with the axis at a standstill. Writes the drive's RAM, never its EEPROM. */
static bool write_home_method(int8_t method)
{
    const ecat_axis_status_t *a = axis();
    if (a == NULL) {
        return false;
    }
    ecat_busview_t *bv = heap_caps_malloc(sizeof *bv, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (bv == NULL) {
        return false;
    }
    ecat_busview_read(bv);
    ecat_sdo_job_t job = { 0 };
    for (int i = 0; i < bv->bus.n_slaves; i++) {
        if (bv->bus.slave[i].position == a->slave) {
            job.slave = a->slave;
            job.vendor = bv->bus.slave[i].vendor;
            job.product = bv->bus.slave[i].product;
        }
    }
    heap_caps_free(bv);
    if (job.slave == 0) {
        return false;
    }
    job.n = 2;
    job.item[0] = (ecat_sdo_item_t){ .index = 0x6098, .sub = 0, .size = 1, .write = true, .value = method };
    job.item[1] = (ecat_sdo_item_t){ .index = 0x6098, .sub = 0, .size = 1, .is_signed = true };
    uint32_t ticket = 0;
    bool queued = false;
    for (int t = 0; t < 1500; t += 10) {
        if (!queued) {
            queued = ecat_sdo_submit(&job, &ticket); /* Settings > Servo may hold the worker */
        } else {
            const ecat_sdo_state_t st = ecat_sdo_poll(ticket, &job);
            if (st == ECAT_SDO_DONE) {
                const bool ok = job.item[0].ok && job.item[1].ok && job.item[1].value == method;
                if (!ok) {
                    ESP_LOGW(TAG, "0x6098 = %d not taken (abort 0x%08lx, read %ld)", method,
                             (unsigned long)job.item[0].abort, (long)job.item[1].value);
                }
                return ok;
            }
            if (st != ECAT_SDO_BUSY) {
                return false;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return false;
}

/* Move P01-P05 by -s_shift (into the frame of the new work position) and store the work position
 * relative to the home sensor. */
static void apply_shift(void)
{
    const int32_t sh = s_shift;
    s_shift = 0;
    if (sh == 0) {
        return;
    }
    for (int i = 0; i < s_pts.n_points; i++) {
        int64_t p = (int64_t)s_pts.pt[i].pos[0] - sh;
        s_pts.pt[i].pos[0] = (int32_t)(s_turn > 0 ? mod_turn(p) : p);
    }
    s_pts.pt[SEQ_WORK].pos[0] = 0;
    (void)machine_points_save(&s_pts);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_wrk.off += sh;
    if (s_turn > 0) {
        s_wrk.off = (int32_t)mod_turn(s_wrk.off);
    }
    const int32_t off = s_wrk.off;
    xSemaphoreGive(s_lock);
    work_ref_save();
    ESP_LOGI(TAG, "new work position: P01-P05 moved by %ld units; %ld units from the home sensor", (long)-sh,
             (long)off);
}

/* Homing method 35 at the actual position: it becomes 0. Then `after`. First the axis must stand
 * exactly on the target: the CL3B-EC reports the move done while its position may still be one step
 * (9 units) short, and reaches it a moment later (seen on the machine 2026-11-30). */
static int s_exact; /* cycles in a row at the target exactly */
#define PRESET_WAIT_MS 1000

static void start_preset(int after)
{
    s_after = after;
    s_exact = 0;
    go(ST_PRESET_WAIT);
}

static void do_preset(void)
{
    s_m35 = true;
    if (!write_home_method(PRESET_METHOD)) {
        fail("R04", "Homing failed", "Homing method 35 not accepted (0x6098)", false);
        return;
    }
    axis_simple(ECAT_AXIS_HOME);
    go(ST_PRESET);
}

/* Write the sensor's homing method back after a preset (or a preset cut short). */
static void restore_method(void)
{
    if (s_m35) {
        s_m35 = false; /* one try: harmless if it fails, every sensor homing writes its method first */
        if (!write_home_method(sensor_method())) {
            ESP_LOGW(TAG, "homing method not written back; the next homing writes it first");
        }
    }
}

/* Move to teach point `pt` and enter step `next` (ST_MOVE or ST_RETURN), or raise an alarm. */
static void move_to(int pt, step_t next)
{
    if (!target_of(s_pts.pt[pt].pos[0], &s_target)) {
        fail("R08", "Position range", "The axis position is near the end of its range: press ORG (homing on)", false);
        return;
    }
    s_seen_moving = false;
    if (axis_cmd(ECAT_AXIS_MOVE_ABS, s_target, s_pts.pt[pt].speed_pct)) {
        go(next);
    } else {
        fail("R02", "Axis command refused", "Command queue full", false);
    }
}

/* @return 1 done, 0 still moving, -1 failed (alarm raised) */
static int move_state(void)
{
    const ecat_axis_status_t *a = axis();
    if (a->job == ECAT_JOB_MOVING) {
        s_seen_moving = true;
    }
    uint32_t ms = ms_in_step();
    if (ms >= MOVE_MIN_MS && a->error != ECAT_AXERR_NONE) {
        fail("R02", "Axis error", ecat_axis_error_text(a->error), false);
        return -1;
    }
    if ((s_seen_moving || ms >= 2 * MOVE_MIN_MS) && !a->busy && a->job == ECAT_JOB_IDLE && a->target == s_target) {
        int32_t err = a->position - s_target;
        if (err < 0) {
            err = -err;
        }
        if ((uint32_t)err > upr() / 360u + 1u) {
            char t[64];
            snprintf(t, sizeof t, "Stopped %ld units from the target", (long)err);
            fail("R02", "Axis not at position", t, false);
            return -1;
        }
        return 1;
    }
    if (ms > machine_timer_ms(T_MOVE)) {
        fail("R03", "Move time-out", "The axis did not reach the position within T03", false);
        return -1;
    }
    return 0;
}

static void evaluate(void)
{
    int32_t hmin = 0, hmax = 0;
    bool in_limits = true;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < SEQ_POINTS; i++) {
        int32_t h = s_pub.h[i];
        if (i == 0 || h < hmin) {
            hmin = h;
        }
        if (i == 0 || h > hmax) {
            hmax = h;
        }
        if ((s_cfg.flags & SEQ_F_LIMITS) && (h < s_cfg.lim_lo || h > s_cfg.lim_hi)) {
            in_limits = false;
        }
    }
    const int32_t diff = hmax - hmin;
    /* Master: each height against the master part's height at the same position (user, 2026-11-30) */
    const seq_master_t m = s_master;
    uint8_t m_bad = 0;
    bool m_on = false;
    for (int i = 0; i < SEQ_POINTS; i++) {
        m_on = m_on || m.dev[i] > 0;
    }
    s_pub.m_used = m_on && m.valid;
    if (s_pub.m_used) {
        for (int i = 0; i < SEQ_POINTS; i++) {
            const int32_t d = s_pub.h[i] - m.m[i];
            s_pub.m_dev[i] = d;
            if (m.dev[i] > 0 && (d > m.dev[i] || d < -m.dev[i])) {
                m_bad |= (uint8_t)(1u << i);
            }
        }
    }
    s_pub.m_bad = m_bad;
    const bool ok = diff <= s_cfg.tol && in_limits && m_bad == 0;
    s_pub.diff = diff;
    s_pub.result = ok ? RIO_RESULT_OK : RIO_RESULT_NG;
    s_pub.cycle_ms = (uint32_t)((now_us() - s_cycle_t0) / 1000);
    s_pub.total++;
    if (ok) {
        s_pub.ok++;
    } else {
        s_pub.ng++;
    }
    xSemaphoreGive(s_lock);
    if (!ok) {
        s_buzz_until = now_us() + (int64_t)machine_timer_ms(T_BUZZER) * 1000;
    }
    ESP_LOGI(TAG, "cycle %s: max-min %ld.%04ld mm (tolerance %ld.%04ld)%s%s, %lu ms", ok ? "OK" : "NG",
             (long)(diff / 10000), (long)(diff % 10000), (long)(s_cfg.tol / 10000), (long)(s_cfg.tol % 10000),
             in_limits ? "" : ", a height outside the limits", m_bad ? ", off the master" : "",
             (unsigned long)s_pub.cycle_ms);
    if (++s_unsaved >= CNT_SAVE_EVERY) {
        counters_save();
    }
    results_cycle(); /* its line on the USB disk */
}

/* The end of a master cycle: its heights become M1..M4. No result OK/NG, nothing counted. */
static void store_master(void)
{
    seq_master_t m;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    m = s_master;
    for (int i = 0; i < SEQ_POINTS; i++) {
        m.m[i] = s_pub.h[i];
    }
    s_pub.diff = 0;
    s_pub.result = RIO_RESULT_MASTER;
    s_pub.cycle_ms = (uint32_t)((now_us() - s_cycle_t0) / 1000);
    xSemaphoreGive(s_lock);
    m.valid = 1;
    m.when = machine_clock_valid() ? (int64_t)time(NULL) : 0;
    (void)seq_master_set(&m); /* in use at once; in OP the machine store may write it a little later */
    s_master_run = false;
    ESP_LOGI(TAG, "master stored: %ld %ld %ld %ld (0.0001 mm)", (long)m.m[0], (long)m.m[1], (long)m.m[2],
             (long)m.m[3]);
    results_cycle(); /* the master heights on the USB disk too */
}

/* The work (load) position: P05 when taught, else P01 (user, 2026-11-30: after homing the jig must
 * go to its work position, a point of its own). */
static int work_point(void)
{
    return s_pts.n_points > SEQ_WORK ? SEQ_WORK : 0;
}

/* Referenced (or no homing): a cycle goes to its first check position, ORG to the work position
 * (or ends there when no point is taught). */
static void after_ref(void)
{
    if (!s_ref) {
        s_since_ref = 0;
    }
    s_ref = true;
    if (!s_org) {
        move_to(0, ST_MOVE);
    } else if (s_pts.n_axes == 1 && s_pts.n_points >= 1) {
        move_to(work_point(), ST_RETURN);
    } else {
        org_done();
    }
}

/* Homed on the sensor: on to the work position, `off` from the sensor's origin (plus a new P05),
 * and preset 0 there. Without P05 (work position P01) the sensor's origin stays 0. */
static void after_sensor(void)
{
    if (!p05_taught()) {
        after_ref();
        return;
    }
    s_shift = s_pts.pt[SEQ_WORK].pos[0];
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int64_t t = (int64_t)s_wrk.off + s_shift;
    xSemaphoreGive(s_lock);
    if (s_turn > 0) {
        t = mod_turn(t);
        t = t > s_turn / 2 ? t - s_turn : t; /* the nearest way from the sensor */
    }
    s_target = (int32_t)t;
    s_seen_moving = false;
    if (axis_cmd(ECAT_AXIS_MOVE_ABS, s_target, s_pts.pt[SEQ_WORK].speed_pct)) {
        go(ST_TO_REF);
    } else {
        fail("R02", "Axis command refused", "Command queue full", false);
    }
}

/* Position 0 set by method 35. */
static void after_preset(void)
{
    apply_shift();
    if (s_after == AFTER_REF) {
        after_ref();
    } else if (s_after == AFTER_ORG) {
        org_done();
    } else {
        go(ST_IDLE);
    }
}

/* At the work position at the end of a cycle or ORG: position 0 again (method 35), see "Rotary jig". */
static void end_return(int after)
{
    if (after == AFTER_END) {
        s_since_ref++;
    }
    if (!(s_cfg.flags & SEQ_F_NO_PRESET) && s_turn > 0 && p05_taught() && !work_moved() && s_target != 0 &&
        (int64_t)s_target % s_turn == 0) {
        start_preset(after);
        return;
    }
    s_after = after;
    after_preset();
}

/* Time to reference again from the sensor (with home on): many cycles or many turns since the last. */
static bool far_from_home(void)
{
    const ecat_axis_status_t *a = axis();
    const int64_t p = a ? a->position : 0;
    return s_since_ref >= REHOME_CYCLES || (s_turn > 0 && (p < 0 ? -p : p) > REHOME_TURNS * s_turn);
}

/* Referenced and at rest within 1 degree of the work position (whatever the whole turns). */
static bool at_origin(void)
{
    const ecat_axis_status_t *a = axis();
    if (!s_ref || a == NULL || !a->available || a->busy || a->job != ECAT_JOB_IDLE || s_pts.n_points == 0 || work_moved()) {
        return false;
    }
    int64_t d = (int64_t)a->position - s_pts.pt[work_point()].pos[0];
    if (s_turn > 0) {
        d = mod_turn(d);
        d = d > s_turn / 2 ? d - s_turn : d;
    }
    return (d < 0 ? -d : d) <= (int64_t)(upr() / 360u);
}

static void step(uint16_t in, bool plc_ok)
{
    const seq_cfg_t *c = &s_cfg;
    const ecat_axis_status_t *a = axis();

    /* Emergency stop and loss of the PLC or the axis end any motion. */
    if (running() || s_step == ST_STOP) {
        if (!(in & RIO_IN_ESTOP_OK)) {
            s_estop_alarm = true;
            fail("R01", "Emergency stop", "E-stop pressed during the cycle", true);
            return;
        }
        if (!plc_ok) {
            fail("R07", "PLC link lost", "No PLC heartbeat within T06", true);
            return;
        }
        if (a == NULL || !a->available || !s_axes.in_op) {
            fail("R02", "Axis lost", "The axis left OP", false);
            return;
        }
    }
    if (running()) {
        bool stop = s_req_stop;
        bool moving = s_step == ST_MOVE || s_step == ST_RETURN;
        if (moving && (c->flags & SEQ_F_HOLD) && !(c->flags & SEQ_F_NO_PLC) &&
            !((in & RIO_IN_START1) && (in & RIO_IN_START2))) {
            stop = true; /* a start button released while the axis turns */
        }
        if (stop) {
            s_req_stop = false;
            axis_simple(ECAT_AXIS_STOP);
            if (!s_org) {
                set_result(RIO_RESULT_ABORTED); /* a master cycle stores nothing */
            }
            ESP_LOGW(TAG, "%s stopped by the operator", s_org ? "ORG" : s_master_run ? "master cycle" : "cycle");
            s_org = false;
            s_master_run = false;
            go(ST_STOP);
            return;
        }
    }

    if (s_step != ST_IDLE) {
        /* A start, master or ORG request counts only while idle: one sent during an alarm must not
         * start the machine right after Reset. */
        s_req_start = s_req_master = s_req_org = false;
    }
    switch (s_step) {
    case ST_IDLE: {
        bool start = two_hand(in) && !(c->flags & SEQ_F_NO_PLC);
        if (s_req_start) {
            s_req_start = false;
            start = true;
        }
        if (start) {
            /* Light the screen, also when the start is refused: the operator sees the cycle or
             * the reason. Takes the LVGL lock; s_lock is not held here (status_cb takes it). */
            hmi_screen_wake();
            const char *why = not_ready(c, in, plc_ok);
            if (why) {
                ESP_LOGW(TAG, "start refused: %s", why);
            } else {
                start_cycle(false);
            }
        } else if (s_req_master) {
            s_req_master = false;
            hmi_screen_wake();
            const char *why = not_ready(c, in, plc_ok);
            if (why && why != s_no_master) {
                ESP_LOGW(TAG, "master cycle refused: %s", why);
            } else {
                start_cycle(true);
            }
        } else if (s_req_org) {
            s_req_org = false;
            const char *why = org_not_ready(c, in, plc_ok);
            if (why) {
                ESP_LOGW(TAG, "ORG refused: %s", why);
            } else {
                start_org();
            }
        }
        break;
    }
    case ST_ENABLE:
        if (a->enabled) {
            if ((c->flags & SEQ_F_HOME) && (s_org || !s_ref || far_from_home())) {
                /* Always write the sensor's method first: a preset cut short may have left 35. */
                if (!write_home_method(sensor_method())) {
                    fail("R04", "Homing failed", "Homing method not accepted (0x6098)", false);
                    break;
                }
                s_m35 = false;
                s_ref = false; /* until the preset at the work position (a stop in between: again) */
                axis_simple(ECAT_AXIS_HOME);
                go(ST_HOME);
            } else if (s_org && work_moved()) {
                /* No sensor homing (home off): preset 0 at the new P05 where it is now */
                s_shift = s_pts.pt[SEQ_WORK].pos[0];
                s_target = s_shift;
                if (s_turn > 0) { /* the nearest way to it */
                    int64_t d = mod_turn((int64_t)s_shift - a->position);
                    s_target = (int32_t)(a->position + (d > s_turn / 2 ? d - s_turn : d));
                }
                s_seen_moving = false;
                if (axis_cmd(ECAT_AXIS_MOVE_ABS, s_target, s_pts.pt[SEQ_WORK].speed_pct)) {
                    go(ST_TO_REF);
                } else {
                    fail("R02", "Axis command refused", "Command queue full", false);
                }
            } else {
                after_ref();
            }
        } else if (a->job == ECAT_JOB_IDLE && ms_in_step() >= s_enable_ms) {
            /* Until it is on, every 300 ms: a fault reset first (the CL3B-EC reports 0x821B after
             * power-on, and its reset takes longer than one try used to wait), else servo on. */
            axis_simple(a->cia_state == ECAT_CIA_FAULT ? ECAT_AXIS_RESET : ECAT_AXIS_ENABLE);
            s_enable_ms = ms_in_step() + 300;
        }
        if (s_step == ST_ENABLE && ms_in_step() > ENABLE_TIMEOUT_MS && !a->enabled) {
            fail("R02", "Servo on failed",
                 a->error != ECAT_AXERR_NONE ? ecat_axis_error_text(a->error) : "Not in Operation enabled within 3 s",
                 false);
        }
        break;
    case ST_HOME:
        if (ms_in_step() >= MOVE_MIN_MS && a->error != ECAT_AXERR_NONE) {
            fail("R04", "Homing failed", ecat_axis_error_text(a->error), false);
        } else if (ms_in_step() >= MOVE_MIN_MS && a->homed && a->job == ECAT_JOB_IDLE) {
            after_sensor();
        } else if (ms_in_step() > machine_timer_ms(T_HOME)) {
            axis_simple(ECAT_AXIS_STOP);
            fail("R04", "Homing failed", "Not homed within T07", false);
        }
        break;
    case ST_TO_REF:
        if (move_state() == 1) {
            start_preset(AFTER_REF);
        }
        break;
    case ST_PRESET_WAIT:
        s_exact = a->position == s_target ? s_exact + 1 : 0;
        if (s_exact >= PRESET_STABLE) {
            do_preset();
        } else if (ms_in_step() > PRESET_WAIT_MS) {
            ESP_LOGW(TAG, "standing %ld units from the work position at the preset", (long)(a->position - s_target));
            if (s_after == AFTER_REF) {
                /* After homing: preset anyway, off by a step at most (move_state checked the
                 * position); the sensor's repeatability is of that order too. */
                do_preset();
            } else {
                after_preset(); /* end of a cycle: no preset this time, so the origin cannot shift */
            }
        }
        break;
    case ST_PRESET:
        if (ms_in_step() >= MOVE_MIN_MS && a->error != ECAT_AXERR_NONE) {
            fail("R04", "Homing failed", ecat_axis_error_text(a->error), false);
        } else if (ms_in_step() >= MOVE_MIN_MS && a->homed && a->job == ECAT_JOB_IDLE) {
            restore_method();
            const int32_t p0 = a->position;
            if ((uint32_t)(p0 < 0 ? -p0 : p0) > upr() / 360u) { /* a step or two of flicker is normal */
                char t[64];
                snprintf(t, sizeof t, "Position %ld, not 0, after homing method 35", (long)p0);
                fail("R04", "Homing failed", t, false);
                break;
            }
            if (p0 != 0) {
                ESP_LOGI(TAG, "position %ld right after method 35 (encoder flicker)", (long)p0);
            }
            after_preset();
        } else if (ms_in_step() > machine_timer_ms(T_HOME)) {
            axis_simple(ECAT_AXIS_STOP);
            fail("R04", "Homing failed", "Method 35 not done within T07", false);
        }
        break;
    case ST_MOVE:
        if (move_state() == 1) {
            go(ST_SETTLE);
        }
        break;
    case ST_SETTLE:
        if (ms_in_step() >= machine_timer_ms(T_SETTLE)) {
            s_read_seq = s_field.gauge_seq; /* only readings taken from now on */
            s_read_n = 0;
            s_read_sum = 0;
            go(ST_READ);
        }
        break;
    case ST_READ:
        if (s_field.gauge_seq != s_read_seq) {
            s_read_seq = s_field.gauge_seq;
            const dl_value_t v = s_field.values[c->gauge_id];
            if (v.state != DL_VAL_OK) {
                char t[64];
                snprintf(t, sizeof t, "P%02d: %s", s_point + 1, dl_rs1a_value_text(v.state));
                fail("R05", "Height reading error", t, false);
                break;
            }
            s_read_sum += v.value;
            if (++s_read_n >= c->samples) {
                xSemaphoreTake(s_lock, portMAX_DELAY);
                s_pub.h[s_point] = (int32_t)(s_read_sum / s_read_n);
                s_pub.h_valid[s_point] = true;
                if (s_point + 1 < SEQ_POINTS) {
                    s_pub.point = (uint8_t)(s_point + 1);
                }
                xSemaphoreGive(s_lock);
                if (++s_point < SEQ_POINTS) {
                    move_to(s_point, ST_MOVE);
                } else {
                    move_to(work_point(), ST_RETURN);
                }
            }
        } else if (ms_in_step() > machine_timer_ms(T_READ)) {
            fail("R05", "Height reading error", "No new gauge reading within T08", false);
        }
        break;
    case ST_RETURN:
        if (move_state() == 1) {
            if (s_org) {
                end_return(AFTER_ORG);
            } else {
                if (s_master_run) {
                    store_master();
                } else {
                    evaluate();
                }
                end_return(AFTER_END);
            }
        }
        break;
    case ST_STOP:
        if (a == NULL || (!a->busy && a->job == ECAT_JOB_IDLE) || ms_in_step() > machine_timer_ms(T_MOVE)) {
            go(ST_IDLE);
        }
        break;
    case ST_ALARM: {
        /* No Reset button on the machine: Reset on the HMI's Main page (or console "seq reset"). */
        bool req = s_req_reset;
        s_req_reset = false;
        /* R07 ends by itself once the PLC has answered for RECOVER_MS with the E-stop released (user,
         * 2026-12-04). It only goes back to idle: a start still needs both buttons. The E-stop (R01)
         * keeps its deliberate reset, and of R02-R05, R08 nobody can tell that the cause is gone. */
        if (!plc_ok || !(in & RIO_IN_ESTOP_OK)) {
            s_plc_back = 0;
        } else if (s_plc_back == 0) {
            s_plc_back = now_us();
        } else if (s_alarm_code && strcmp(s_alarm_code, "R07") == 0 &&
                   now_us() - s_plc_back > (int64_t)RECOVER_MS * 1000) {
            req = true;
        }
        if (req) {
            if (s_estop_alarm && !(in & RIO_IN_ESTOP_OK)) {
                ESP_LOGW(TAG, "reset refused: E-stop still pressed");
            } else {
                clear_alarm();
                go(ST_IDLE);
            }
        }
        break;
    }
    }
}

/* Lamps and buzzer (rotary_io.h). */
static uint16_t outputs(bool ready)
{
    const int64_t t = now_us();
    const bool blink = (t / 500000) & 1;
    uint16_t o = 0;
    uint8_t result;
    if (s_force_out >= 0 && s_step == ST_IDLE) {
        return (uint16_t)s_force_out; /* output test from the console */
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    result = s_pub.result;
    xSemaphoreGive(s_lock);
    (void)ready;
    if (running() || s_step == ST_STOP) {
        o |= RIO_OUT_BUSY | RIO_OUT_START_LED; /* start lamps lit only while a cycle runs (user, 2026-11-30) */
    }
    if (s_step == ST_ALARM) {
        o |= blink ? RIO_OUT_BUSY : 0;
        if (blink && t - s_alarm_t < (int64_t)machine_timer_ms(T_ALARM_BUZZ) * 1000) {
            o |= RIO_OUT_BUZZER; /* beeping for T05, then quiet; BUSY keeps blinking until Reset */
        }
    }
    if (t < s_buzz_until) {
        o |= RIO_OUT_BUZZER;
    }
    if (s_step == ST_IDLE && result == RIO_RESULT_OK) {
        o |= RIO_OUT_OK_LAMP;
    }
    if (s_step == ST_IDLE && result == RIO_RESULT_NG) {
        o |= RIO_OUT_NG_LAMP;
    }
    return o;
}

/*
 * The drive latches a communication fault (0x81xx / 0x82xx, e.g. 0x821B after this board restarted)
 * although the bus runs again: reset it while idle, so its alarm goes away by itself (user,
 * 2026-12-04). The servo stays off. Any other drive fault waits for Reset.
 */
static void reset_comm_fault(void)
{
    const ecat_axis_status_t *a = axis();
    if (s_step != ST_IDLE || a == NULL || !s_axes.in_op || !s_axes.bus_ok || !a->available || a->busy ||
        a->job != ECAT_JOB_IDLE || a->cia_state != ECAT_CIA_FAULT) {
        return;
    }
    const uint16_t group = a->error_code & 0xFF00;
    if ((group == 0x8100 || group == 0x8200) && now_us() - s_fault_reset_t > (int64_t)FAULT_RETRY_MS * 1000) {
        s_fault_reset_t = now_us();
        ESP_LOGI(TAG, "drive fault 0x%04X (communication) reset", a->error_code);
        axis_simple(ECAT_AXIS_RESET);
    }
}

static void seq_task(void *arg)
{
    (void)arg;
    int64_t pts_loaded = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(SEQ_PERIOD_MS));
        seq_cfg_t c;
        seq_cfg_get(&c);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_cfg = c;
        xSemaphoreGive(s_lock);
        field_read(&s_field);
        ecat_axes_read(&s_axes);
        find_axis(&c);
        if (s_unsaved > 0 && now_us() - s_cnt_saved_us >= CNT_SAVE_US) {
            counters_save();
        }
        /* Teach points: while idle, once a second (Manual > Teaching may have changed them). */
        if (s_step == ST_IDLE && now_us() - pts_loaded > 1000000) {
            const char *names[1] = { c.axis };
            machine_points_load(names, 1, &s_pts);
            pts_loaded = now_us();
        }
        const ecat_axis_status_t *ax = axis();
        if (ax == NULL || !ax->homed) {
            s_ref = false; /* the bus came up again (or the drive lost its homing): reference again */
        }
        if (s_m35 && (s_step == ST_IDLE || s_step == ST_ALARM) && ax && ax->available && !ax->busy) {
            restore_method(); /* a preset cut short by a stop or an alarm */
        }
        reset_comm_fault();
        const bool plc_ok = plc_alive(&c);
        const uint16_t in = inputs(&c);
        step(in, plc_ok);

        const char *why = s_step == ST_IDLE ? not_ready(&c, in, plc_ok) : NULL;
        const uint16_t out = outputs(s_step == ST_IDLE && why == NULL);
        uint16_t w[RIO_W_COUNT] = { 0 };
        w[RIO_W_OUTPUTS] = out;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        w[RIO_W_RESULT] = s_pub.result;
        int32_t um = s_pub.diff / 10;
        w[RIO_W_MAXDIFF_UM] = (uint16_t)(int16_t)(um > 32767 ? 32767 : um < -32768 ? -32768 : um);
        w[RIO_W_CYCLES] = (uint16_t)s_pub.total;
        s_pub.state = s_step == ST_ALARM ? SEQ_ST_ALARM
                    : s_step == ST_STOP ? SEQ_ST_STOPPING
                    : s_step != ST_IDLE ? SEQ_ST_RUNNING
                    : why ? SEQ_ST_NOT_READY : SEQ_ST_READY;
        s_pub.step = s_step_text[s_step];
        strlcpy(s_pub.not_ready, why ? why : "", sizeof s_pub.not_ready);
        if (s_alarm_code) {
            snprintf(s_pub.alarm, sizeof s_pub.alarm, "%s %s: %s", s_alarm_code, s_alarm_title, s_alarm_cause);
        } else {
            s_pub.alarm[0] = '\0';
        }
        s_pub.inputs = in;
        s_pub.outputs = out;
        s_pub.outputs_echo = (c.flags & SEQ_F_NO_PLC) ? 0 : s_field.plc_regs[RIO_R_OUT_ECHO];
        s_pub.auto_mode = s_auto;
        s_pub.force = s_force_out >= 0 && s_step == ST_IDLE;
        s_pub.org = s_org;
        s_pub.at_origin = at_origin();
        s_pub.master_run = s_master_run;
        const char *org_why = s_step == ST_IDLE ? org_not_ready(&c, in, plc_ok) : "A cycle is running";
        if (s_step == ST_ALARM) {
            org_why = "Reset the alarm first";
        }
        strlcpy(s_pub.org_why, org_why ? org_why : "", sizeof s_pub.org_why);
        if (s_step != ST_IDLE && s_step != ST_ALARM) {
            /* 24 % per check position; within one, the steps after the move */
            static const uint8_t in_point[] = { [ST_MOVE] = 0, [ST_SETTLE] = 10, [ST_READ] = 16 };
            uint8_t p = 0;
            if (s_org) {
                p = s_step == ST_ENABLE ? 5 : s_step == ST_HOME ? 30 : s_step == ST_TO_REF ? 60 : s_step == ST_RETURN ? 90 : 80;
            } else if (s_step == ST_RETURN) {
                p = 96;
            } else if ((s_step == ST_PRESET || s_step == ST_PRESET_WAIT) && s_after == AFTER_END) {
                p = 99;
            } else if (s_step >= ST_MOVE && s_step <= ST_READ) {
                p = (uint8_t)(s_point * 24 + in_point[s_step]);
            }
            s_pub.progress = p;
            s_pub.elapsed_ms = (uint32_t)((now_us() - s_cycle_t0) / 1000);
        } else {
            s_pub.progress = 0;
            s_pub.elapsed_ms = 0;
        }
        xSemaphoreGive(s_lock);
        field_plc_write(w, RIO_W_COUNT);
    }
}

/* ------------------------------------------------------------------------------------------ */
/* Console "seq"                                                                               */
/* ------------------------------------------------------------------------------------------ */

static void print_mm(const char *label, int32_t v)
{
    int32_t a = v < 0 ? -v : v;
    printf("%s%c%ld.%04ld mm", label, v < 0 ? '-' : '+', (long)(a / 10000), (long)(a % 10000));
}

static bool parse_mm(const char *s, int32_t *out)
{
    char *end;
    double v = strtod(s, &end);
    if (end == s || v < -199.9999 || v > 199.9999) {
        return false;
    }
    *out = (int32_t)(v * 10000.0 + (v < 0 ? -0.5 : 0.5));
    return true;
}

static const char *result_text(uint8_t r)
{
    switch (r) {
    case RIO_RESULT_NONE: return "-";
    case RIO_RESULT_OK: return "OK";
    case RIO_RESULT_NG: return "NG";
    case RIO_RESULT_ERROR: return "ERROR";
    case RIO_RESULT_ABORTED: return "ABORTED";
    case RIO_RESULT_MASTER: return "MASTER stored";
    case RIO_RESULT_RUNNING: return "running";
    }
    return "?";
}

static void print_cfg(const seq_cfg_t *c)
{
    printf("axis %s, gauge amplifier ID %02u, %u reading(s) per position\n", c->axis, c->gauge_id, c->samples);
    print_mm("tolerance (max - min) ", c->tol);
    printf("\n");
    if (c->flags & SEQ_F_LIMITS) {
        print_mm("limits ", c->lim_lo);
        print_mm(" .. ", c->lim_hi);
        printf("\n");
    } else {
        printf("limits off\n");
    }
    seq_master_t m;
    seq_master_get(&m);
    printf("master tolerance (plus or minus, 0 = off):");
    for (int i = 0; i < SEQ_POINTS; i++) {
        char l[16];
        snprintf(l, sizeof l, " P%02d ", i + 1);
        print_mm(l, m.dev[i]);
    }
    printf("\n");
    if (m.valid) {
        for (int i = 0; i < SEQ_POINTS; i++) {
            char l[16];
            snprintf(l, sizeof l, "%sM%d ", i ? ", " : "master ", i + 1);
            print_mm(l, m.m[i]);
        }
        if (m.when) {
            const time_t t = (time_t)m.when;
            struct tm tm;
            localtime_r(&t, &tm);
            printf(" (measured %04d-%02d-%02d %02d:%02d)", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                   tm.tm_min);
        }
        printf("\n");
    } else {
        printf("no master stored\n");
    }
    printf("home %s, hold buttons %s, PLC %s\n", c->flags & SEQ_F_HOME ? "on" : "off",
           c->flags & SEQ_F_HOLD ? "on" : "off", c->flags & SEQ_F_NO_PLC ? "off (bench test)" : "on");
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const work_ref_t w = s_wrk;
    xSemaphoreGive(s_lock);
    const int64_t turn = jig_turn(axis());
    printf("home sensor method %d%s, work position (0) %ld units from the sensor's origin%s\n", sensor_method(),
           w.method ? "" : " (the drive's)", (long)w.off, s_ref ? ", referenced" : ", not referenced yet");
    if (turn > 0) {
        printf("one jig turn = %lld units: moves go one way round; position 0 again at the end of a cycle %s\n",
               (long long)turn, (c->flags & SEQ_F_NO_PRESET) ? "off (seq cfg preset on)" : "on");
        printf("cycles since homing on the sensor: %lu (again after %d)\n", (unsigned long)s_since_ref, REHOME_CYCLES);
    } else {
        printf("jig turn unknown (Settings > Servo: Unit deg and Distance/Rev): plain absolute moves\n");
    }
    for (int i = 0; i < MACHINE_TIMER_COUNT; i++) {
        printf("  T%02d %-24s %6lu ms\n", i + 1, s_timer_defs[i].name, (unsigned long)machine_timer_ms(i));
    }
}

static int cmd_cfg(int argc, char **argv)
{
    seq_cfg_t c;
    seq_cfg_get(&c);
    if (argc < 3) {
        print_cfg(&c);
        return 0;
    }
    const char *k = argv[2], *v = argc >= 4 ? argv[3] : "";
    static const struct { const char *name; uint8_t flag; bool invert; } flags[] = {
        { "home", SEQ_F_HOME, false }, { "hold", SEQ_F_HOLD, false }, { "plc", SEQ_F_NO_PLC, true },
        { "preset", SEQ_F_NO_PRESET, true },
    };
    for (size_t i = 0; i < sizeof flags / sizeof flags[0]; i++) {
        if (strcmp(k, flags[i].name) == 0) {
            bool on = strcmp(v, "on") == 0;
            if (!on && strcmp(v, "off") != 0) {
                printf("seq cfg %s on|off\n", k);
                return 1;
            }
            if (on != flags[i].invert) {
                c.flags |= flags[i].flag;
            } else {
                c.flags &= (uint8_t)~flags[i].flag;
            }
            goto save;
        }
    }
    if (strcmp(k, "tol") == 0 && parse_mm(v, &c.tol) && c.tol >= 0) {
        goto save;
    }
    if (strcmp(k, "samples") == 0 && atoi(v) >= 1 && atoi(v) <= 20) {
        c.samples = (uint8_t)atoi(v);
        goto save;
    }
    if (strcmp(k, "gauge") == 0 && v[0] && atoi(v) >= 0 && atoi(v) <= 14) {
        c.gauge_id = (uint8_t)atoi(v);
        goto save;
    }
    if (strcmp(k, "homemethod") == 0 && v[0]) {
        const int m = atoi(v);
        if (m < -128 || m > 127 || m == PRESET_METHOD) {
            goto usage;
        }
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_wrk.method = (int8_t)m;
        xSemaphoreGive(s_lock);
        work_ref_save();
        print_cfg(&c);
        return 0;
    }
    if (strcmp(k, "axis") == 0 && v[0]) {
        strlcpy(c.axis, v, sizeof c.axis);
        goto save;
    }
    if (strcmp(k, "limits") == 0) {
        if (strcmp(v, "off") == 0) {
            c.flags &= (uint8_t)~SEQ_F_LIMITS;
            goto save;
        }
        if (argc >= 5 && parse_mm(argv[3], &c.lim_lo) && parse_mm(argv[4], &c.lim_hi) && c.lim_lo <= c.lim_hi) {
            c.flags |= SEQ_F_LIMITS;
            goto save;
        }
    }
    if (strcmp(k, "master") == 0) {
        seq_master_t m;
        seq_master_get(&m);
        if (strcmp(v, "off") == 0) {
            memset(m.dev, 0, sizeof m.dev);
        } else if (strcmp(v, "clear") == 0) {
            m.valid = 0;
            memset(m.m, 0, sizeof m.m);
            m.when = 0;
        } else if (strcmp(v, "set") == 0 && argc >= 4 + SEQ_POINTS) {
            for (int i = 0; i < SEQ_POINTS; i++) {
                if (!parse_mm(argv[4 + i], &m.m[i])) {
                    goto usage;
                }
            }
            m.valid = 1;
            m.when = 0;
        } else if (argc >= 3 + SEQ_POINTS) {
            for (int i = 0; i < SEQ_POINTS; i++) { /* one tolerance per point */
                if (!parse_mm(argv[3 + i], &m.dev[i]) || m.dev[i] < 0) {
                    goto usage;
                }
            }
        } else {
            int32_t d;
            if (!parse_mm(v, &d) || d <= 0) {
                goto usage;
            }
            for (int i = 0; i < SEQ_POINTS; i++) { /* the same for every point */
                m.dev[i] = d;
            }
        }
        if (seq_master_set(&m) != ESP_OK) {
            printf("saved in RAM; the machine store will write it later\n");
        }
        print_cfg(&c);
        return 0;
    }
usage:
    printf("seq cfg tol <mm> | samples <1-20> | gauge <id> | axis <name> | limits off|<lo mm> <hi mm>\n"
           "seq cfg master <tol mm> | <tol P01> <P02> <P03> <P04> | off | master set <M1> <M2> <M3> <M4> (mm) | master clear\n"
           "seq cfg home|hold|plc|preset on|off | homemethod <n> (home sensor, 0 = the drive's)\n");
    return 1;
save:
    if (seq_cfg_set(&c) != ESP_OK) {
        printf("saved in RAM; the machine store will write it later\n");
    }
    seq_cfg_get(&c);
    print_cfg(&c);
    return 0;
}

/* "seq work [here|<units>]": show or teach the work position P05 (as Manual > Teaching does) */
static int cmd_work(int argc, char **argv)
{
    seq_cfg_t c;
    seq_cfg_get(&c);
    const char *names[1] = { c.axis };
    machine_points_t p;
    machine_points_load(names, 1, &p);
    if (argc < 3) {
        for (int i = 0; i < p.n_points && i <= SEQ_WORK; i++) {
            printf("P%02d %-15s %10ld units, %3u %%\n", i + 1, p.pt[i].name, (long)p.pt[i].pos[0], p.pt[i].speed_pct);
        }
        if (p.n_points <= SEQ_WORK) {
            printf("P05 not taught: ORG and the cycle end at P01\n");
        }
        return 0;
    }
    if (s_step != ST_IDLE) {
        printf("not while a cycle runs or an alarm is active\n");
        return 1;
    }
    if (p.n_axes != 1 || p.n_points < SEQ_POINTS) {
        printf("teach P01-P04 first\n");
        return 1;
    }
    int32_t pos;
    if (strcmp(argv[2], "here") == 0) {
        const ecat_axis_status_t *a = axis();
        if (a == NULL || !a->available) {
            printf("axis %s not available\n", c.axis);
            return 1;
        }
        pos = a->position;
    } else {
        char *end;
        pos = (int32_t)strtol(argv[2], &end, 10);
        if (end == argv[2]) {
            printf("seq work [here|<drive units>]\n");
            return 1;
        }
    }
    for (int i = p.n_points; i <= SEQ_WORK; i++) {
        memset(&p.pt[i], 0, sizeof p.pt[i]);
        p.pt[i].speed_pct = 50;
    }
    if (p.n_points <= SEQ_WORK) {
        p.n_points = SEQ_WORK + 1;
    }
    strlcpy(p.pt[SEQ_WORK].name, "WORK / LOAD", sizeof p.pt[SEQ_WORK].name);
    p.pt[SEQ_WORK].pos[0] = pos;
    if (machine_points_save(&p) != ESP_OK) {
        printf("saved in RAM; the machine store will write it later\n");
    }
    printf("P05 WORK / LOAD = %ld units%s\n", (long)pos, pos ? ": press ORG to make it position 0" : "");
    return 0;
}

static int cmd_seq(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "cfg") == 0) {
        return cmd_cfg(argc, argv);
    }
    if (argc >= 2 && strcmp(argv[1], "start") == 0) {
        s_req_start = true;
        printf("start requested (as the two start buttons)\n");
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "stop") == 0) {
        s_req_stop = true;
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "reset") == 0) {
        s_req_reset = true;
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "org") == 0) {
        char why[64] = "";
        bool ok = seq_request(SEQ_REQ_ORG, why, sizeof why);
        printf("%s\n", ok ? "ORG requested" : why);
        return ok ? 0 : 1;
    }
    if (argc >= 2 && strcmp(argv[1], "work") == 0) {
        return cmd_work(argc, argv);
    }
    if (argc >= 2 && strcmp(argv[1], "master") == 0) {
        char why[64] = "";
        bool ok = seq_request(SEQ_REQ_MASTER, why, sizeof why);
        printf("%s\n", ok ? "master cycle requested: P01-P04 of the part on the jig become M1-M4" : why);
        return ok ? 0 : 1;
    }
    if (argc >= 3 && strcmp(argv[1], "mode") == 0) {
        char why[64] = "";
        bool ok = seq_request(strcmp(argv[2], "manual") == 0 ? SEQ_REQ_MANUAL : SEQ_REQ_AUTO, why, sizeof why);
        printf("%s\n", ok ? (s_auto ? "Auto" : "Manual") : why);
        return ok ? 0 : 1;
    }
    if (argc >= 3 && strcmp(argv[1], "out") == 0) {
        if (strcmp(argv[2], "off") == 0) {
            s_force_out = -1;
            printf("outputs back to the sequence\n");
        } else {
            s_force_out = (int32_t)(strtoul(argv[2], NULL, 16) & 0xFFFF);
            printf("outputs 0x%04lx while idle (seq out off, or a start, ends it)\n", (unsigned long)s_force_out);
        }
        return 0;
    }
    if (argc >= 3 && strcmp(argv[1], "count") == 0 && strcmp(argv[2], "reset") == 0) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_pub.total = s_pub.ok = s_pub.ng = 0;
        xSemaphoreGive(s_lock);
        counters_save();
        printf("counters cleared\n");
        return 0;
    }
    if (argc >= 3 && strcmp(argv[1], "count") == 0 && strcmp(argv[2], "save") == 0) {
        const uint32_t n = s_unsaved;
        counters_save();
        printf("%s (%lu cycle(s) were not saved yet)\n", s_unsaved == 0 ? "counters saved" : "save failed",
               (unsigned long)n);
        return 0;
    }
    if (argc >= 2) {
        printf("seq                  state, last result, IO\n"
               "seq start|stop|reset start as the two buttons (no two-hand check); stop, reset as the HMI\n"
               "seq org              return to origin (as ORG on the Main page)\n"
               "seq master           measure the master part (as Master on the Main page)\n"
               "seq work [here|<u>]  show or teach the work position P05 (here = the axis position; then ORG)\n"
               "seq cfg [...]        settings and timers\n"
               "seq out <hex>|off    output test while idle (bit n = P002n)\n"
               "seq mode auto|manual as the Auto / Manual switch of the Main page\n"
               "seq count reset      clear the OK/NG counters\n"
               "seq count save       save the counters now (before a flash or power-off)\n");
        return 1;
    }
    seq_status_t s;
    seq_read(&s);
    static const char *const st[] = { "NOT READY", "READY", "RUNNING", "STOPPING", "ALARM" };
    printf("%s, step: %s", st[s.state], s.step);
    if (s.state == SEQ_ST_RUNNING) {
        printf(", position P%02u", s.point + 1);
    }
    printf("\n");
    if (s.not_ready[0]) {
        printf("not ready: %s\n", s.not_ready);
    }
    if (s.alarm[0]) {
        printf("alarm: %s\n", s.alarm);
    }
    for (int i = 0; i < SEQ_POINTS; i++) {
        char l[16];
        snprintf(l, sizeof l, "  H%d ", i + 1);
        if (s.h_valid[i]) {
            print_mm(l, s.h[i]);
            if (s.m_used) {
                print_mm(", minus master ", s.m_dev[i]);
                printf("%s", (s.m_bad >> i) & 1 ? " (over)" : "");
            }
            printf("\n");
        } else {
            printf("%s-\n", l);
        }
    }
    printf("result %s", result_text(s.result));
    if (s.result == RIO_RESULT_OK || s.result == RIO_RESULT_NG) {
        print_mm(", max - min ", s.diff);
        printf(", %lu ms", (unsigned long)s.cycle_ms);
    }
    printf("\ncounters: %lu total, %lu OK, %lu NG\n", (unsigned long)s.total, (unsigned long)s.ok, (unsigned long)s.ng);
    printf("PLC inputs 0x%04x (D0000), outputs set 0x%04x (M0000-M000F), outputs read back 0x%04x (D0002)\n",
           s.inputs, s.outputs, s.outputs_echo);
    return 0;
}

/* ------------------------------------------------------------------------------------------ */
/* API                                                                                         */
/* ------------------------------------------------------------------------------------------ */

static void set_why(char *why, size_t len, const char *text)
{
    if (why && len) {
        strlcpy(why, text, len);
    }
}

bool seq_request(seq_req_t req, char *why, size_t why_len)
{
    switch (req) {
    case SEQ_REQ_STOP:
        s_req_stop = true;
        return true;
    case SEQ_REQ_RESET:
        s_req_reset = true;
        return true;
    case SEQ_REQ_AUTO:
        s_force_out = -1; /* forced outputs go back to the sequence */
        s_auto = true;
        return true;
    case SEQ_REQ_MANUAL:
        if (running() || s_step == ST_STOP) {
            set_why(why, why_len, "A cycle is running. Stop it first.");
            return false;
        }
        s_auto = false;
        return true;
    case SEQ_REQ_COUNT_RESET:
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_pub.total = s_pub.ok = s_pub.ng = 0;
        xSemaphoreGive(s_lock);
        counters_save();
        return true;
    case SEQ_REQ_START:
    case SEQ_REQ_MASTER: {
        uint8_t st;
        char nr[sizeof s_pub.not_ready];
        xSemaphoreTake(s_lock, portMAX_DELAY);
        st = s_pub.state;
        strlcpy(nr, s_pub.not_ready, sizeof nr);
        xSemaphoreGive(s_lock);
        /* A master cycle is what "No master" asks for */
        const bool no_master_only = req == SEQ_REQ_MASTER && strcmp(nr, s_no_master) == 0;
        if (!s_auto) {
            set_why(why, why_len, "Switch to Auto first.");
        } else if (st == SEQ_ST_RUNNING || st == SEQ_ST_STOPPING) {
            set_why(why, why_len, "A cycle is running.");
        } else if (st == SEQ_ST_ALARM) {
            set_why(why, why_len, "Reset the alarm first.");
        } else if (st == SEQ_ST_NOT_READY && !no_master_only) {
            set_why(why, why_len, nr[0] ? nr : "The machine is not ready.");
        } else if (req == SEQ_REQ_MASTER) {
            s_req_master = true; /* checked again by the task */
            return true;
        } else {
            s_req_start = true; /* as the two start buttons; checked again by the task */
            return true;
        }
        return false;
    }
    case SEQ_REQ_ORG: {
        char w[sizeof s_pub.org_why];
        xSemaphoreTake(s_lock, portMAX_DELAY);
        strlcpy(w, s_pub.org_why, sizeof w);
        xSemaphoreGive(s_lock);
        if (w[0]) {
            set_why(why, why_len, w);
            return false;
        }
        s_req_org = true; /* checked again by the task */
        return true;
    }
    }
    set_why(why, why_len, "Unknown request.");
    return false;
}

bool seq_force_outputs(bool on, uint16_t word, char *why, size_t why_len)
{
    if (!on) {
        s_force_out = -1;
        return true;
    }
    if (s_auto) {
        set_why(why, why_len, "The machine is in Auto. Switch to Manual first.");
        return false;
    }
    if (s_step != ST_IDLE) {
        set_why(why, why_len, "Not while a cycle runs or an alarm is active.");
        return false;
    }
    s_force_out = word;
    return true;
}

void seq_read(seq_status_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_pub;
    xSemaphoreGive(s_lock);
}

void seq_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    configASSERT(s_lock);
    machine_timers_define(s_timer_defs);
    machine_alarm_auto_clear(true); /* the red line on Main goes away with its cause */

    cfg_defaults(&s_cfg);
    seq_cfg_t c;
    if (machine_store_load(CFG_KEY, &c, sizeof c) == ESP_OK && c.version == CFG_VERSION) {
        s_cfg = c;
        s_cfg.flags &= (uint8_t)~SEQ_F_OLD_MASK;
    }
    seq_master_t m;
    struct { /* version 1: one deviation for every point */
        uint16_t version;
        uint8_t valid, reserved;
        int32_t dev;
        int32_t m[SEQ_POINTS];
        int64_t when;
    } m1;
    if (machine_store_load(MST_KEY, &m, sizeof m) == ESP_OK && m.version == MST_VERSION) {
        s_master = m;
    } else if (machine_store_load(MST_KEY, &m1, sizeof m1) == ESP_OK && m1.version == 1) {
        memset(&s_master, 0, sizeof s_master);
        s_master.version = MST_VERSION;
        s_master.valid = m1.valid;
        memcpy(s_master.m, m1.m, sizeof s_master.m);
        s_master.when = m1.when;
        for (int i = 0; i < SEQ_POINTS; i++) {
            s_master.dev[i] = m1.dev;
        }
    } else {
        memset(&s_master, 0, sizeof s_master); /* no master, check off: cycles as before */
        s_master.version = MST_VERSION;
    }
    work_ref_t w;
    if (machine_store_load(WRK_KEY, &w, sizeof w) == ESP_OK && w.version == WRK_VERSION) {
        s_wrk = w;
    } else {
        memset(&s_wrk, 0, sizeof s_wrk); /* older firmware: P05 (if not 0) was taught from the sensor's origin */
        s_wrk.version = WRK_VERSION;
    }
    counters_t n;
    if (machine_store_load(CNT_KEY, &n, sizeof n) == ESP_OK && n.version == 1) {
        s_pub.total = n.total;
        s_pub.ok = n.ok;
        s_pub.ng = n.ng;
    }
    s_pub.step = s_step_text[ST_IDLE];
    go(ST_IDLE);

    xTaskCreatePinnedToCore(seq_task, "seq", 4096, NULL, SEQ_PRIO, NULL, 0);
    const esp_console_cmd_t cmd = {
        .command = "seq",
        .help = "Machine sequence: status | start | stop | reset | cfg [...] | count reset",
        .func = cmd_seq,
    };
    if (esp_console_cmd_register(&cmd) != ESP_OK) {
        ESP_LOGW(TAG, "console command seq not registered");
    }
}
