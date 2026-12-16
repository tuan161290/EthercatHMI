/*
 * What a machine app tells the HMI about its machine, so the shared pages show that machine:
 *   - Title bar (every page): the Auto / Manual switch and the live reading. In Auto the HMI
 *     shows Main and Alarms only;
 *   - Main: cycle state, step, progress, last result with its measured values, counters,
 *     Stop / Reset (and Start only if the machine allows a start from the screen);
 *   - Manual: motion only in Manual mode while no cycle runs; pills the machine has no use for hidden;
 *   - Teaching: a fixed list of named points of one axis;
 *   - IO monitor: the machine's own IO list (for example a PLC used as remote IO), with force.
 *
 * Without hmi_machine_register() (the General App) every page stays as it was.
 *
 * Every callback runs in the LVGL task on core 0 and must not block: copy a snapshot, queue a
 * request.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    HMI_MC_NOT_READY, /*!< A condition for a start is missing (note says which) */
    HMI_MC_READY,
    HMI_MC_RUNNING,
    HMI_MC_STOPPING,
    HMI_MC_ALARM,     /*!< Stopped by an error (note says which) */
} hmi_mc_state_t;

typedef enum {
    HMI_MC_RES_NONE,
    HMI_MC_RES_OK,
    HMI_MC_RES_NG,
    HMI_MC_RES_ERROR,
    HMI_MC_RES_ABORTED,
    HMI_MC_RES_MASTER,  /*!< A master cycle stored the master values (no OK/NG) */
} hmi_mc_result_t;

typedef enum {
    HMI_MC_TONE_NORMAL,
    HMI_MC_TONE_GOOD,   /*!< green */
    HMI_MC_TONE_BAD,    /*!< red */
    HMI_MC_TONE_ACCENT, /*!< accent: the value being measured, the max, ... */
    HMI_MC_TONE_DIM,    /*!< grey: not measured yet */
} hmi_mc_tone_t;

#define HMI_MC_VALUES 6 /* on Main: the first HMI_MC_VALUES_1 as 2 x 2 tiles, the rest in a column beside them */
#define HMI_MC_VALUES_1 4

typedef struct {
    char name[24];
    char value[16];
    char unit[8];
    uint8_t tone; /*!< hmi_mc_tone_t */
    char caption[24]; /*!< Values on Main: small line under name and value; "" = none */
} hmi_mc_value_t;

typedef struct {
    uint8_t state;          /*!< hmi_mc_state_t */
    bool auto_mode;
    char step[48];          /*!< What the cycle does now, or what it waits for */
    char note[96];          /*!< Why it cannot start, or the alarm; "" = none */
    uint8_t progress;       /*!< Cycle progress, 0..100 % */
    uint32_t cycle_ms;      /*!< Running: time so far; otherwise the last cycle */
    uint8_t result;         /*!< hmi_mc_result_t of the last cycle */
    char result_detail[48]; /*!< Under the result, lines of about 15 characters, e.g. the measured difference */
    char values_title[40];  /*!< Title over the first HMI_MC_VALUES_1 values */
    char values2_title[16]; /*!< Title over the other values; "" = none */
    uint8_t n_values;
    hmi_mc_value_t values[HMI_MC_VALUES];
    uint32_t total, ok, ng;
    bool at_origin;         /*!< Standing at the origin: ORG on Main is filled */
    bool force;             /*!< Outputs forced from the IO monitor */
    hmi_mc_value_t live;    /*!< A live reading shown in the title bar (e.g. the gauge now); name "" = none */
} hmi_mc_status_t;

typedef enum {
    HMI_MC_CMD_START,
    HMI_MC_CMD_STOP,
    HMI_MC_CMD_RESET,
    HMI_MC_CMD_AUTO,
    HMI_MC_CMD_MANUAL,
    HMI_MC_CMD_COUNT_RESET,
    HMI_MC_CMD_ORG,      /*!< Return to origin (only if hmi_machine_t.org_text is set) */
    HMI_MC_CMD_MASTER,   /*!< Measure the master part (only if hmi_machine_t.master_text is set) */
} hmi_mc_cmd_t;

/** The disk the machine saves its results to (Settings > USB disk; hmi_machine_t.disk_status). */
typedef enum {
    HMI_DISK_NONE,       /*!< Nothing plugged in */
    HMI_DISK_OK,         /*!< Mounted, written to */
    HMI_DISK_BAD,        /*!< Plugged in, but not readable (no FAT32): Format */
    HMI_DISK_EJECTED,    /*!< Released: it can be pulled out */
    HMI_DISK_FORMATTING,
} hmi_disk_state_t;

typedef struct {
    uint8_t state;              /*!< hmi_disk_state_t */
    bool save;                  /*!< Saving to the disk is on */
    bool write_error;           /*!< The last write failed (full, write protected, ...) */
    bool format_failed;
    uint32_t total_mb, free_mb; /*!< Of the mounted disk */
    uint32_t waiting;           /*!< Results in memory, not on the disk yet (lost at power off) */
    uint32_t written;           /*!< Results written since start-up */
    uint32_t lost;              /*!< Results dropped since start-up: more waited than fit in memory */
    char file[48];              /*!< The file written last */
} hmi_disk_status_t;

/** A numeric setting of the machine, shown on Settings > Measuring and stored with its Save. */
typedef struct {
    const char *name;          /*!< "Readings averaged" */
    const char *unit;          /*!< "" for a plain number */
    double min, max;
    uint8_t decimals;
    double (*get)(void);
    bool (*set)(double value); /*!< Store it; false if that failed */
    const char *group;         /*!< Card it is shown in ("Tolerances"); NULL = "Settings". At most 3 cards */
} hmi_mc_param_t;

#define HMI_MC_PARAMS 16 /* at most; a card whose rows do not fit scrolls */

/** One IO point of the machine's IO list. */
typedef struct {
    const char *addr; /*!< "P0000" */
    const char *name; /*!< "Start button 1" */
} hmi_io_ch_t;

typedef struct {
    /* ---- Main ---- */
    void (*status)(hmi_mc_status_t *out);
    /** @return false if refused; `why` (may be NULL) then says why */
    bool (*command)(hmi_mc_cmd_t cmd, char *why, size_t why_len);
    bool screen_start;       /*!< Main shows a Start button; false: start only from the machine's buttons */
    const char *start_hint;  /*!< Shown instead of the Start button, e.g. "Press both start buttons" */
    /** Main shows an ORG button (return to origin) that asks with this text first; NULL = no button */
    const char *org_text;
    /** Main shows a Master button (measure the master part) that asks with this text first; NULL = no button */
    const char *master_text;
    /** Main: a picture (an lv_image_dsc_t, drawn at its own size) between the first HMI_MC_VALUES_1
     *  values, e.g. the part with its check points: those values then stand two left and two right
     *  of it. NULL = the values as 2 x 2 tiles */
    const void *values_image;
    /** Where each of the first HMI_MC_VALUES_1 values is measured on values_image, in its pixels (x, y):
     *  a ring is drawn there and a leader line from the value's tile to it. {0, 0} = none */
    int16_t values_mark[HMI_MC_VALUES_1][2];

    /* ---- Manual ---- */
    bool no_actuators;       /*!< Hide the Actuators pill */
    bool no_homing;          /*!< Hide the Homing pill (the Jog view keeps its Home button) */

    /* ---- Teaching ---- */
    const char *teach_axis;          /*!< The one axis of the teach group; NULL = default groups */
    const char *teach_title;         /*!< Group button text, e.g. "AX1 \xC2\xB7 check positions" */
    uint8_t n_points;                /*!< Fixed points P01..: no Add, no Delete */
    const char *const *point_names;  /*!< Name of each fixed point (at most 15 characters) */
    /** The teach axis turns endlessly (a round jig, Unit deg): Go to takes the nearest equivalent of
     *  the point instead of going back over every turn made */
    bool teach_endless;

    /* ---- Settings > Measuring: the machine's own settings (at most HMI_MC_PARAMS; none = no tile) ---- */
    uint8_t n_params;
    const hmi_mc_param_t *params;
    const char *params_title;   /*!< Tile and page title; NULL = "Measuring" */
    const char *params_caption; /*!< Tile caption, two short lines at most */

    /* ---- Settings > USB disk: the results on a USB flash disk (disk_status NULL = no tile) ---- */
    void (*disk_status)(hmi_disk_status_t *out);
    /** Saving to the disk on or off. @return false if the setting could not be stored */
    bool (*disk_save)(bool on);
    void (*disk_eject)(void);   /*!< Write what waits, then release the disk */
    void (*disk_format)(void);  /*!< Format a disk that is not readable (HMI_DISK_BAD); erases it */
    const char *disk_caption;   /*!< What is saved, e.g. "One CSV line per cycle, one file per day" */

    /* ---- IO monitor (n_in = n_out = 0: the EtherCAT couplers as before) ---- */
    const char *io_source;   /*!< Caption, e.g. "PLC XBM-DN32S" */
    uint8_t n_in, n_out;     /*!< At most 32 each */
    const hmi_io_ch_t *in, *out;
    /** Current IO. @return false while it is not known (`why` says why) */
    bool (*io_read)(uint32_t *in, uint32_t *out, char *why, size_t why_len);
    /** Force on with outputs `out`, or off. @return false if refused (`why` says why) */
    bool (*io_force)(bool on, uint32_t out, char *why, size_t why_len);
} hmi_machine_t;

/**
 * Give the HMI the machine (kept as a pointer: it must stay valid). Call once after hmi_start(),
 * from a task on core 0; the page on the screen is rebuilt.
 */
void hmi_machine_register(const hmi_machine_t *m);

#ifdef __cplusplus
}
#endif
