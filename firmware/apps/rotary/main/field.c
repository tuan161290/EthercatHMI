/*
 * Height gauge and PLC on the USB-RS232 cables (field.h).
 */

#include "field.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_console.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "rotary_io.h"
#include "machine_alarm.h"
#include "usb_serial.h"

static const char *TAG = "field";

#define CORE            0
#define PRIO            3      /* below usb_ser (4), usb_lib (5) and the CDC driver (6) */
#define FAILS_TO_DROP   20     /* failed exchanges in a row before the role is dropped */
#define PROBE_PERIOD_MS 1000
#define ALARM_GRACE_US  (15 * 1000000LL) /* no "not answering" alarm in the first 15 s */
#define ALARM_DELAY_US  (5 * 1000000LL)  /* ... nor for a gap shorter than 5 s */

typedef enum { ROLE_NONE, ROLE_GAUGE, ROLE_PLC } role_t;

typedef struct {
    uint8_t role;
    uint32_t gen;            /* usb_serial gen the role was found for */
    bool busy;               /* a task is probing it */
    uint32_t gauge_no_gen;   /* gen at which the gauge probe got no answer (the PLC probe waits for it) */
} slot_role_t;

/* Console requests, run by the task that owns the cable. */
typedef enum { RQ_GAUGE_RAW, RQ_GAUGE_PRESET, RQ_PLC_READ, RQ_PLC_WRITE } rq_op_t;

typedef struct {
    rq_op_t op;
    int a, b;                /* preset: id, reset | read: addr, n | write: addr, value */
    char text[64];
    int result;              /* dl_err_t / mb_err_t, or -1 = device not found */
    char reply[200];
    uint16_t regs[32];
    SemaphoreHandle_t done;
} rq_t;

static SemaphoreHandle_t s_lock;
static slot_role_t s_role[USB_SERIAL_MAX_PORTS];
static EXT_RAM_BSS_ATTR field_status_t s_st;
static QueueHandle_t s_gauge_q, s_plc_q;
static SemaphoreHandle_t s_rq_done;

/* ------------------------------------------------------------------------------------------ */
/* Roles                                                                                       */
/* ------------------------------------------------------------------------------------------ */

static bool slot_open(int slot, uint32_t *gen, uint8_t *hub_port)
{
    usb_serial_info_t in;
    if (!usb_serial_info(slot, &in) || !in.open) {
        return false;
    }
    if (gen) {
        *gen = in.gen;
    }
    if (hub_port) {
        *hub_port = in.hub_port;
    }
    return true;
}

static volatile bool s_hold; /* console "usb xtest" owns the cables: no probing */

/* @return a slot to probe for `role` (marked busy), or -1 */
static int probe_candidate(role_t role)
{
    int found = -1;
    if (s_hold) {
        return -1;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    /* Once the gauge is found, the gauge probe asks no other cable, so the PLC probe must not
     * wait for it any more (before this, a PLC on the second cable was never probed). */
    bool gauge_found = false;
    for (int i = 0; i < USB_SERIAL_MAX_PORTS; i++) {
        uint32_t gen;
        if (s_role[i].role == ROLE_GAUGE && slot_open(i, &gen, NULL) && s_role[i].gen == gen) {
            gauge_found = true;
        }
    }
    for (int i = 0; i < USB_SERIAL_MAX_PORTS && found < 0; i++) {
        uint32_t gen;
        slot_role_t *r = &s_role[i];
        if (!slot_open(i, &gen, NULL)) {
            r->role = ROLE_NONE;
            continue;
        }
        if (r->gen != gen) {
            r->role = ROLE_NONE; /* re-plugged */
            r->gen = gen;
            r->gauge_no_gen = 0;
        }
        if (r->role != ROLE_NONE || r->busy) {
            continue;
        }
        /* The PLC probe waits until the gauge probe has asked this cable once, or found the gauge
         * elsewhere. */
        if (role == ROLE_PLC && r->gauge_no_gen != gen && !gauge_found) {
            continue;
        }
        r->busy = true;
        found = i;
    }
    xSemaphoreGive(s_lock);
    return found;
}

static void probe_done(int slot, role_t found_role)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    slot_role_t *r = &s_role[slot];
    r->busy = false;
    if (found_role != ROLE_NONE) {
        r->role = found_role;
    } else if (r->gauge_no_gen != r->gen) {
        r->gauge_no_gen = r->gen; /* only the gauge probe gets here with ROLE_NONE first */
    }
    xSemaphoreGive(s_lock);
}

/* @return true while `slot` still holds `role` for the same connection */
static bool role_valid(int slot, role_t role)
{
    uint32_t gen;
    if (!slot_open(slot, &gen, NULL)) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool ok = s_role[slot].role == role && s_role[slot].gen == gen;
    xSemaphoreGive(s_lock);
    return ok;
}

static void role_drop(int slot)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_role[slot].role = ROLE_NONE;
    s_role[slot].gauge_no_gen = 0;
    xSemaphoreGive(s_lock);
}

/* ------------------------------------------------------------------------------------------ */
/* Alarms                                                                                      */
/* ------------------------------------------------------------------------------------------ */

static void alarm_check(const char *code, const char *title, const char *what, bool ok, int64_t *bad_since)
{
    int64_t now = esp_timer_get_time();
    if (ok) {
        *bad_since = 0;
    } else if (*bad_since == 0) {
        *bad_since = now;
    }
    bool active = !ok && now > ALARM_GRACE_US && now - *bad_since > ALARM_DELAY_US;
    const machine_alarm_spec_t spec = {
        .code = code,
        .sev = MACHINE_ALARM_WARNING,
        .title = title,
        .source = "USB-RS232",
        .cause = what,
        .remedy = "Check the USB hub, the USB-RS232 cable and the device's power, cable and "
                  "serial settings (Kconfig \"Rotary app\").",
    };
    machine_alarm_update(&spec, active);
}

/* ------------------------------------------------------------------------------------------ */
/* Gauge task                                                                                  */
/* ------------------------------------------------------------------------------------------ */

static esp_err_t gauge_line(int slot)
{
    return usb_serial_set_line(slot, CONFIG_ROTARY_GAUGE_BAUD, CONFIG_ROTARY_GAUGE_DATA_BITS,
                               CONFIG_ROTARY_GAUGE_PARITY[0], 1);
}

static void gauge_request(dl_rs1a_t *dl, rq_t *rq)
{
    switch (rq->op) {
    case RQ_GAUGE_RAW:
        rq->result = dl_rs1a_command(dl, rq->text, rq->reply, sizeof rq->reply);
        break;
    case RQ_GAUGE_PRESET:
        rq->result = dl_rs1a_preset(dl, rq->a, rq->b != 0);
        snprintf(rq->reply, sizeof rq->reply, "%s", dl->last_line);
        break;
    default:
        rq->result = -1;
        break;
    }
}

static void gauge_task(void *arg)
{
    (void)arg;
    dl_rs1a_t dl = { 0 };
    int slot = -1;
    int fails = 0;
    int64_t bad_since = 0;
    dl_value_t vals[DL_RS1A_MAX_UNITS];
    for (;;) {
        if (slot >= 0 && !role_valid(slot, ROLE_GAUGE)) {
            ESP_LOGW(TAG, "gauge lost (slot %d)", slot);
            slot = -1;
        }
        if (slot < 0) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_st.gauge_slot = -1;
            s_st.gauge_ok = false;
            xSemaphoreGive(s_lock);
            int c = probe_candidate(ROLE_GAUGE);
            if (c >= 0) {
                dl.port = usb_serial_port(c);
                int n = 0;
                dl_err_t err = gauge_line(c) == ESP_OK ? dl_rs1a_read_all(&dl, vals, DL_RS1A_MAX_UNITS, &n) : DL_ERR_PORT;
                /* Any DL-RS1A answer counts, also "ER,M0,..". */
                bool is_gauge = err == DL_OK || err == DL_ERR_DEVICE || strncmp(dl.last_line, "M0,", 3) == 0;
                probe_done(c, is_gauge ? ROLE_GAUGE : ROLE_NONE);
                if (is_gauge) {
                    uint8_t hp = 0;
                    (void)slot_open(c, NULL, &hp);
                    ESP_LOGI(TAG, "height gauge on slot %d (hub port %u): %s", c, hp, dl.last_line);
                    slot = c;
                    fails = 0;
                    xSemaphoreTake(s_lock, portMAX_DELAY);
                    s_st.gauge_slot = c;
                    s_st.gauge_hub_port = hp;
                    xSemaphoreGive(s_lock);
                }
            }
        }

        rq_t *rq = NULL;
        if (xQueueReceive(s_gauge_q, &rq, pdMS_TO_TICKS(slot >= 0 ? CONFIG_ROTARY_GAUGE_POLL_MS : PROBE_PERIOD_MS)) == pdTRUE) {
            if (slot >= 0) {
                gauge_request(&dl, rq);
            } else {
                rq->result = -1;
            }
            xSemaphoreGive(rq->done);
        }
        if (slot < 0) {
            alarm_check("G01", "Height gauge not answering", "No DL-RS1A found on the USB-RS232 cables", false, &bad_since);
            continue;
        }

        int n = 0;
        dl_err_t err = dl_rs1a_read_all(&dl, vals, DL_RS1A_MAX_UNITS, &n);
        fails = err == DL_OK ? 0 : fails + 1;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_st.gauge_reads++;
        s_st.gauge_err = (uint8_t)err;
        s_st.gauge_er = dl.last_error;
        s_st.gauge_ok = err == DL_OK;
        if (err == DL_OK) {
            s_st.n_values = n < DL_RS1A_MAX_UNITS ? n : DL_RS1A_MAX_UNITS;
            memcpy(s_st.values, vals, sizeof(dl_value_t) * (size_t)s_st.n_values);
            s_st.gauge_time_us = esp_timer_get_time();
            s_st.gauge_seq++;
        } else {
            s_st.gauge_fails++;
        }
        xSemaphoreGive(s_lock);
        alarm_check("G01", "Height gauge not answering",
                    err == DL_OK ? "" : dl_rs1a_err_text(err), err == DL_OK, &bad_since);
        if (fails >= FAILS_TO_DROP) {
            ESP_LOGW(TAG, "gauge: %d failed reads in a row (%s), asking the cables again", fails, dl_rs1a_err_text(err));
            role_drop(slot);
            slot = -1;
        }
    }
}

/* ------------------------------------------------------------------------------------------ */
/* PLC task                                                                                    */
/* ------------------------------------------------------------------------------------------ */

static esp_err_t plc_line(int slot)
{
    return usb_serial_set_line(slot, CONFIG_ROTARY_PLC_BAUD, CONFIG_ROTARY_PLC_DATA_BITS,
                               CONFIG_ROTARY_PLC_PARITY[0], CONFIG_ROTARY_PLC_STOP_BITS);
}

/* The write block as the sequence set it last (rotary_io.h); the heartbeat is set here. */
static uint16_t s_plc_out[FIELD_PLC_WRITE_MAX];

void field_plc_write(const uint16_t *w, int n)
{
    if (n > FIELD_PLC_WRITE_MAX) {
        n = FIELD_PLC_WRITE_MAX;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(s_plc_out, w, sizeof(uint16_t) * (size_t)n);
    xSemaphoreGive(s_lock);
}

/*
 * Outputs as single coils (FC05): coil CONFIG_ROTARY_PLC_COIL_ADDR + n = M000n with the XG5000
 * "Bit write area" at M0000, and the PLC's MOV M000 P002 puts M000n on output P002n. Only the
 * bits that changed go out, all 16 after a (re)connection (`full`), and one more bit in turn
 * each exchange so a coil changed by something else is put right within 16 exchanges.
 */
static uint16_t s_coils_sent;
static uint8_t s_coil_rr;

static mb_err_t plc_coils(modbus_rtu_t *mb, bool full)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const uint16_t want = s_plc_out[RIO_W_OUTPUTS];
    xSemaphoreGive(s_lock);
    uint16_t mask = full ? 0xFFFF : (uint16_t)(want ^ s_coils_sent);
    mask |= (uint16_t)(1u << s_coil_rr);
    s_coil_rr = (uint8_t)((s_coil_rr + 1) & 15);
    for (int bit = 0; bit < 16; bit++) {
        if (!(mask & (1u << bit))) {
            continue;
        }
        const bool on = want & (1u << bit);
        mb_err_t err = mb_write_coil(mb, CONFIG_ROTARY_PLC_SLAVE, (uint16_t)(CONFIG_ROTARY_PLC_COIL_ADDR + bit), on);
        if (err != MB_OK) {
            return err;
        }
        s_coils_sent = on ? (uint16_t)(s_coils_sent | (1u << bit)) : (uint16_t)(s_coils_sent & ~(1u << bit));
    }
    return MB_OK;
}

static void plc_image(uint16_t *w, uint16_t heartbeat)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(w, s_plc_out, sizeof s_plc_out);
    xSemaphoreGive(s_lock);
    w[RIO_W_HEARTBEAT] = heartbeat;
}

static void plc_request(modbus_rtu_t *mb, rq_t *rq)
{
    switch (rq->op) {
    case RQ_PLC_READ:
        rq->result = mb_read_holding(mb, CONFIG_ROTARY_PLC_SLAVE, (uint16_t)rq->a, (uint16_t)rq->b, rq->regs);
        break;
    case RQ_PLC_WRITE:
        rq->result = mb_write_register(mb, CONFIG_ROTARY_PLC_SLAVE, (uint16_t)rq->a, (uint16_t)rq->b);
        break;
    default:
        rq->result = -1;
        break;
    }
    if (rq->result == MB_ERR_EXCEPTION) {
        snprintf(rq->reply, sizeof rq->reply, "exception %u (%s)", mb->last_exception, mb_exception_text(mb->last_exception));
    }
}

static void plc_task(void *arg)
{
    (void)arg;
    modbus_rtu_t mb = { .timeout_ms = CONFIG_ROTARY_PLC_TIMEOUT_MS, .gap_ms = 5 };
    int slot = -1;
    int fails = 0;
    int64_t bad_since = 0;
    uint16_t heartbeat = 0;
    int coil_slot = -1; /* cable the 16 coils were last written on in full */
    uint16_t regs[FIELD_PLC_READ_MAX];
    for (;;) {
        if (slot >= 0 && !role_valid(slot, ROLE_PLC)) {
            ESP_LOGW(TAG, "PLC lost (slot %d)", slot);
            slot = -1;
        }
        if (slot < 0) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_st.plc_slot = -1;
            s_st.plc_ok = false;
            xSemaphoreGive(s_lock);
            coil_slot = -1; /* write all 16 coils once the PLC is found again */
            int c = probe_candidate(ROLE_PLC);
            if (c >= 0) {
                mb.port = usb_serial_port(c);
                mb_err_t err = plc_line(c) == ESP_OK
                    ? mb_read_holding(&mb, CONFIG_ROTARY_PLC_SLAVE, CONFIG_ROTARY_PLC_READ_ADDR, 1, regs)
                    : MB_ERR_PORT;
                bool is_plc = err == MB_OK || err == MB_ERR_EXCEPTION;
                probe_done(c, is_plc ? ROLE_PLC : ROLE_NONE);
                if (is_plc) {
                    uint8_t hp = 0;
                    (void)slot_open(c, NULL, &hp);
                    ESP_LOGI(TAG, "PLC (slave %d) on slot %d (hub port %u)", CONFIG_ROTARY_PLC_SLAVE, c, hp);
                    slot = c;
                    fails = 0;
                    xSemaphoreTake(s_lock, portMAX_DELAY);
                    s_st.plc_slot = c;
                    s_st.plc_hub_port = hp;
                    xSemaphoreGive(s_lock);
                }
            }
        }

        rq_t *rq = NULL;
        if (xQueueReceive(s_plc_q, &rq, pdMS_TO_TICKS(slot >= 0 ? CONFIG_ROTARY_PLC_POLL_MS : PROBE_PERIOD_MS)) == pdTRUE) {
            if (slot >= 0) {
                plc_request(&mb, rq);
            } else {
                rq->result = -1;
            }
            xSemaphoreGive(rq->done);
        }
        if (slot < 0) {
            alarm_check("P01", "PLC not answering", "No Modbus answer on the USB-RS232 cables", false, &bad_since);
            continue;
        }

        mb_err_t err = mb_read_holding(&mb, CONFIG_ROTARY_PLC_SLAVE, CONFIG_ROTARY_PLC_READ_ADDR,
                                       CONFIG_ROTARY_PLC_READ_COUNT, regs);
        if (err == MB_OK) {
            err = plc_coils(&mb, slot != coil_slot);
            coil_slot = err == MB_OK ? slot : -1;
        }
#if CONFIG_ROTARY_PLC_WRITE_COUNT > 0
        if (err == MB_OK) {
            uint16_t w[FIELD_PLC_WRITE_MAX];
            plc_image(w, ++heartbeat);
            err = mb_write_registers(&mb, CONFIG_ROTARY_PLC_SLAVE, CONFIG_ROTARY_PLC_WRITE_ADDR,
                                     CONFIG_ROTARY_PLC_WRITE_COUNT, w);
        }
#else
        (void)heartbeat;
        (void)plc_image;
#endif
        /* An exception still proves the PLC is there, but the data is missing: a failure. */
        fails = err == MB_OK ? 0 : fails + 1;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_st.plc_exchanges++;
        s_st.plc_err = (uint8_t)err;
        s_st.plc_exception = mb.last_exception;
        s_st.plc_ok = err == MB_OK;
        if (err == MB_OK) {
            memcpy(s_st.plc_regs, regs, sizeof(uint16_t) * CONFIG_ROTARY_PLC_READ_COUNT);
            s_st.plc_time_us = esp_timer_get_time();
            s_st.plc_seq++;
        } else {
            s_st.plc_fails++;
        }
        xSemaphoreGive(s_lock);
        alarm_check("P01", "PLC not answering", err == MB_OK ? "" : mb_err_text(err), err == MB_OK, &bad_since);
        if (fails >= FAILS_TO_DROP) {
            ESP_LOGW(TAG, "PLC: %d failed exchanges in a row (%s), asking the cables again", fails, mb_err_text(err));
            role_drop(slot);
            slot = -1;
        }
    }
}

/* ------------------------------------------------------------------------------------------ */
/* Console                                                                                     */
/* ------------------------------------------------------------------------------------------ */

static int run_request(QueueHandle_t q, rq_t *rq)
{
    rq->done = s_rq_done;
    rq->result = -1;
    rq->reply[0] = '\0';
    (void)xSemaphoreTake(s_rq_done, 0);
    if (xQueueSend(q, &rq, pdMS_TO_TICKS(100)) != pdTRUE) {
        printf("busy\n");
        return -2;
    }
    if (xSemaphoreTake(s_rq_done, pdMS_TO_TICKS(5000)) != pdTRUE) {
        printf("no result (task stuck?)\n");
        return -2; /* rq stays referenced by the task: it is static in the callers */
    }
    return rq->result;
}

static void print_value(int id, const dl_value_t *v)
{
    if (v->state == DL_VAL_OK) {
        int32_t a = v->value < 0 ? -v->value : v->value;
        printf("  ID %02d: %c%ld.%04ld\n", id, v->value < 0 ? '-' : '+', (long)(a / 10000), (long)(a % 10000));
    } else {
        printf("  ID %02d: %s\n", id, dl_rs1a_value_text(v->state));
    }
}

/*
 * Send 256 bytes (0..255) from cable `src` and read them on cable `dst` (a null-modem link
 * between the two). @return bytes received; `bad` = bytes that differ
 */
static int xtest_one(int src, int dst, int *bad, int *ms)
{
    const serial_port_t *ps = usb_serial_port(src), *pd = usb_serial_port(dst);
    uint8_t tx[256], rx[256];
    for (int i = 0; i < 256; i++) {
        tx[i] = (uint8_t)i;
    }
    pd->flush_rx(pd->ctx);
    ps->flush_rx(ps->ctx);
    int64_t t0 = esp_timer_get_time();
    if (ps->write(ps->ctx, tx, sizeof tx, 2000) != 0) {
        *bad = 0;
        *ms = 0;
        return -1;
    }
    int got = 0;
    while (got < (int)sizeof rx) {
        int r = pd->read(pd->ctx, rx + got, sizeof rx - (size_t)got, 500);
        if (r <= 0) {
            break;
        }
        got += r;
    }
    *ms = (int)((esp_timer_get_time() - t0) / 1000);
    *bad = 0;
    for (int i = 0; i < got; i++) {
        *bad += rx[i] != tx[i];
    }
    return got;
}

static int soak(const int slots[2], int seconds, uint32_t baud);

/*
 * Console "usb xtest [baud]" (two cables wired TX-RX / RX-TX, both directions, several rates)
 * and "usb soak [s] [baud]": hold the probing while the test owns both cables.
 */
static int cmd_xtest(int argc, char **argv)
{
    int slots[2], n = 0;
    for (int i = 0; i < USB_SERIAL_MAX_PORTS && n < 2; i++) {
        usb_serial_info_t in;
        if (usb_serial_info(i, &in) && in.open) {
            slots[n++] = i;
        }
    }
    if (n < 2) {
        printf("need two open cables (found %d)\n", n);
        return 1;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool in_use = false;
    for (int k = 0; k < 2; k++) {
        in_use |= s_role[slots[k]].role != ROLE_NONE;
    }
    xSemaphoreGive(s_lock);
    if (in_use) {
        printf("a cable is in use as gauge or PLC; unplug that device first\n");
        return 1;
    }
    s_hold = true;
    /* Let a probe in progress finish (each takes at most about a second). */
    for (int t = 0; t < 300; t++) {
        bool busy = false;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        for (int k = 0; k < 2; k++) {
            busy |= s_role[slots[k]].busy;
        }
        xSemaphoreGive(s_lock);
        if (!busy) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    vTaskDelay(pdMS_TO_TICKS(100));

    if (strcmp(argv[1], "soak") == 0) {
        int secs = argc >= 3 ? atoi(argv[2]) : 60;
        uint32_t baud = argc >= 4 ? (uint32_t)strtoul(argv[3], NULL, 0) : 115200;
        int r = soak(slots, secs > 0 ? secs : 60, baud ? baud : 115200);
        s_hold = false;
        return r;
    }

    static const uint32_t rates[] = { 9600, 19200, 38400, 115200 };
    uint32_t one = argc >= 3 ? (uint32_t)strtoul(argv[2], NULL, 0) : 0;
    int fails = 0;
    for (size_t r = 0; r < sizeof rates / sizeof rates[0]; r++) {
        uint32_t baud = one ? one : rates[r];
        for (int k = 0; k < 2; k++) {
            if (usb_serial_set_line(slots[k], baud, 8, 'N', 1) != ESP_OK) {
                printf("slot %d: line coding %lu refused\n", slots[k], (unsigned long)baud);
                fails++;
            }
        }
        for (int dir = 0; dir < 2; dir++) {
            int src = slots[dir], dst = slots[1 - dir], bad, ms;
            int got = xtest_one(src, dst, &bad, &ms);
            bool ok = got == 256 && bad == 0;
            fails += !ok;
            printf("%6lu 8N1  slot %d -> slot %d: %s  %d/256 bytes, %d wrong, %d ms\n", (unsigned long)baud, src, dst,
                   ok ? "OK  " : "FAIL", got < 0 ? 0 : got, bad, ms);
        }
        if (one) {
            break;
        }
    }
    s_hold = false; /* the probes set their own line coding again */
    printf("%s\n", fails ? "cross test FAILED" : "cross test passed");
    return fails ? 1 : 0;
}

/*
 * Console "usb soak <s> [baud]": 64-byte blocks back and forth over the two cross-wired cables
 * for <s> seconds; counts blocks that arrived whole, short or wrong, and the transfer errors and
 * re-opens on each cable meanwhile. Run from cmd_xtest(), which holds the probing.
 */
static int soak(const int slots[2], int seconds, uint32_t baud)
{
    usb_serial_info_t before[2], after[2];
    for (int k = 0; k < 2; k++) {
        (void)usb_serial_set_line(slots[k], baud, 8, 'N', 1);
        (void)usb_serial_info(slots[k], &before[k]);
    }
    const uint32_t wait_ms = 64u * 10u * 1000u / baud + 200u;
    uint32_t ok = 0, short_ = 0, wrong = 0, seq = 0;
    int64_t end = esp_timer_get_time() + (int64_t)seconds * 1000000;
    while (esp_timer_get_time() < end) {
        int src = slots[seq & 1], dst = slots[(seq & 1) ^ 1];
        const serial_port_t *ps = usb_serial_port(src), *pd = usb_serial_port(dst);
        uint8_t tx[64], rx[64];
        for (int i = 0; i < 64; i++) {
            tx[i] = (uint8_t)(seq * 7 + i);
        }
        pd->flush_rx(pd->ctx);
        if (ps->write(ps->ctx, tx, sizeof tx, 1000) != 0) {
            short_++;
            seq++;
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        int got = 0;
        int64_t t_end = esp_timer_get_time() + (int64_t)wait_ms * 1000;
        while (got < 64 && esp_timer_get_time() < t_end) {
            int r = pd->read(pd->ctx, rx + got, sizeof rx - (size_t)got, 20);
            if (r > 0) {
                got += r;
            }
        }
        if (got < 64) {
            short_++;
        } else if (memcmp(tx, rx, 64) != 0) {
            wrong++;
        } else {
            ok++;
        }
        seq++;
    }
    for (int k = 0; k < 2; k++) {
        (void)usb_serial_info(slots[k], &after[k]);
    }
    printf("%lu bit/s, %d s: %lu blocks OK, %lu short, %lu wrong\n", (unsigned long)baud, seconds,
           (unsigned long)ok, (unsigned long)short_, (unsigned long)wrong);
    for (int k = 0; k < 2; k++) {
        printf("  slot %d (%04x:%04x): %lu transfer errors, %lu re-opens\n", slots[k], after[k].vid, after[k].pid,
               (unsigned long)(after[k].errors - before[k].errors),
               (unsigned long)(after[k].recoveries - before[k].recoveries));
    }
    return (short_ || wrong) ? 1 : 0;
}

static int cmd_usb(int argc, char **argv)
{
    if (argc >= 2 && (strcmp(argv[1], "xtest") == 0 || strcmp(argv[1], "soak") == 0)) {
        return cmd_xtest(argc, argv);
    }
    if (argc >= 3 && strcmp(argv[1], "info") == 0) {
        usb_serial_print_info(atoi(argv[2]));
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "regs") == 0) {
        usb_serial_print_regs();
        return 0;
    }
    if (argc >= 3 && strcmp(argv[1], "trace") == 0) {
        usb_serial_trace(strcmp(argv[2], "on") == 0);
        return 0;
    }
    printf("Root port: %s\n", usb_serial_root_text());
    for (int i = 0; i < USB_SERIAL_MAX_PORTS; i++) {
        usb_serial_info_t in;
        if (!usb_serial_info(i, &in) || (!in.open && in.gen == 0)) {
            continue;
        }
        xSemaphoreTake(s_lock, portMAX_DELAY);
        uint8_t role = s_role[i].role;
        xSemaphoreGive(s_lock);
        printf("slot %d: %s  %04x:%04x %s  hub port %u  addr %u  %lu %u%c%u  role %s  rx %lu tx %lu dropped %lu\n", i,
               in.open ? "open  " : "closed", in.vid, in.pid, in.chip, in.hub_port, in.dev_addr,
               (unsigned long)in.baud, in.data_bits, in.parity ? in.parity : '-', in.stop_bits,
               role == ROLE_GAUGE ? "gauge" : role == ROLE_PLC ? "PLC" : "-",
               (unsigned long)in.rx_bytes, (unsigned long)in.tx_bytes, (unsigned long)in.rx_dropped);
    }
    return 0;
}

static int cmd_gauge(int argc, char **argv)
{
    static rq_t rq;
    if (argc >= 2 && strcmp(argv[1], "preset") == 0) {
        rq = (rq_t){ .op = RQ_GAUGE_PRESET, .a = argc >= 3 ? atoi(argv[2]) : 0, .b = argc >= 4 && strcmp(argv[3], "reset") == 0 };
        int r = run_request(s_gauge_q, &rq);
        printf("%s %s\n", r == -1 ? "gauge not found" : r >= 0 ? dl_rs1a_err_text((dl_err_t)r) : "", rq.reply);
        return r == DL_OK ? 0 : 1;
    }
    if (argc >= 3 && strcmp(argv[1], "raw") == 0) {
        rq = (rq_t){ .op = RQ_GAUGE_RAW };
        snprintf(rq.text, sizeof rq.text, "%s", argv[2]);
        for (int i = 3; i < argc; i++) {
            strlcat(rq.text, ",", sizeof rq.text);
            strlcat(rq.text, argv[i], sizeof rq.text);
        }
        int r = run_request(s_gauge_q, &rq);
        printf("%s: %s\n", r == -1 ? "gauge not found" : r >= 0 ? dl_rs1a_err_text((dl_err_t)r) : "", rq.reply);
        if (r == DL_ERR_DEVICE) {
            int code = 0;
            const char *c = strrchr(rq.reply, ',');
            if (c) {
                code = atoi(c + 1);
            }
            printf("  ER %02d: %s\n", code, dl_rs1a_device_error_text((uint8_t)code));
        }
        return r == DL_OK ? 0 : 1;
    }
    if (argc >= 2) {
        printf("gauge                     values and status\n"
               "gauge preset [id] [reset] preset (or preset reset) amplifier id (default 00)\n"
               "gauge raw <cmd> [args]    send a command line, e.g. 'gauge raw SR 00 000'\n");
        return 1;
    }
    field_status_t st;
    field_read(&st);
    if (st.gauge_slot < 0) {
        printf("Gauge: not found (%lu reads, %lu failed)\n", (unsigned long)st.gauge_reads, (unsigned long)st.gauge_fails);
        return 1;
    }
    printf("Gauge: slot %d, hub port %u, %s", st.gauge_slot, st.gauge_hub_port, dl_rs1a_err_text((dl_err_t)st.gauge_err));
    if (st.gauge_err == DL_ERR_DEVICE) {
        printf(" (ER %02u: %s)", st.gauge_er, dl_rs1a_device_error_text(st.gauge_er));
    }
    printf(", %lu reads, %lu failed, last value %lld ms ago\n", (unsigned long)st.gauge_reads,
           (unsigned long)st.gauge_fails, (long long)((esp_timer_get_time() - st.gauge_time_us) / 1000));
    for (int i = 0; i < st.n_values; i++) {
        print_value(i, &st.values[i]);
    }
    return 0;
}

static int cmd_plc(int argc, char **argv)
{
    static rq_t rq;
    if (argc >= 3 && strcmp(argv[1], "r") == 0) {
        int n = argc >= 4 ? atoi(argv[3]) : 1;
        if (n < 1 || n > 32) {
            printf("1..32 registers\n");
            return 1;
        }
        rq = (rq_t){ .op = RQ_PLC_READ, .a = (int)strtol(argv[2], NULL, 0), .b = n };
        int r = run_request(s_plc_q, &rq);
        if (r != MB_OK) {
            printf("%s %s\n", r == -1 ? "PLC not found" : r >= 0 ? mb_err_text((mb_err_t)r) : "", rq.reply);
            return 1;
        }
        for (int i = 0; i < n; i++) {
            printf("  %5d: %6u  0x%04x  %6d\n", rq.a + i, rq.regs[i], rq.regs[i], (int16_t)rq.regs[i]);
        }
        return 0;
    }
    if (argc >= 4 && strcmp(argv[1], "w") == 0) {
        rq = (rq_t){ .op = RQ_PLC_WRITE, .a = (int)strtol(argv[2], NULL, 0), .b = (int)strtol(argv[3], NULL, 0) };
        int r = run_request(s_plc_q, &rq);
        printf("%s %s\n", r == -1 ? "PLC not found" : r >= 0 ? mb_err_text((mb_err_t)r) : "", rq.reply);
        return r == MB_OK ? 0 : 1;
    }
    if (argc >= 2) {
        printf("plc                 status and the registers read each exchange\n"
               "plc r <addr> [n]    read n holding registers (FC03; 0-based: 0 = 40001)\n"
               "plc w <addr> <val>  write one holding register (FC06)\n");
        return 1;
    }
    field_status_t st;
    field_read(&st);
    if (st.plc_slot < 0) {
        printf("PLC: not found (slave %d, %d bit/s %d%c%d)\n", CONFIG_ROTARY_PLC_SLAVE, CONFIG_ROTARY_PLC_BAUD,
               CONFIG_ROTARY_PLC_DATA_BITS, CONFIG_ROTARY_PLC_PARITY[0], CONFIG_ROTARY_PLC_STOP_BITS);
        return 1;
    }
    printf("PLC: slot %d, hub port %u, slave %d, %s", st.plc_slot, st.plc_hub_port, CONFIG_ROTARY_PLC_SLAVE,
           mb_err_text((mb_err_t)st.plc_err));
    if (st.plc_err == MB_ERR_EXCEPTION) {
        printf(" (exception %u: %s)", st.plc_exception, mb_exception_text(st.plc_exception));
    }
    printf(", %lu exchanges, %lu failed\n", (unsigned long)st.plc_exchanges, (unsigned long)st.plc_fails);
    for (int i = 0; i < CONFIG_ROTARY_PLC_READ_COUNT; i++) {
        printf("  %5d: %6u  0x%04x\n", CONFIG_ROTARY_PLC_READ_ADDR + i, st.plc_regs[i], st.plc_regs[i]);
    }
    return 0;
}

static void register_commands(void)
{
    const esp_console_cmd_t cmds[] = {
        { .command = "usb", .help = "USB-RS232 cables: slot, chip, hub port, line settings, role | info <slot> | xtest [baud] | soak [s] [baud] | regs | trace on|off", .func = cmd_usb },
        { .command = "gauge", .help = "Height gauge (DL-RS1A): values | preset [id] [reset] | raw <cmd> [args]", .func = cmd_gauge },
        { .command = "plc", .help = "PLC (Modbus RTU): status | r <addr> [n] | w <addr> <val>", .func = cmd_plc },
    };
    for (size_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++) {
        esp_err_t err = esp_console_cmd_register(&cmds[i]);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "console command %s: %s", cmds[i].command, esp_err_to_name(err));
        }
    }
}

/* ------------------------------------------------------------------------------------------ */
/* API                                                                                         */
/* ------------------------------------------------------------------------------------------ */

void field_read(field_status_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_st;
    xSemaphoreGive(s_lock);
}

void field_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_rq_done = xSemaphoreCreateBinary();
    s_gauge_q = xQueueCreate(1, sizeof(rq_t *));
    s_plc_q = xQueueCreate(1, sizeof(rq_t *));
    configASSERT(s_lock && s_rq_done && s_gauge_q && s_plc_q);
    s_st.gauge_slot = -1;
    s_st.plc_slot = -1;

    esp_err_t err = usb_serial_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "USB host start failed (%s): no gauge and no PLC", esp_err_to_name(err));
    }
    xTaskCreatePinnedToCore(gauge_task, "gauge", 4096, NULL, PRIO, NULL, CORE);
    xTaskCreatePinnedToCore(plc_task, "plc", 4096, NULL, PRIO, NULL, CORE);
    register_commands();
}
