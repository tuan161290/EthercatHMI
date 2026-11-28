/*
 * USB-RS232 cables on the P4's HS OTG port (USB3 "High Speed" Type-C, docs/BOARD.md 3.9), behind
 * one USB hub. Supported chip: Prolific PL2303 (VID 0x067B); esp-usb has no driver for it, so
 * pl2303.c drives it through the generic CDC-ACM host driver.
 *
 * Full Speed behind the hub: the P4's DWC core has no split transactions, so a Full Speed device
 * behind a High Speed hub does not work ("No Transaction Translator layer", IDF 5.5.4 docs
 * usb_host.rst:54; DWC config OTG_SINGLE_POINT = 1). The root port is therefore run as a Full Speed
 * only host (HCFG.FSLSSupp): a USB 2.0 hub then runs at Full Speed and needs no translator.
 * esp-usb 1.6.0 has this as usb_host_config_t.fsls_only, but it needs an IDF HAL that IDF 6.1 lacks
 * (USB_DWC_HAL_INIT_HAS_CONFIG); usb_serial.c sets the bit itself until then.
 *
 * Ports: each cable that enumerates gets the first free slot (0 .. USB_SERIAL_MAX_PORTS-1) and
 * keeps it until it is unplugged. A slot's `gen` counts its connections, so a user notices a
 * re-plug (and must set the line coding again).
 *
 * Threads: everything runs on core 0. Reads and writes may come from any task, one user per slot.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "serial_port.h"

#ifdef __cplusplus
extern "C" {
#endif

#define USB_SERIAL_MAX_PORTS 4

typedef struct {
    bool open;
    uint32_t gen;          /*!< Incremented on every connection to this slot */
    uint16_t vid, pid;
    uint16_t bcd_device;
    uint8_t dev_addr;
    uint8_t hub_port;      /*!< Port of the hub the cable is plugged into (1..), 0 = root port */
    char chip[12];         /*!< "PL2303HX", "PL2303HXN", "PL2303H" */
    uint32_t baud;         /*!< Line coding set last (0 = none yet) */
    uint8_t data_bits;
    char parity;           /*!< 'N', 'E', 'O' */
    uint8_t stop_bits;
    uint32_t rx_bytes, tx_bytes, rx_dropped;
    uint32_t rx_events;    /*!< Bulk IN transfers with data */
    uint32_t errors;       /*!< Transfer errors reported by the CDC-ACM driver */
    int last_error;        /*!< usb_transfer_status_t of the last one */
    uint32_t recoveries;   /*!< Re-opens after a transfer error */
    uint32_t state_events; /*!< Line status reports from the interrupt endpoint */
    uint16_t serial_state; /*!< Last of them (CDC SERIAL_STATE bitmap: DCD, DSR, break, ring, framing, parity, overrun) */
} usb_serial_info_t;

/**
 * Install the USB host library (Full Speed only root port, hubs), the CDC-ACM driver, and a task
 * that opens every PL2303 that enumerates. Call once, from core 0, after the HMI has its internal
 * RAM (app_core_start()).
 */
esp_err_t usb_serial_start(void);

/** @return false if `slot` is out of range; `out` then untouched */
bool usb_serial_info(int slot, usb_serial_info_t *out);

/** Set baud rate, data bits (5-8), parity ('N','E','O') and stop bits (1, 2). */
esp_err_t usb_serial_set_line(int slot, uint32_t baud, uint8_t data_bits, char parity, uint8_t stop_bits);

/** The slot as a serial_port_t (for dl_rs1a, modbus_rtu). Valid for the life of the program. */
const serial_port_t *usb_serial_port(int slot);

/** Root port state for the console: "FS only", "HS" ... */
const char *usb_serial_root_text(void);

/** Print a cable's counters and what the chip reports: line coding read back, flow control register. */
void usb_serial_print_info(int slot);

/** Print the HS USB core's port registers (console "usb regs"). */
void usb_serial_print_regs(void);

/** Log every change of the root port state from now on (console "usb trace on|off"). */
void usb_serial_trace(bool on);

#ifdef __cplusplus
}
#endif
