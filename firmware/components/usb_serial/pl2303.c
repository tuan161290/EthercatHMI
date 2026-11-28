/*
 * Prolific PL2303 over the CDC-ACM host driver (pl2303.h).
 */

#include "pl2303.h"

#include "esp_check.h"
#include "esp_log.h"

static const char *TAG = "pl2303";

/* Request types (USB 2.0 table 9-2): vendor IN/OUT to the device, class OUT/IN to interface 0. */
#define RT_VENDOR_IN   0xC0
#define RT_VENDOR_OUT  0x40
#define RT_CLASS_OUT   0x21

/* Vendor requests: HX family read 0x01 / write 0x01, HXN read 0x81 / write 0x80. */
#define VREQ_HX        0x01
#define VREQ_HXN_READ  0x81
#define VREQ_HXN_WRITE 0x80

/* CDC PSTN requests (CDC PSTN 1.2 table 13), which the PL2303 answers like an ACM device. */
#define CDC_SET_LINE_CODING        0x20
#define CDC_SET_CONTROL_LINE_STATE 0x22

/* Registers. HX: flow control in register 0, bits 4-7 (0 = none); data pipes reset by writing
 * registers 8 and 9. HXN: flow control register 0x0A, bits 2-4 (0x1C = none); reset register 0x07
 * (bit 0 upstream, bit 1 downstream). HX status register 0x8080 is the type probe. */
#define HX_FLOW_REG       0x00
#define HX_FLOW_MASK      0xF0
#define HX_STATUS_REG     0x8080
#define HXN_FLOW_REG      0x0A
#define HXN_FLOW_MASK     0x1C
#define HXN_FLOW_NONE     0x1C
#define HXN_RESET_REG     0x07
#define HXN_RESET_PIPES   0x03

static esp_err_t vread(cdc_acm_dev_hdl_t h, pl2303_type_t t, uint16_t value, uint8_t *out)
{
    uint8_t req = (t == PL2303_TYPE_HXN) ? VREQ_HXN_READ : VREQ_HX;
    return cdc_acm_host_send_custom_request(h, RT_VENDOR_IN, req, value, 0, 1, out);
}

static esp_err_t vwrite(cdc_acm_dev_hdl_t h, pl2303_type_t t, uint16_t value, uint16_t index)
{
    uint8_t req = (t == PL2303_TYPE_HXN) ? VREQ_HXN_WRITE : VREQ_HX;
    return cdc_acm_host_send_custom_request(h, RT_VENDOR_OUT, req, value, index, 0, NULL);
}

/* Read-modify-write of a register. The HX family reads register r at r | 0x80. */
static esp_err_t update_reg(cdc_acm_dev_hdl_t h, pl2303_type_t t, uint8_t reg, uint8_t mask, uint8_t val)
{
    uint8_t cur = 0;
    uint16_t raddr = (t == PL2303_TYPE_HXN) ? reg : (uint16_t)(reg | 0x80);
    ESP_RETURN_ON_ERROR(vread(h, t, raddr, &cur), TAG, "read reg 0x%02x", reg);
    uint8_t next = (uint8_t)((cur & ~mask) | (val & mask));
    if (next == cur) {
        return ESP_OK;
    }
    return vwrite(h, t, reg, next);
}

pl2303_type_t pl2303_detect(cdc_acm_dev_hdl_t h, uint8_t b_device_class, uint8_t b_max_packet0)
{
    if (b_device_class == 0x02 || b_max_packet0 != 64) {
        return PL2303_TYPE_H;
    }
    uint8_t st = 0;
    if (cdc_acm_host_send_custom_request(h, RT_VENDOR_IN, VREQ_HX, HX_STATUS_REG, 0, 1, &st) != ESP_OK) {
        return PL2303_TYPE_HXN; /* the G series stalls the HX status read */
    }
    return PL2303_TYPE_HX;
}

esp_err_t pl2303_init(cdc_acm_dev_hdl_t h, pl2303_type_t t)
{
    if (t != PL2303_TYPE_HXN) {
        /* Vendor start-up sequence of the H/HX family. The reads are part of the sequence. */
        uint8_t b;
        ESP_RETURN_ON_ERROR(vread(h, t, 0x8484, &b), TAG, "init 1");
        ESP_RETURN_ON_ERROR(vwrite(h, t, 0x0404, 0), TAG, "init 2");
        ESP_RETURN_ON_ERROR(vread(h, t, 0x8484, &b), TAG, "init 3");
        ESP_RETURN_ON_ERROR(vread(h, t, 0x8383, &b), TAG, "init 4");
        ESP_RETURN_ON_ERROR(vread(h, t, 0x8484, &b), TAG, "init 5");
        ESP_RETURN_ON_ERROR(vwrite(h, t, 0x0404, 1), TAG, "init 6");
        ESP_RETURN_ON_ERROR(vread(h, t, 0x8484, &b), TAG, "init 7");
        ESP_RETURN_ON_ERROR(vread(h, t, 0x8383, &b), TAG, "init 8");
        ESP_RETURN_ON_ERROR(vwrite(h, t, 0, 1), TAG, "init 9");
        ESP_RETURN_ON_ERROR(vwrite(h, t, 1, 0), TAG, "init 10");
        ESP_RETURN_ON_ERROR(vwrite(h, t, 2, (t == PL2303_TYPE_H) ? 0x24 : 0x44), TAG, "init 11");
        if (t == PL2303_TYPE_HX) {
            /* Reset the data pipes. */
            ESP_RETURN_ON_ERROR(vwrite(h, t, 8, 0), TAG, "reset 8");
            ESP_RETURN_ON_ERROR(vwrite(h, t, 9, 0), TAG, "reset 9");
        }
        if (t != PL2303_TYPE_H) {
            ESP_RETURN_ON_ERROR(update_reg(h, t, HX_FLOW_REG, HX_FLOW_MASK, 0), TAG, "flow off");
        }
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(vwrite(h, t, HXN_RESET_REG, HXN_RESET_PIPES), TAG, "HXN reset");
    return update_reg(h, t, HXN_FLOW_REG, HXN_FLOW_MASK, HXN_FLOW_NONE);
}

esp_err_t pl2303_set_line(cdc_acm_dev_hdl_t h, uint32_t baud, uint8_t data_bits, char parity, uint8_t stop_bits)
{
    ESP_RETURN_ON_FALSE(baud >= 75 && baud <= 12000000, ESP_ERR_INVALID_ARG, TAG, "baud %lu", (unsigned long)baud);
    ESP_RETURN_ON_FALSE(data_bits >= 5 && data_bits <= 8, ESP_ERR_INVALID_ARG, TAG, "data bits %u", data_bits);
    uint8_t par;
    switch (parity) {
    case 'N': case 'n': par = 0; break;
    case 'O': case 'o': par = 1; break;
    case 'E': case 'e': par = 2; break;
    default: return ESP_ERR_INVALID_ARG;
    }
    ESP_RETURN_ON_FALSE(stop_bits == 1 || stop_bits == 2, ESP_ERR_INVALID_ARG, TAG, "stop bits %u", stop_bits);
    /* Line coding structure (CDC PSTN 1.2 table 17): dwDTERate LE, bCharFormat (0 = 1 stop bit,
     * 2 = 2), bParityType (0 none, 1 odd, 2 even), bDataBits. Standard rates are taken as is. */
    uint8_t lc[7] = {
        (uint8_t)baud, (uint8_t)(baud >> 8), (uint8_t)(baud >> 16), (uint8_t)(baud >> 24),
        (uint8_t)(stop_bits == 2 ? 2 : 0), par, data_bits,
    };
    ESP_RETURN_ON_ERROR(cdc_acm_host_send_custom_request(h, RT_CLASS_OUT, CDC_SET_LINE_CODING, 0, 0, sizeof lc, lc),
                        TAG, "line coding");
    /* DTR (bit 0) and RTS (bit 1) on: some RS-232 devices only talk when they see DTR. */
    return cdc_acm_host_send_custom_request(h, RT_CLASS_OUT, CDC_SET_CONTROL_LINE_STATE, 0x0003, 0, 0, NULL);
}

esp_err_t pl2303_get_line(cdc_acm_dev_hdl_t h, uint8_t lc[7])
{
    return cdc_acm_host_send_custom_request(h, 0xA1, 0x21, 0, 0, 7, lc);
}

esp_err_t pl2303_read_flow(cdc_acm_dev_hdl_t h, pl2303_type_t type, uint8_t *val)
{
    if (type == PL2303_TYPE_HXN) {
        return vread(h, type, HXN_FLOW_REG, val);
    }
    return vread(h, type, HX_FLOW_REG | 0x80, val);
}

const char *pl2303_type_name(pl2303_type_t type)
{
    switch (type) {
    case PL2303_TYPE_H: return "PL2303H";
    case PL2303_TYPE_HX: return "PL2303HX";
    case PL2303_TYPE_HXN: return "PL2303HXN";
    }
    return "PL2303?";
}
