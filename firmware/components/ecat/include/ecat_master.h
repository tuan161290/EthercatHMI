/*
 * The EtherCAT master: topology Scan -> Accept -> Save, bring-up to OP, the cyclic process data
 * with the axes and IO image, slave supervision in OP, statistics and the topology view.
 *
 * Shared by every target: the ESP32-P4 boards (app_core.c), the Luckfox Lume as a Linux thread
 * (luckfox/, same app_core.c) and the Lume's E907 core (luckfox/e907). What differs per target
 * (bringing the network interface up, the link state, where the status goes) comes in through
 * ecat_master_port_t.
 *
 * Start-up follows the topology rule of docs/ETHERCAT_PLAN.md section 3.6:
 *   scan -> compare with the saved topology -> OP only if nothing blocking differs;
 *   otherwise hold the bus in PRE-OP and wait for commands (scan / accept / recheck).
 *
 * Tasks: "ecat" (scan, configuration, cyclic process data) on the real-time core, "ecat_chk"
 * (slave recovery in OP) and "ecat_mon" (statistics, status) on the other one, plus the SDO
 * worker of ecat_sdo_service.h. The bus lock is held by the ecat task while it scans, configures
 * or changes the bus, and released for the cyclic loop and while the PRE-OP hold waits for a
 * command; ecat_chk, ecat_mon and the SDO jobs touch the slave list only while holding it.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ECAT_MASTER_CMD_SHOW,     /*!< Log the saved topology, the last scan and the comparison */
    ECAT_MASTER_CMD_SCAN,     /*!< Rescan the bus */
    ECAT_MASTER_CMD_ACCEPT,   /*!< Save the last scan as the expected topology, then restart the bus */
    ECAT_MASTER_CMD_RECHECK,  /*!< Rescan and compare; go to OP if it matches */
    ECAT_MASTER_CMD_FORGET,   /*!< Erase the saved topology */
    ECAT_MASTER_CMD_STOP,     /*!< Leave OP (the axes stop first) and hold in PRE-OP */
    ECAT_MASTER_CMD_SELFTEST, /*!< Topology and axis logic self-tests */
} ecat_master_cmd_t;

/** Who sends a request: decides what happens while the bus is in OP. */
typedef enum {
    ECAT_MASTER_FROM_CONSOLE, /*!< Refused in OP except STOP and SHOW */
    ECAT_MASTER_FROM_HMI,     /*!< SCAN and RECHECK in OP stop the axes, leave OP, then run */
} ecat_master_from_t;

typedef enum {
    ECAT_MASTER_NO_LINK,
    ECAT_MASTER_STARTING, /*!< Scanning or configuring */
    ECAT_MASTER_HELD,     /*!< In PRE-OP, waiting for Scan / Accept / Re-check */
    ECAT_MASTER_OP,
    ECAT_MASTER_OP_FAULT, /*!< In OP with new working-counter errors or a slave held after recovery */
} ecat_master_state_t;

/** Sent to the port every monitor period. */
typedef struct {
    ecat_master_state_t state;
    uint16_t slaves;      /*!< Slaves found by the last scan */
    uint16_t n_blocked;   /*!< Slaves held after a failed identity check */
    bool link_up;
    bool in_op;
    bool holding;
    uint32_t cycle_us;
    /* Cycle timing over the last monitor period while in OP; 0 outside OP */
    uint32_t cycles;      /*!< Since OP started */
    uint32_t wkc_errors;  /*!< Since OP started */
    int32_t last_wkc;
    int32_t expected_wkc;
    uint32_t jitter_us;   /*!< Worst wake-up delay after a deadline */
    uint32_t rtt_min_us;
    uint32_t rtt_avg_us;
    uint32_t rtt_max_us;
    uint32_t overruns;    /*!< Cycles that missed their deadline, since OP started */
} ecat_master_status_t;

typedef struct {
    const char *ifname; /*!< Passed to ecx_init() */
    uint32_t cycle_us;
    uint32_t monitor_period_ms;
    bool go_op;         /*!< false: compare the topology but stay in PRE-OP */
    bool auto_accept;   /*!< Save the first scan without confirmation (bench use only) */
    int rt_core;        /*!< Core of the ecat task (FreeRTOS core id) */
    int rt_prio;        /*!< Priority of the ecat task */
    int worker_prio;    /*!< Priority of ecat_chk */

    /** Bring the network interface up and attach SOEM to it; may wait for the link. Runs in the
     *  ecat task before ecx_init(). */
    void (*net_start)(void);
    bool (*link_is_up)(void);
    /** Optional: the cycle deadline nearest to `t_us` (esp_timer_get_time() base) that the target
     *  can wake up for precisely; called for every deadline, so the cycle may follow a timer of the
     *  target's own (the E907's tick). NULL: `t_us` itself. */
    int64_t (*align_deadline)(int64_t t_us);
    /** Optional: every monitor period, from ecat_mon. */
    void (*on_status)(const ecat_master_status_t *st);
} ecat_master_port_t;

/** Create the tasks. `port` must stay valid. */
void ecat_master_start(const ecat_master_port_t *port);

/**
 * Queue a command for the ecat task (or run SELFTEST, STOP and SHOW at once). Returns false if it
 * is refused (the reason is logged) or the queue is full. An accepted topology records who saved
 * it ("console" or "HMI").
 */
bool ecat_master_request(ecat_master_cmd_t cmd, ecat_master_from_t from);

/** The status as of now (cycle timing fields stay 0: those come with on_status). */
void ecat_master_status(ecat_master_status_t *out);

bool ecat_master_in_op(void);

#ifdef __cplusplus
}
#endif
