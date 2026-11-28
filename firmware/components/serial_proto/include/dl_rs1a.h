/*
 * Keyence DL-RS1A RS-232C communication unit, the sensor amplifiers behind it read as a height
 * gauge. Source: "RS-232C Communication Unit DL-RS1A User's Manual (GT2 Edition)", 96078E
 * (Keyence, 2010), cited below as "DL p.N".
 *
 * Serial settings come from the DIP switches on the unit (DL p.2): 2400-38400 bit/s (default
 * 9600), 7 or 8 data bits (default 8), parity none/even/odd (default none), 1 stop bit. A change
 * takes effect after a power cycle. The unit answers in ASCII lines ended by CR LF (DL p.7), and
 * the next command may only be sent after the answer to the previous one (DL p.14).
 *
 * Values have the form "+012.3456" (sign, 3 integer digits, 4 decimals: mm for GT2; DL p.11).
 * The IL edition of the manual (laser sensors) was not read: its format is unverified, so the
 * parser accepts any number of digits and decimals.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "serial_port.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DL_RS1A_MAX_UNITS 15  /*!< Main unit + 14 expansion units (DL p.4) */

typedef enum {
    DL_OK = 0,
    DL_ERR_PORT,      /*!< Port closed or write failed */
    DL_ERR_TIMEOUT,   /*!< No complete answer within the time-out */
    DL_ERR_FORMAT,    /*!< Answer that is neither the expected response nor "ER,..." */
    DL_ERR_DEVICE,    /*!< "ER,<cmd>,<nn>" answer; the number is in dl_rs1a_t.last_error */
} dl_err_t;

typedef enum {
    DL_VAL_OK,
    DL_VAL_ERROR,     /*!< "+EEE.EEEE": the amplifier is in an error state (DL p.12) */
    DL_VAL_OVER,      /*!< "+999.9999": above the detection range */
    DL_VAL_UNDER,     /*!< "-999.9999": below the detection range */
    DL_VAL_INVALID,   /*!< "-999.9998": the amplifier shows "------" (hold mode), or an ID out of range */
    DL_VAL_BAD,       /*!< Text that does not parse as a value */
} dl_val_state_t;

typedef struct {
    uint8_t state;    /*!< dl_val_state_t */
    int32_t value;    /*!< In units of 0.0001 (0.1 um for a GT2 in mm); valid when state == DL_VAL_OK */
} dl_value_t;

typedef struct {
    const serial_port_t *port;
    uint32_t timeout_ms;   /*!< Answer time-out; 0 = 500 ms (DL p.14: "within 500 ms") */
    uint8_t last_error;    /*!< Error number of the last "ER" answer (DL p.14: 00, 02, 20-22, 29, 65-67) */
    char last_line[200];   /*!< Last answer, without CR LF (for the console) */
} dl_rs1a_t;

/**
 * "M0": the buffered value of every amplifier (DL p.9). Fills up to `max` values.
 * @param[out] n number of values in the answer (may exceed `max`; the rest are dropped)
 */
dl_err_t dl_rs1a_read_all(dl_rs1a_t *dl, dl_value_t *vals, int max, int *n);

/** "SR,<id>,<data no>": read one data number of one amplifier as text (DL p.9). */
dl_err_t dl_rs1a_read(dl_rs1a_t *dl, int id, int data_no, char *out, size_t out_len);

/** "SW,<id>,<data no>,<data>": write a setting (DL p.10; needs the R/W switch on RW). */
dl_err_t dl_rs1a_write(dl_rs1a_t *dl, int id, int data_no, const char *data);

/**
 * Preset (data number 050, DL p.12): writes 0 then 1, since the amplifier only acts on a change
 * from 0 to 1. `reset` writes 0 then 2 (preset reset).
 */
dl_err_t dl_rs1a_preset(dl_rs1a_t *dl, int id, bool reset);

/** Send one raw command line (CR LF added) and return the answer line. For the console. */
dl_err_t dl_rs1a_command(dl_rs1a_t *dl, const char *cmd, char *out, size_t out_len);

/** Parse one value field ("+012.3456"). Exposed for the self-test. */
dl_value_t dl_rs1a_parse_value(const char *s, size_t len);

const char *dl_rs1a_err_text(dl_err_t err);
/** Meaning of an "ER" error number (DL p.14). */
const char *dl_rs1a_device_error_text(uint8_t code);
const char *dl_rs1a_value_text(uint8_t state);

#ifdef __cplusplus
}
#endif
