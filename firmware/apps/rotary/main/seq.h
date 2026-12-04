/*
 * Machine sequence of the rotary app (docs/APP_ROTARY.md, "Cycle"):
 *
 *   two-hand start (both start buttons within T01)
 *   -> servo on, homing once if set
 *   -> for each check position P01..P04 of the axis' teach points:
 *        move there, wait T02, average N gauge readings
 *   -> on to the work position P05 (P01 when P05 is not taught)
 *   -> max height - min height <= tolerance: OK, else NG (and optional absolute limits)
 *   -> with a master stored: |Hn - Mn| <= the master tolerance of Pn (0 = Pn not checked), else NG
 *
 * A master cycle (SEQ_REQ_MASTER) is the same run with a master part on the jig: its heights are
 * stored as M1..M4 (machine store key "rot_mst") instead of being judged or counted.
 *
 * The PLC (rotary_io.h) is remote IO: E-stop, start buttons, lamps, buzzer. Core 0 only.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define SEQ_POINTS 4
/* Teach point index of the work (load) position P05: where ORG leaves the jig after homing and
 * where every cycle ends. Not taught (only P01-P04 stored): P01, as before 2026-11-30. */
#define SEQ_WORK   4

/* seq_cfg_t.flags */
#define SEQ_F_HOME      (1u << 0) /*!< Home with the drive's method before the first cycle */
/* Bits 1-3 were the probe cylinder, part sensor and guard options, gone with the IO list of
 * 2026-11-30; seq_start() clears them in a saved setting. */
#define SEQ_F_OLD_MASK  (0x0Eu)
#define SEQ_F_HOLD      (1u << 4) /*!< Both start buttons must stay pressed while the axis moves */
#define SEQ_F_LIMITS    (1u << 5) /*!< Every height must also lie within [lim_lo, lim_hi] */
#define SEQ_F_NO_PLC    (1u << 6) /*!< Bench test without the PLC: start from the console only */
#define SEQ_F_NO_PRESET (1u << 7) /*!< No position-0 preset at the end of a cycle (`seq cfg preset off`) */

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

/* The master part's heights (key "rot_mst", apart from seq_cfg_t so a saved rot_cfg stays valid). */
typedef struct {
    uint16_t version;
    uint8_t valid;         /*!< m[] holds a measured (or typed) master */
    uint8_t reserved;
    int32_t m[SEQ_POINTS]; /*!< Master heights at P01..P04, 0.0001 mm */
    int32_t dev[SEQ_POINTS]; /*!< Largest allowed |Hn - Mn| per point, 0.0001 mm; 0 = that point not checked */
    int64_t when;          /*!< When it was measured, Unix time (0 = typed in or clock not set) */
} seq_master_t;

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
    bool auto_mode;          /*!< Auto: the start buttons start a cycle. Manual: no start, the HMI may move the axis */
    uint8_t progress;        /*!< Of the running cycle, 0..100 % */
    uint32_t elapsed_ms;     /*!< Of the running cycle */
    bool force;              /*!< Outputs forced (HMI IO monitor or console "seq out") */
    bool org;                /*!< The running sequence is ORG (return to origin), not a measuring cycle */
    bool at_origin;          /*!< Referenced and standing at the work position */
    char org_why[48];        /*!< Why ORG is not possible now; "" = possible */
    bool master_run;         /*!< The running cycle measures the master part */
    bool m_used;             /*!< The last cycle was compared with the master */
    uint8_t m_bad;           /*!< Of that cycle: bit n = |Hn - Mn| over the master deviation */
    int32_t m_dev[SEQ_POINTS]; /*!< Of that cycle: Hn - Mn, 0.0001 mm */
} seq_status_t;

/** Load the settings, name the timers, start the sequence task and register the console command "seq". */
void seq_start(void);

void seq_read(seq_status_t *out);

void seq_cfg_get(seq_cfg_t *out);
esp_err_t seq_cfg_set(const seq_cfg_t *cfg);

void seq_master_get(seq_master_t *out);
esp_err_t seq_master_set(const seq_master_t *m);

typedef enum {
    SEQ_REQ_STOP,
    SEQ_REQ_RESET,
    SEQ_REQ_AUTO,
    SEQ_REQ_MANUAL,       /*!< Refused while a cycle runs */
    SEQ_REQ_COUNT_RESET,
    SEQ_REQ_START,        /*!< Start from the HMI (as the two start buttons): Auto and ready only */
    SEQ_REQ_ORG,          /*!< Return to origin: servo on, homing (if set), to the work position. Idle only */
    SEQ_REQ_MASTER,       /*!< Measure the master part (a cycle that stores M1..M4): as START */
} seq_req_t;

/** A request from the HMI. @return false if refused; `why` (may be NULL) says why */
bool seq_request(seq_req_t req, char *why, size_t why_len);

/**
 * Force the PLC outputs to `word` (on), or give them back to the sequence (off). Only in Manual
 * with no cycle running. @return false if refused
 */
bool seq_force_outputs(bool on, uint16_t word, char *why, size_t why_len);
