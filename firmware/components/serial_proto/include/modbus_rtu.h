/*
 * Modbus RTU master over a serial_port_t (Modbus Application Protocol V1.1b3 and Modbus over
 * Serial Line V1.02, modbus.org).
 *
 * Framing over USB: the request goes out in one write, so it leaves the cable as one frame. The
 * answer is read until the length its function code implies, so the 3.5-character silence that
 * ends an RTU frame is never timed (a USB-RS232 cable delivers bytes in 1 ms USB frames, too
 * coarse to see it). `gap_ms` keeps a pause between transactions instead.
 *
 * Addresses are the protocol's 0-based register numbers: holding register 40001 is address 0.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "serial_port.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MB_MAX_REGS_READ  125  /*!< FC03/04 limit */
#define MB_MAX_REGS_WRITE 123  /*!< FC16 limit */
#define MB_MAX_BITS_READ  2000 /*!< FC01/02 limit */

typedef enum {
    MB_OK = 0,
    MB_ERR_PORT,       /*!< Port closed or write failed */
    MB_ERR_TIMEOUT,    /*!< No (complete) answer */
    MB_ERR_CRC,
    MB_ERR_FRAME,      /*!< Wrong slave, function, length or echo */
    MB_ERR_EXCEPTION,  /*!< Exception answer; code in modbus_rtu_t.last_exception */
    MB_ERR_ARG,
} mb_err_t;

typedef struct {
    const serial_port_t *port;
    uint32_t timeout_ms;      /*!< Answer time-out; 0 = 300 ms */
    uint32_t gap_ms;          /*!< Pause before each request; 0 = none */
    uint8_t last_exception;   /*!< 1 illegal function, 2 illegal address, 3 illegal value, 4 device failure ... */
    uint32_t n_ok, n_timeout, n_crc, n_frame, n_exception; /*!< Statistics */
} modbus_rtu_t;

mb_err_t mb_read_holding(modbus_rtu_t *mb, uint8_t slave, uint16_t addr, uint16_t n, uint16_t *out);  /* FC03 */
mb_err_t mb_read_input(modbus_rtu_t *mb, uint8_t slave, uint16_t addr, uint16_t n, uint16_t *out);    /* FC04 */
/** FC01 / FC02: bit i of the result is out[i / 8] bit (i % 8) */
mb_err_t mb_read_coils(modbus_rtu_t *mb, uint8_t slave, uint16_t addr, uint16_t n, uint8_t *out);
mb_err_t mb_read_discrete(modbus_rtu_t *mb, uint8_t slave, uint16_t addr, uint16_t n, uint8_t *out);
mb_err_t mb_write_coil(modbus_rtu_t *mb, uint8_t slave, uint16_t addr, bool on);                       /* FC05 */
mb_err_t mb_write_register(modbus_rtu_t *mb, uint8_t slave, uint16_t addr, uint16_t value);            /* FC06 */
mb_err_t mb_write_registers(modbus_rtu_t *mb, uint8_t slave, uint16_t addr, uint16_t n, const uint16_t *values); /* FC16 */

uint16_t mb_crc16(const uint8_t *data, size_t len);
const char *mb_err_text(mb_err_t err);
const char *mb_exception_text(uint8_t code);

#ifdef __cplusplus
}
#endif
