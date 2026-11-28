/*
 * A byte-stream port as the protocol drivers in this component see it (DL-RS1A, Modbus RTU).
 * The USB-RS232 cables (components/usb_serial) provide one; the board's RS485 UART could too.
 *
 * One user at a time: a protocol transaction (flush, write, read the answer) must not be
 * interleaved with another on the same port.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /** Send all `len` bytes. @return 0 on success, -1 if the port is closed or the write failed */
    int (*write)(void *ctx, const uint8_t *data, size_t len, uint32_t timeout_ms);
    /**
     * Wait up to `timeout_ms` for received bytes and copy up to `len` of them.
     * @return bytes copied (0 on time-out), -1 if the port is closed
     */
    int (*read)(void *ctx, uint8_t *data, size_t len, uint32_t timeout_ms);
    /** Drop everything received so far. */
    void (*flush_rx)(void *ctx);
    void *ctx;
} serial_port_t;

#ifdef __cplusplus
}
#endif
