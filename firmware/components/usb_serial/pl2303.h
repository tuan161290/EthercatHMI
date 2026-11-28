/*
 * Prolific PL2303 USB-serial bridge on top of the CDC-ACM host driver (opened as a vendor
 * specific device: interface 0, class 0xFF, bulk IN/OUT plus an interrupt IN for line status).
 *
 * The requests are Prolific's vendor protocol as used by the open-source drivers (Linux
 * drivers/usb/serial/pl2303.c; no Prolific datasheet in this repo). Unverified on this board.
 */

#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "usb/cdc_acm_host.h"

#define PL2303_VID 0x067B

typedef enum {
    PL2303_TYPE_H,    /*!< Original PL2303 (H): device class 0x02 or EP0 size != 64 */
    PL2303_TYPE_HX,   /*!< HX, HXA, HXD, TA, TB, EA, RA ... (vendor request 0x01) */
    PL2303_TYPE_HXN,  /*!< G series (GC, GB, GT, GL, GE, GS): vendor requests 0x80/0x81 */
} pl2303_type_t;

/**
 * Tell the type apart. The H type follows from the device descriptor; HX and HXN are told apart
 * by a status read that only the HX family answers (an HXN stalls it).
 */
pl2303_type_t pl2303_detect(cdc_acm_dev_hdl_t h, uint8_t b_device_class, uint8_t b_max_packet0);

/** Vendor start-up sequence and data pipe reset; flow control off. */
esp_err_t pl2303_init(cdc_acm_dev_hdl_t h, pl2303_type_t type);

/** SET_LINE_CODING (CDC request 0x20 on interface 0), then DTR and RTS on. */
esp_err_t pl2303_set_line(cdc_acm_dev_hdl_t h, uint32_t baud, uint8_t data_bits, char parity, uint8_t stop_bits);

const char *pl2303_type_name(pl2303_type_t type);

/** GET_LINE_CODING (CDC request 0x21): dwDTERate LE, bCharFormat, bParityType, bDataBits. */
esp_err_t pl2303_get_line(cdc_acm_dev_hdl_t h, uint8_t lc[7]);

/** Flow control register as the chip holds it (HX: register 0, HXN: register 0x0A). */
esp_err_t pl2303_read_flow(cdc_acm_dev_hdl_t h, pl2303_type_t type, uint8_t *val);
