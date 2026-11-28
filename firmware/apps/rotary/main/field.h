/*
 * Field devices of the rotary app on the two USB-RS232 cables: the Keyence DL-RS1A height gauge
 * and the Modbus RTU PLC.
 *
 * Which cable is which is found by asking: a cable that answers "M0" is the gauge, one that
 * answers a Modbus read (even with an exception) is the PLC. So the cables may go into any hub
 * ports. A role is dropped when its cable is unplugged or after 20 failed exchanges in a row,
 * and the cable is asked again.
 *
 * Core 0 only. Each cable is used by one task at a time ("gauge" or "plc"); the console's
 * commands go through those tasks.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "dl_rs1a.h"
#include "modbus_rtu.h"

#define FIELD_PLC_READ_MAX  32
#define FIELD_PLC_WRITE_MAX 8

typedef struct {
    /* Gauge */
    int gauge_slot;          /*!< usb_serial slot, -1 = not found */
    uint8_t gauge_hub_port;
    bool gauge_ok;           /*!< Last read answered */
    uint8_t gauge_err;       /*!< dl_err_t of the last read */
    uint8_t gauge_er;        /*!< ER number when gauge_err == DL_ERR_DEVICE */
    int n_values;
    dl_value_t values[DL_RS1A_MAX_UNITS];
    int64_t gauge_time_us;   /*!< esp_timer time of `values` */
    uint32_t gauge_seq;      /*!< Incremented by every read that answered: a new `values` */
    uint32_t gauge_reads, gauge_fails;
    /* PLC */
    int plc_slot;
    uint8_t plc_hub_port;
    bool plc_ok;
    uint8_t plc_err;         /*!< mb_err_t of the last exchange */
    uint8_t plc_exception;
    uint16_t plc_regs[FIELD_PLC_READ_MAX]; /*!< From CONFIG_ROTARY_PLC_READ_ADDR */
    int64_t plc_time_us;
    uint32_t plc_seq;        /*!< Incremented by every exchange that answered: a new `plc_regs` */
    uint32_t plc_exchanges, plc_fails;
} field_status_t;

/** Start USB, the role probing and the two device tasks, and register the console commands. */
void field_start(void);

void field_read(field_status_t *out);

/**
 * Set the block written to the PLC at every exchange (rotary_io.h, RIO_W_*; the first
 * CONFIG_ROTARY_PLC_WRITE_COUNT words go out). The heartbeat word is overwritten by the PLC task.
 */
void field_plc_write(const uint16_t *w, int n);
