/*
 * Machine sequence of the rotary app (docs/APP_ROTARY.md, "Cycle"):
 *
 *   two-hand start (both start buttons within T01)
 *   -> servo on, homing once if set, probe up (if the probe cylinder is used)
 *   -> for each check position P01..P04 of the axis' teach points:
 *        move there, probe down, wait T02, average N gauge readings
 *   -> back to P01, probe up
 *   -> max height - min height <= tolerance: OK, else NG (and optional absolute limits)
 *
 * The PLC (rotary_io.h) is remote IO: buttons, lamps, buzzer, probe valve. Core 0 only.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define SEQ_POINTS 4

/* seq_cfg_t.flags */
#define SEQ_F_HOME      (1u << 0) /*!< Home with the drive's method before the first cycle */
#define SEQ_F_PROBE_CYL (1u << 1) /*!< A cylinder lifts the probe while the part turns */
#define SEQ_F_PART      (1u << 2) /*!< Start needs the part present sensor */
#define SEQ_F_DOOR      (1u << 3) /*!< Start and motion need the guard closed */
#define SEQ_F_HOLD      (1u << 4) /*!< Both start buttons must stay pressed while the axis moves */
#define SEQ_F_LIMITS    (1u << 5) /*!< Every height must also lie within [lim_lo, lim_hi] */
#define SEQ_F_NO_PLC    (1u << 6) /*!< Bench test without the PLC: start from the console only */

typedef struct {
    uint16_t version;
    char axis[8];       /*!< Axis name ("AX1") */
    int32_t tol;        /*!< Largest allowed max - min, 0.0001 mm */
    int32_t lim_lo;     /*!< Absolute limits (SEQ_F_LIMITS), 0.0001 mm */
    int32_t lim_hi;
    uint8_t samples;    /*!< Gauge readings averaged per position (1..20) */
    uint8_t gauge_id;   /*!< DL-RS1A amplifier ID (0 = main unit) */
    uint8_t flags;      /*!< SEQ_F_* */
    uint8_t reserved;
} seq_cfg_t;

typedef enum {
    SEQ_ST_NOT_READY,   /*!< A condition for a start is missing (see not_ready) */
    SEQ_ST_READY,       /*!< Waiting for the two-hand start */
    SEQ_ST_RUNNING,
    SEQ_ST_STOPPING,
    SEQ_ST_ALARM,       /*!< Stopped by an error; RESET to go on */
} seq_state_t;

typedef struct {
    uint8_t state;           /*!< seq_state_t */
    const char *step;        /*!< What the sequence does now */
    char not_ready[64];      /*!< Why a start is not possible (SEQ_ST_NOT_READY) */
    char alarm[160];         /*!< The alarm that stopped it (SEQ_ST_ALARM) */
    uint8_t point;           /*!< Check position being worked on, 0..3 */
    bool h_valid[SEQ_POINTS];
    int32_t h[SEQ_POINTS];   /*!< Heights of the last or running cycle, 0.0001 mm */
    int32_t diff;            /*!< max - min of the last cycle */
    uint8_t result;          /*!< rio_result_t of the last cycle */
    uint32_t cycle_ms;       /*!< Duration of the last cycle */
    uint32_t total, ok, ng;  /*!< Counters (kept in the machine store) */
    uint16_t inputs, outputs; /*!< PLC IO as the sequence sees and drives it */
    uint16_t outputs_echo;   /*!< The outputs as the PLC drives them (D0002) */
} seq_status_t;

/** Load the settings, name the timers, start the sequence task and register the console command "seq". */
void seq_start(void);

void seq_read(seq_status_t *out);

void seq_cfg_get(seq_cfg_t *out);
esp_err_t seq_cfg_set(const seq_cfg_t *cfg);
