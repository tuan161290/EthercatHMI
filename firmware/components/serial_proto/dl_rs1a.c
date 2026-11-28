/*
 * Keyence DL-RS1A client (dl_rs1a.h). Manual: 96078E, GT2 edition ("DL p.N").
 */

#include "dl_rs1a.h"

#include <stdio.h>
#include <string.h>

static uint32_t timeout_of(const dl_rs1a_t *dl)
{
    return dl->timeout_ms ? dl->timeout_ms : 500;
}

/*
 * Read one answer line into dl->last_line (CR LF stripped). The unit always ends its answers
 * with CR LF (DL p.7). Bytes before the line that are only CR/LF are skipped.
 */
static dl_err_t read_line(dl_rs1a_t *dl, uint32_t timeout_ms)
{
    size_t n = 0;
    uint32_t waited = 0;
    const uint32_t step = 10;
    dl->last_line[0] = '\0';
    while (waited < timeout_ms) {
        uint8_t c;
        int r = dl->port->read(dl->port->ctx, &c, 1, step);
        if (r < 0) {
            return DL_ERR_PORT;
        }
        if (r == 0) {
            waited += step;
            continue;
        }
        if (c == '\n' || c == '\r') {
            if (n == 0) {
                continue;
            }
            if (c == '\n') {
                dl->last_line[n] = '\0';
                return DL_OK;
            }
            continue; /* CR: wait for the LF */
        }
        if (n + 1 < sizeof dl->last_line) {
            dl->last_line[n++] = (char)c;
        }
    }
    dl->last_line[n] = '\0';
    return DL_ERR_TIMEOUT;
}

/* Send `cmd` + CR LF and read the answer line. */
static dl_err_t transact(dl_rs1a_t *dl, const char *cmd)
{
    if (dl->port == NULL) {
        return DL_ERR_PORT;
    }
    char buf[96];
    int len = snprintf(buf, sizeof buf, "%s\r\n", cmd);
    if (len <= 0 || len >= (int)sizeof buf) {
        return DL_ERR_FORMAT;
    }
    dl->port->flush_rx(dl->port->ctx);
    if (dl->port->write(dl->port->ctx, (const uint8_t *)buf, (size_t)len, timeout_of(dl)) != 0) {
        return DL_ERR_PORT;
    }
    return read_line(dl, timeout_of(dl));
}

/* "ER,<cmd>,<nn>" (DL p.9). @return true if the line is an error answer (number saved). */
static bool is_error_answer(dl_rs1a_t *dl)
{
    const char *l = dl->last_line;
    if (strncmp(l, "ER,", 3) != 0) {
        return false;
    }
    const char *comma = strchr(l + 3, ',');
    int code = 0;
    if (comma && sscanf(comma + 1, "%d", &code) == 1 && code >= 0 && code <= 99) {
        dl->last_error = (uint8_t)code;
    } else {
        dl->last_error = 0xFF;
    }
    return true;
}

dl_value_t dl_rs1a_parse_value(const char *s, size_t len)
{
    dl_value_t v = { .state = DL_VAL_BAD, .value = 0 };
    while (len > 0 && *s == ' ') {
        s++;
        len--;
    }
    if (len < 2 || (s[0] != '+' && s[0] != '-')) {
        return v;
    }
    const bool neg = s[0] == '-';
    /* Special values (DL p.12). Checked on the text so a "-999.9998" is never taken as a height. */
    bool has_e = false, has_dash = false, all_nines = true, nines_then_8 = false;
    int digits = 0;
    for (size_t i = 1; i < len; i++) {
        char c = s[i];
        if (c == 'E') {
            has_e = true;
        } else if (c == '-') {
            has_dash = true;
        } else if (c >= '0' && c <= '9') {
            digits++;
            if (c != '9') {
                nines_then_8 = all_nines && c == '8' && i == len - 1;
                all_nines = false;
            }
        } else if (c != '.') {
            return v;
        }
    }
    if (has_e) {
        v.state = DL_VAL_ERROR;
        return v;
    }
    if (has_dash) {
        v.state = DL_VAL_INVALID;
        return v;
    }
    if (digits == 0) {
        return v;
    }
    if (all_nines) {
        v.state = neg ? DL_VAL_UNDER : DL_VAL_OVER;
        return v;
    }
    if (neg && nines_then_8) {
        v.state = DL_VAL_INVALID;
        return v;
    }
    /* Fixed point in 0.0001 units, whatever the number of decimals (unverified for non-GT2). */
    int64_t acc = 0;
    int decimals = -1;
    for (size_t i = 1; i < len; i++) {
        char c = s[i];
        if (c == '.') {
            if (decimals >= 0) {
                return v;
            }
            decimals = 0;
            continue;
        }
        if (decimals >= 4) {
            continue; /* more than 4 decimals: truncated */
        }
        acc = acc * 10 + (c - '0');
        if (decimals >= 0) {
            decimals++;
        }
        if (acc > 2000000000LL) {
            return v;
        }
    }
    if (decimals < 0) {
        decimals = 0;
    }
    for (; decimals < 4; decimals++) {
        acc *= 10;
    }
    if (acc > 2000000000LL) {
        return v;
    }
    v.state = DL_VAL_OK;
    v.value = (int32_t)(neg ? -acc : acc);
    return v;
}

dl_err_t dl_rs1a_read_all(dl_rs1a_t *dl, dl_value_t *vals, int max, int *n)
{
    if (n) {
        *n = 0;
    }
    dl_err_t err = transact(dl, "M0");
    if (err != DL_OK) {
        return err;
    }
    if (is_error_answer(dl)) {
        return DL_ERR_DEVICE;
    }
    /* "M0,<ID00>,<ID01>,...,<last ID>" (DL p.9) */
    const char *l = dl->last_line;
    if (strncmp(l, "M0,", 3) != 0) {
        return DL_ERR_FORMAT;
    }
    int count = 0;
    const char *p = l + 3;
    while (*p) {
        const char *end = strchr(p, ',');
        size_t flen = end ? (size_t)(end - p) : strlen(p);
        if (count < max && vals) {
            vals[count] = dl_rs1a_parse_value(p, flen);
        }
        count++;
        if (!end) {
            break;
        }
        p = end + 1;
    }
    if (n) {
        *n = count;
    }
    return count > 0 ? DL_OK : DL_ERR_FORMAT;
}

dl_err_t dl_rs1a_read(dl_rs1a_t *dl, int id, int data_no, char *out, size_t out_len)
{
    char cmd[24];
    snprintf(cmd, sizeof cmd, "SR,%02d,%03d", id, data_no);
    dl_err_t err = transact(dl, cmd);
    if (err != DL_OK) {
        return err;
    }
    if (is_error_answer(dl)) {
        return DL_ERR_DEVICE;
    }
    /* "SR,<id>,<data no>,<data>" (DL p.9) */
    size_t clen = strlen(cmd);
    if (strncmp(dl->last_line, cmd, clen) != 0 || dl->last_line[clen] != ',') {
        return DL_ERR_FORMAT;
    }
    if (out && out_len) {
        snprintf(out, out_len, "%s", dl->last_line + clen + 1);
    }
    return DL_OK;
}

dl_err_t dl_rs1a_write(dl_rs1a_t *dl, int id, int data_no, const char *data)
{
    char cmd[48];
    snprintf(cmd, sizeof cmd, "SW,%02d,%03d,%s", id, data_no, data);
    dl_err_t err = transact(dl, cmd);
    if (err != DL_OK) {
        return err;
    }
    if (is_error_answer(dl)) {
        return DL_ERR_DEVICE;
    }
    /* "SW,<id>,<data no>" (DL p.10) */
    char expect[16];
    snprintf(expect, sizeof expect, "SW,%02d,%03d", id, data_no);
    return strcmp(dl->last_line, expect) == 0 ? DL_OK : DL_ERR_FORMAT;
}

dl_err_t dl_rs1a_preset(dl_rs1a_t *dl, int id, bool reset)
{
    /* DL p.12-13, note *3: executed only on a change from 0 to 1 (preset) or 0 to 2 (reset). */
    dl_err_t err = dl_rs1a_write(dl, id, 50, "0");
    if (err != DL_OK) {
        return err;
    }
    return dl_rs1a_write(dl, id, 50, reset ? "2" : "1");
}

dl_err_t dl_rs1a_command(dl_rs1a_t *dl, const char *cmd, char *out, size_t out_len)
{
    dl_err_t err = transact(dl, cmd);
    if (out && out_len) {
        snprintf(out, out_len, "%s", dl->last_line);
    }
    if (err == DL_OK && is_error_answer(dl)) {
        return DL_ERR_DEVICE;
    }
    return err;
}

const char *dl_rs1a_err_text(dl_err_t err)
{
    switch (err) {
    case DL_OK: return "OK";
    case DL_ERR_PORT: return "port closed";
    case DL_ERR_TIMEOUT: return "no answer";
    case DL_ERR_FORMAT: return "unexpected answer";
    case DL_ERR_DEVICE: return "error answer";
    }
    return "?";
}

const char *dl_rs1a_device_error_text(uint8_t code)
{
    /* DL p.14 */
    switch (code) {
    case 0: return "invalid command";
    case 2: return "amplifier communication time-out";
    case 20: return "data length error";
    case 21: return "number of parameters error";
    case 22: return "parameter error";
    case 29: return "RS-232C communication error (settings?)";
    case 65: return "ID number error";
    case 66: return "expansion line error";
    case 67: return "write control error (R/W switch on R)";
    }
    return "unknown error number";
}

const char *dl_rs1a_value_text(uint8_t state)
{
    switch (state) {
    case DL_VAL_OK: return "OK";
    case DL_VAL_ERROR: return "amplifier error";
    case DL_VAL_OVER: return "over range";
    case DL_VAL_UNDER: return "under range";
    case DL_VAL_INVALID: return "no value (------)";
    case DL_VAL_BAD: return "unreadable";
    }
    return "?";
}
