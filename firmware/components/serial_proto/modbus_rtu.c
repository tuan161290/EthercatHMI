/*
 * Modbus RTU master (modbus_rtu.h).
 */

#include "modbus_rtu.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define MB_ADU_MAX 256

uint16_t mb_crc16(const uint8_t *data, size_t len)
{
    /* CRC-16/MODBUS: polynomial 0xA001 (reflected 0x8005), initial 0xFFFF, low byte sent first. */
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
        }
    }
    return crc;
}

static uint32_t timeout_of(const modbus_rtu_t *mb)
{
    return mb->timeout_ms ? mb->timeout_ms : 300;
}

/* Read exactly `len` bytes, or time out. The time-out restarts with every byte received. */
static mb_err_t read_exact(modbus_rtu_t *mb, uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    size_t got = 0;
    while (got < len) {
        int r = mb->port->read(mb->port->ctx, buf + got, len - got, timeout_ms);
        if (r < 0) {
            return MB_ERR_PORT;
        }
        if (r == 0) {
            return MB_ERR_TIMEOUT;
        }
        got += (size_t)r;
    }
    return MB_OK;
}

static mb_err_t count(modbus_rtu_t *mb, mb_err_t err)
{
    switch (err) {
    case MB_OK: mb->n_ok++; break;
    case MB_ERR_TIMEOUT: mb->n_timeout++; break;
    case MB_ERR_CRC: mb->n_crc++; break;
    case MB_ERR_FRAME: mb->n_frame++; break;
    case MB_ERR_EXCEPTION: mb->n_exception++; break;
    default: break;
    }
    return err;
}

/*
 * One transaction. `req` holds slave, function and data (no CRC; room for 2 more bytes).
 * `rsp_len` is the length of a normal answer without CRC; the answer (without CRC) is left in `rsp`.
 */
static mb_err_t transact(modbus_rtu_t *mb, uint8_t *req, size_t req_len, uint8_t *rsp, size_t rsp_len)
{
    if (mb->port == NULL || req_len + 2 > MB_ADU_MAX || rsp_len + 2 > MB_ADU_MAX) {
        return MB_ERR_ARG;
    }
    if (mb->gap_ms) {
        vTaskDelay(pdMS_TO_TICKS(mb->gap_ms) ? pdMS_TO_TICKS(mb->gap_ms) : 1);
    }
    uint16_t crc = mb_crc16(req, req_len);
    req[req_len] = (uint8_t)(crc & 0xFF);
    req[req_len + 1] = (uint8_t)(crc >> 8);

    mb->port->flush_rx(mb->port->ctx);
    if (mb->port->write(mb->port->ctx, req, req_len + 2, timeout_of(mb)) != 0) {
        return MB_ERR_PORT;
    }
    if (req[0] == 0) {
        return count(mb, MB_OK); /* broadcast: no answer */
    }

    /* Slave address and function code first: they tell whether it is an exception answer. */
    mb_err_t err = read_exact(mb, rsp, 2, timeout_of(mb));
    if (err != MB_OK) {
        return count(mb, err);
    }
    /* Inter-byte time-out: the rest arrives within a few USB frames at any baud rate >= 2400. */
    const uint32_t inter_ms = 50;
    size_t total;
    if (rsp[1] == (req[1] | 0x80)) {
        total = 3; /* slave, function | 0x80, exception code */
    } else {
        total = rsp_len;
    }
    err = read_exact(mb, rsp + 2, total, inter_ms); /* the rest of the answer (total - 2) + CRC (2) */
    if (err != MB_OK) {
        return count(mb, err);
    }
    uint16_t got_crc = (uint16_t)(rsp[total] | (rsp[total + 1] << 8));
    if (mb_crc16(rsp, total) != got_crc) {
        return count(mb, MB_ERR_CRC);
    }
    if (rsp[0] != req[0]) {
        return count(mb, MB_ERR_FRAME);
    }
    if (rsp[1] == (req[1] | 0x80)) {
        mb->last_exception = rsp[2];
        return count(mb, MB_ERR_EXCEPTION);
    }
    if (rsp[1] != req[1]) {
        return count(mb, MB_ERR_FRAME);
    }
    return MB_OK; /* counted by the caller after it checked the payload */
}

static mb_err_t read_regs(modbus_rtu_t *mb, uint8_t fc, uint8_t slave, uint16_t addr, uint16_t n, uint16_t *out)
{
    if (n == 0 || n > MB_MAX_REGS_READ || out == NULL || slave == 0) {
        return MB_ERR_ARG;
    }
    uint8_t req[8] = { slave, fc, addr >> 8, addr & 0xFF, n >> 8, n & 0xFF };
    uint8_t rsp[MB_ADU_MAX];
    mb_err_t err = transact(mb, req, 6, rsp, 3 + 2u * n);
    if (err != MB_OK) {
        return err;
    }
    if (rsp[2] != 2 * n) {
        return count(mb, MB_ERR_FRAME);
    }
    for (uint16_t i = 0; i < n; i++) {
        out[i] = (uint16_t)((rsp[3 + 2 * i] << 8) | rsp[4 + 2 * i]);
    }
    return count(mb, MB_OK);
}

static mb_err_t read_bits(modbus_rtu_t *mb, uint8_t fc, uint8_t slave, uint16_t addr, uint16_t n, uint8_t *out)
{
    if (n == 0 || n > MB_MAX_BITS_READ || out == NULL || slave == 0) {
        return MB_ERR_ARG;
    }
    const uint8_t bytes = (uint8_t)((n + 7) / 8);
    uint8_t req[8] = { slave, fc, addr >> 8, addr & 0xFF, n >> 8, n & 0xFF };
    uint8_t rsp[MB_ADU_MAX];
    mb_err_t err = transact(mb, req, 6, rsp, 3u + bytes);
    if (err != MB_OK) {
        return err;
    }
    if (rsp[2] != bytes) {
        return count(mb, MB_ERR_FRAME);
    }
    memcpy(out, rsp + 3, bytes);
    return count(mb, MB_OK);
}

/* FC05, FC06: the answer echoes the request. */
static mb_err_t write_single(modbus_rtu_t *mb, uint8_t fc, uint8_t slave, uint16_t addr, uint16_t value)
{
    uint8_t req[8] = { slave, fc, addr >> 8, addr & 0xFF, value >> 8, value & 0xFF };
    uint8_t rsp[MB_ADU_MAX];
    mb_err_t err = transact(mb, req, 6, rsp, 6);
    if (err != MB_OK || slave == 0) {
        return err;
    }
    if (memcmp(rsp, req, 6) != 0) {
        return count(mb, MB_ERR_FRAME);
    }
    return count(mb, MB_OK);
}

mb_err_t mb_read_holding(modbus_rtu_t *mb, uint8_t slave, uint16_t addr, uint16_t n, uint16_t *out)
{
    return read_regs(mb, 0x03, slave, addr, n, out);
}

mb_err_t mb_read_input(modbus_rtu_t *mb, uint8_t slave, uint16_t addr, uint16_t n, uint16_t *out)
{
    return read_regs(mb, 0x04, slave, addr, n, out);
}

mb_err_t mb_read_coils(modbus_rtu_t *mb, uint8_t slave, uint16_t addr, uint16_t n, uint8_t *out)
{
    return read_bits(mb, 0x01, slave, addr, n, out);
}

mb_err_t mb_read_discrete(modbus_rtu_t *mb, uint8_t slave, uint16_t addr, uint16_t n, uint8_t *out)
{
    return read_bits(mb, 0x02, slave, addr, n, out);
}

mb_err_t mb_write_coil(modbus_rtu_t *mb, uint8_t slave, uint16_t addr, bool on)
{
    return write_single(mb, 0x05, slave, addr, on ? 0xFF00 : 0x0000);
}

mb_err_t mb_write_register(modbus_rtu_t *mb, uint8_t slave, uint16_t addr, uint16_t value)
{
    return write_single(mb, 0x06, slave, addr, value);
}

mb_err_t mb_write_registers(modbus_rtu_t *mb, uint8_t slave, uint16_t addr, uint16_t n, const uint16_t *values)
{
    if (n == 0 || n > MB_MAX_REGS_WRITE || values == NULL) {
        return MB_ERR_ARG;
    }
    uint8_t req[MB_ADU_MAX];
    req[0] = slave;
    req[1] = 0x10;
    req[2] = addr >> 8;
    req[3] = addr & 0xFF;
    req[4] = n >> 8;
    req[5] = n & 0xFF;
    req[6] = (uint8_t)(2 * n);
    for (uint16_t i = 0; i < n; i++) {
        req[7 + 2 * i] = values[i] >> 8;
        req[8 + 2 * i] = values[i] & 0xFF;
    }
    uint8_t rsp[MB_ADU_MAX];
    mb_err_t err = transact(mb, req, 7u + 2u * n, rsp, 6);
    if (err != MB_OK || slave == 0) {
        return err;
    }
    if (memcmp(rsp, req, 6) != 0) {
        return count(mb, MB_ERR_FRAME);
    }
    return count(mb, MB_OK);
}

const char *mb_err_text(mb_err_t err)
{
    switch (err) {
    case MB_OK: return "OK";
    case MB_ERR_PORT: return "port closed";
    case MB_ERR_TIMEOUT: return "no answer";
    case MB_ERR_CRC: return "CRC error";
    case MB_ERR_FRAME: return "bad frame";
    case MB_ERR_EXCEPTION: return "exception";
    case MB_ERR_ARG: return "bad argument";
    }
    return "?";
}

const char *mb_exception_text(uint8_t code)
{
    switch (code) {
    case 1: return "illegal function";
    case 2: return "illegal data address";
    case 3: return "illegal data value";
    case 4: return "slave device failure";
    case 5: return "acknowledge";
    case 6: return "slave device busy";
    case 8: return "memory parity error";
    case 10: return "gateway path unavailable";
    case 11: return "gateway target failed to respond";
    }
    return "unknown exception";
}
