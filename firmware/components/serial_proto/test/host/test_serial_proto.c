/*
 * Host test of serial_proto (DL-RS1A client, Modbus RTU master) against a scripted port.
 * Run: python firmware/tools/serial_proto_test.py
 */

#include <stdio.h>
#include <string.h>
#include "dl_rs1a.h"
#include "modbus_rtu.h"

static int s_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); s_fail++; } } while (0)

/* Scripted port: each write loads the next answer; reads hand it out a few bytes at a time. */
typedef struct {
    const uint8_t *answers[8];
    size_t lens[8];
    int n, next;
    uint8_t rx[512];
    size_t rx_len, rx_pos;
    uint8_t tx[512];
    size_t tx_len;
} fake_t;

static int f_write(void *ctx, const uint8_t *d, size_t len, uint32_t t)
{
    fake_t *f = ctx;
    (void)t;
    memcpy(f->tx + f->tx_len, d, len);
    f->tx_len += len;
    if (f->next < f->n) {
        memcpy(f->rx, f->answers[f->next], f->lens[f->next]);
        f->rx_len = f->lens[f->next];
        f->rx_pos = 0;
        f->next++;
    }
    return 0;
}

static int f_read(void *ctx, uint8_t *d, size_t len, uint32_t t)
{
    fake_t *f = ctx;
    (void)t;
    size_t avail = f->rx_len - f->rx_pos;
    if (avail == 0) {
        return 0;
    }
    if (len > 3) {
        len = 3; /* in pieces, as USB packets arrive */
    }
    if (len > avail) {
        len = avail;
    }
    memcpy(d, f->rx + f->rx_pos, len);
    f->rx_pos += len;
    return (int)len;
}

static void f_flush(void *ctx)
{
    fake_t *f = ctx;
    f->rx_pos = f->rx_len;
}

static fake_t s_f;
static serial_port_t s_port = { f_write, f_read, f_flush, &s_f };

static void script(const char *a0, const char *a1)
{
    memset(&s_f, 0, sizeof s_f);
    const char *a[2] = { a0, a1 };
    for (int i = 0; i < 2; i++) {
        if (a[i]) {
            s_f.answers[s_f.n] = (const uint8_t *)a[i];
            s_f.lens[s_f.n] = strlen(a[i]);
            s_f.n++;
        }
    }
}

static void script_bin(const uint8_t *a, size_t len)
{
    memset(&s_f, 0, sizeof s_f);
    s_f.answers[0] = a;
    s_f.lens[0] = len;
    s_f.n = len ? 1 : 0;
}

static dl_value_t parse(const char *s)
{
    return dl_rs1a_parse_value(s, strlen(s));
}

static void test_parse(void)
{
    dl_value_t v;
    v = parse("+012.3456"); CHECK(v.state == DL_VAL_OK && v.value == 123456);
    v = parse("-000.0010"); CHECK(v.state == DL_VAL_OK && v.value == -10);
    v = parse("+000.0000"); CHECK(v.state == DL_VAL_OK && v.value == 0);
    v = parse("-199.9999"); CHECK(v.state == DL_VAL_OK && v.value == -1999999);
    v = parse("+12.345");   CHECK(v.state == DL_VAL_OK && v.value == 123450);
    v = parse("+EEE.EEEE"); CHECK(v.state == DL_VAL_ERROR);
    v = parse("+999.9999"); CHECK(v.state == DL_VAL_OVER);
    v = parse("-999.9999"); CHECK(v.state == DL_VAL_UNDER);
    v = parse("-999.9998"); CHECK(v.state == DL_VAL_INVALID);
    v = parse("+999.9998"); CHECK(v.state == DL_VAL_OK && v.value == 9999998);
    v = parse("-------");   CHECK(v.state == DL_VAL_INVALID);
    v = parse("12.3");      CHECK(v.state == DL_VAL_BAD);
    v = parse("+1x.3");     CHECK(v.state == DL_VAL_BAD);
}

static void test_dl(void)
{
    dl_rs1a_t dl = { .port = &s_port };
    dl_value_t vals[4];
    int n = 0;

    script("M0,+001.2345,-000.5000\r\n", NULL);
    CHECK(dl_rs1a_read_all(&dl, vals, 4, &n) == DL_OK);
    CHECK(n == 2 && vals[0].value == 12345 && vals[1].value == -5000);
    CHECK(s_f.tx_len == 4 && memcmp(s_f.tx, "M0\r\n", 4) == 0);

    script("ER,M0,02\r\n", NULL);
    CHECK(dl_rs1a_read_all(&dl, vals, 4, &n) == DL_ERR_DEVICE && dl.last_error == 2);

    script(NULL, NULL);
    dl.timeout_ms = 30;
    CHECK(dl_rs1a_read_all(&dl, vals, 4, &n) == DL_ERR_TIMEOUT);

    script("SW,00,050\r\n", "SW,00,050\r\n");
    CHECK(dl_rs1a_preset(&dl, 0, false) == DL_OK);
    CHECK(s_f.tx_len == 26 && memcmp(s_f.tx, "SW,00,050,0\r\nSW,00,050,1\r\n", 26) == 0);

    script("SR,00,101,2\r\n", NULL);
    char out[16];
    CHECK(dl_rs1a_read(&dl, 0, 101, out, sizeof out) == DL_OK && strcmp(out, "2") == 0);

    script("garbage\r\n", NULL);
    CHECK(dl_rs1a_read_all(&dl, vals, 4, &n) == DL_ERR_FORMAT);
}

static size_t with_crc(uint8_t *b, size_t len)
{
    uint16_t c = mb_crc16(b, len);
    b[len] = (uint8_t)c;
    b[len + 1] = (uint8_t)(c >> 8);
    return len + 2;
}

static void test_modbus(void)
{
    /* Read request 01 03 00 00 00 0A has the CRC C5 CD (low byte first). */
    const uint8_t req[] = { 0x01, 0x03, 0x00, 0x00, 0x00, 0x0A };
    uint16_t c = mb_crc16(req, sizeof req);
    CHECK((c & 0xFF) == 0xC5 && (c >> 8) == 0xCD);

    modbus_rtu_t mb = { .port = &s_port, .timeout_ms = 20 };
    uint16_t regs[4];

    uint8_t a1[16] = { 0x01, 0x03, 0x04, 0x00, 0x0A, 0x01, 0x02 };
    script_bin(a1, with_crc(a1, 7));
    CHECK(mb_read_holding(&mb, 1, 0x10, 2, regs) == MB_OK && regs[0] == 10 && regs[1] == 0x0102);
    CHECK(s_f.tx_len == 8 && s_f.tx[0] == 1 && s_f.tx[1] == 3 && s_f.tx[3] == 0x10 && s_f.tx[5] == 2);

    uint8_t a2[8] = { 0x01, 0x83, 0x02 };
    script_bin(a2, with_crc(a2, 3));
    CHECK(mb_read_holding(&mb, 1, 0, 2, regs) == MB_ERR_EXCEPTION && mb.last_exception == 2);

    script_bin(NULL, 0);
    CHECK(mb_read_holding(&mb, 1, 0, 2, regs) == MB_ERR_TIMEOUT);

    uint8_t a3[16] = { 0x01, 0x03, 0x04, 0x00, 0x0A, 0x01, 0x02 };
    size_t l3 = with_crc(a3, 7);
    a3[l3 - 1] ^= 0xFF;
    script_bin(a3, l3);
    CHECK(mb_read_holding(&mb, 1, 0, 2, regs) == MB_ERR_CRC);

    uint8_t a4[16] = { 0x02, 0x03, 0x04, 0x00, 0x0A, 0x01, 0x02 };
    script_bin(a4, with_crc(a4, 7));
    CHECK(mb_read_holding(&mb, 1, 0, 2, regs) == MB_ERR_FRAME);

    /* FC16 answer: slave, 0x10, address, count */
    uint8_t a5[8] = { 0x01, 0x10, 0x00, 0x64, 0x00, 0x03 };
    script_bin(a5, with_crc(a5, 6));
    const uint16_t w[3] = { 1, 2, 0xBEEF };
    CHECK(mb_write_registers(&mb, 1, 100, 3, w) == MB_OK);
    CHECK(s_f.tx_len == 7 + 6 + 2 && s_f.tx[6] == 6 && s_f.tx[11] == 0xBE && s_f.tx[12] == 0xEF);

    /* FC06 echo */
    uint8_t a6[8] = { 0x01, 0x06, 0x00, 0x05, 0x12, 0x34 };
    script_bin(a6, with_crc(a6, 6));
    CHECK(mb_write_register(&mb, 1, 5, 0x1234) == MB_OK);

    /* FC05: coil 4 on is FF00, the answer echoes the request */
    uint8_t a8[8] = { 0x01, 0x05, 0x00, 0x04, 0xFF, 0x00 };
    script_bin(a8, with_crc(a8, 6));
    CHECK(mb_write_coil(&mb, 1, 4, true) == MB_OK);
    CHECK(s_f.tx_len == 8 && s_f.tx[1] == 0x05 && s_f.tx[3] == 0x04 && s_f.tx[4] == 0xFF && s_f.tx[5] == 0x00);

    /* FC01: 10 coils in 2 data bytes */
    uint8_t a7[8] = { 0x01, 0x01, 0x02, 0xCD, 0x01 };
    script_bin(a7, with_crc(a7, 5));
    uint8_t bits[2];
    CHECK(mb_read_coils(&mb, 1, 0, 10, bits) == MB_OK && bits[0] == 0xCD && bits[1] == 0x01);
    CHECK(mb.n_ok == 5 && mb.n_exception == 1 && mb.n_timeout == 1 && mb.n_crc == 1 && mb.n_frame == 1);
}

int main(void)
{
    test_parse();
    test_dl();
    test_modbus();
    if (s_fail) {
        printf("%d check(s) failed\n", s_fail);
        return 1;
    }
    printf("serial_proto: all checks passed\n");
    return 0;
}
