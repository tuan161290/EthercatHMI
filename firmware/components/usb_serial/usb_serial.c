/*
 * USB host for the USB-RS232 cables (usb_serial.h).
 *
 * Tasks (all on core 0):
 *   - "usb_lib": runs the USB Host Library and keeps the root port Full Speed only;
 *   - the CDC-ACM driver's own task: calls new_dev_cb() and the data/event callbacks;
 *   - "usb_ser": opens and closes cables (cdc_acm_host_open() blocks, so never from a callback).
 */

#include "usb_serial.h"

#include <stdio.h>
#include <string.h>
#include "esp_check.h"
#include "esp_intr_alloc.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "hal/usb_dwc_hal.h"
#include "hal/usb_dwc_ll.h"
#include "sdkconfig.h"
#include "soc/usb_dwc_struct.h"
#include "usb/cdc_acm_host.h"
#include "usb/usb_host.h"
#include "pl2303.h"

static const char *TAG = "usb_ser";

#define RX_BUF_BYTES   1024
#define CORE           0
#define PRIO_LIB       5
#define PRIO_CDC       6   /* above the users of the driver (esp-usb: "higher than the application task") */
#define PRIO_SER       4
#define PRIO_FS        7   /* above usb_lib: runs while the hub driver waits out the debounce */

/* Kconfig bools as 0/1 (an unset bool is not defined at all). */
#ifdef CONFIG_USB_SERIAL_FSLS_ONLY
#define FSLS_ONLY 1
#else
#define FSLS_ONLY 0
#endif
#ifdef CONFIG_USB_SERIAL_TRACE
#define TRACE_AT_BOOT 1
#else
#define TRACE_AT_BOOT 0
#endif

typedef enum { EV_NEW, EV_GONE, EV_RECOVER } ev_kind_t;

typedef struct {
    ev_kind_t kind;
    uint8_t dev_addr;
    uint8_t hub_port;
    uint8_t dev_class;
    uint8_t mps0;
    uint16_t vid, pid, bcd_device;
    cdc_acm_dev_hdl_t hdl; /* EV_GONE */
    int8_t slot;           /* EV_RECOVER */
} ev_t;

typedef struct {
    usb_serial_info_t info;
    cdc_acm_dev_hdl_t hdl;
    pl2303_type_t type;
    StreamBufferHandle_t rx;
    serial_port_t port;
    uint8_t writers;       /* writes in progress: the handle is not closed under them */
    ev_t dev;              /* what the cable was opened with (for a re-open) */
    bool recovering;       /* being closed and opened again after a transfer error */
    bool recover_queued;
} slot_t;

static slot_t s_slot[USB_SERIAL_MAX_PORTS];
static SemaphoreHandle_t s_lock;
static QueueHandle_t s_evq;
/* ------------------------------------------------------------------------------------------ */
/* Full Speed only root port (see usb_serial.h)                                                */
/* ------------------------------------------------------------------------------------------ */

/*
 * IDF 6.1 does not have IDF master's usb_dwc_hal_init_with_config() (commit e8032f6, 2026-09-11),
 * which sets HCFG.FSLSSupp just before each port reset (usb_dwc_hal_port_toggle_reset()). That
 * function is inline in 6.1, so the "usb_lib" task keeps the bit set instead: every 10 ms, while
 * the core is a host and the port is neither enabled nor in reset, a cleared FSLSSupp is set
 * again. The HCD resets the port only after the connection debounce
 * (CONFIG_USB_HOST_DEBOUNCE_DELAY_MS, 250 ms), so the bit is set before the device's chirp.
 *
 * Seen on the board (2026-11-28): setting it once right after usb_dwc_hal_init() or a core soft
 * reset (a -Wl,--wrap of both) does not last. HCFG read back 0 later and the hub was enabled at
 * High Speed: the core re-initialises its host registers when the forced host mode takes effect,
 * although CurMod already reads host at once.
 *
 * Writes only while the port is not enabled: the HCD itself writes HCFG when it enables the port
 * (DMA mode) and starts the periodic schedule, so no read-modify-write crosses one of those.
 */
static volatile uint8_t s_root_state; /* 1 = FS only set */
static uint32_t s_fsls_writes;

static void fsls_enforce(void)
{
#if FSLS_ONLY && !defined(USB_DWC_HAL_INIT_HAS_CONFIG)
    usb_dwc_dev_t *dev = &USB_DWC_HS;
    if (!dev->gintsts_reg.curmod) {
        return;
    }
    if (dev->hcfg_reg.fslssupp) {
        s_root_state = 1;
        return;
    }
    usb_dwc_hprt_reg_t p = { .val = dev->hprt_reg.val };
    if (p.prtena || p.prtrst) {
        s_root_state = 0; /* too late for this connection */
        return;
    }
    usb_dwc_ll_hcfg_set_fsls_supp_only(dev);
    s_fsls_writes++;
    s_root_state = dev->hcfg_reg.fslssupp ? 1 : 0;
#else
    s_root_state = 1;
#endif
}

const char *usb_serial_root_text(void)
{
    if (!FSLS_ONLY) {
        return "High Speed allowed (CONFIG_USB_SERIAL_FSLS_ONLY off: FS cables behind a hub will not work)";
    }
    return s_root_state == 1 ? "Full Speed only" : "Full Speed only NOT set (HS hub: FS cables will not work)";
}

/* ------------------------------------------------------------------------------------------ */
/* Root port diagnostics                                                                       */
/* ------------------------------------------------------------------------------------------ */

static volatile bool s_trace = TRACE_AT_BOOT;

static const char *speed_text(unsigned spd)
{
    return spd == 0 ? "high" : spd == 1 ? "full" : spd == 2 ? "low" : "?";
}

static void hprt_text(uint32_t v, char *out, size_t len)
{
    usb_dwc_hprt_reg_t r = { .val = v };
    snprintf(out, len, "conn %u ena %u rst %u susp %u pwr %u ovc %u line D+%u D-%u speed %s", r.prtconnsts, r.prtena,
             r.prtrst, r.prtsusp, r.prtpwr, r.prtovrcurract, r.prtlnsts & 1, (r.prtlnsts >> 1) & 1,
             speed_text(r.prtspd));
}

void usb_serial_print_regs(void)
{
    usb_dwc_dev_t *d = &USB_DWC_HS;
    char h[120];
    hprt_text(d->hprt_reg.val, h, sizeof h);
    printf("HS DWC: GOTGCTL %08lx GUSBCFG %08lx GINTSTS %08lx (mode %s) HCFG %08lx (FSLSSupp %u)\n",
           (unsigned long)d->gotgctl_reg.val, (unsigned long)d->gusbcfg_reg.val, (unsigned long)d->gintsts_reg.val,
           d->gintsts_reg.curmod ? "host" : "device", (unsigned long)d->hcfg_reg.val, d->hcfg_reg.fslssupp);
    printf("HPRT %08lx: %s\n", (unsigned long)d->hprt_reg.val, h);
    printf("FSLSSupp written %lu time(s)\n", (unsigned long)s_fsls_writes);
}

void usb_serial_trace(bool on)
{
    s_trace = on;
}

/* Log every change of the root port's connect/enable/line/speed bits and of FSLSSupp. */
static void trace_port(void)
{
    static uint32_t last = 0xFFFFFFFF;
    /* conn, ena, rst, line state, pwr, speed; not the write-1-to-clear change bits */
    uint32_t v = USB_DWC_HS.hprt_reg.val & ((1u << 0) | (1u << 2) | (1u << 8) | (3u << 10) | (1u << 12) | (3u << 17));
    v |= (uint32_t)USB_DWC_HS.hcfg_reg.fslssupp << 31;
    if (v != last) {
        char h[120];
        hprt_text(v & 0x7FFFFFFF, h, sizeof h);
        ESP_LOGI(TAG, "root port: %s, FSLSSupp %lu", h, (unsigned long)(v >> 31));
        last = v;
    }
}

/*
 * Keeps FSLSSupp set and traces the port. A task of its own: the hub driver waits out the
 * connection debounce and resets the port inside usb_host_lib_handle_events() ("usb_lib"), so a
 * check between two of those calls comes too late (seen on the board, 2026-11-28).
 */
static void usb_fs_task(void *arg)
{
    (void)arg;
    for (;;) {
        fsls_enforce();
        if (s_trace) {
            trace_port();
        }
        vTaskDelay(pdMS_TO_TICKS(2) ? pdMS_TO_TICKS(2) : 1);
    }
}

static void usb_lib_task(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t flags = 0;
        (void)usb_host_lib_handle_events(portMAX_DELAY, &flags);
    }
}

/* ------------------------------------------------------------------------------------------ */
/* serial_port_t of a slot                                                                     */
/* ------------------------------------------------------------------------------------------ */

static int port_write(void *ctx, const uint8_t *data, size_t len, uint32_t timeout_ms)
{
    slot_t *s = ctx;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cdc_acm_dev_hdl_t h = (s->info.open && !s->recovering) ? s->hdl : NULL;
    if (h) {
        s->writers++;
    }
    xSemaphoreGive(s_lock);
    if (h == NULL) {
        return -1;
    }
    esp_err_t err = cdc_acm_host_data_tx_blocking(h, data, len, timeout_ms);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s->writers--;
    if (err == ESP_OK) {
        s->info.tx_bytes += len;
    }
    xSemaphoreGive(s_lock);
    return err == ESP_OK ? 0 : -1;
}

static int port_read(void *ctx, uint8_t *data, size_t len, uint32_t timeout_ms)
{
    slot_t *s = ctx;
    size_t n = xStreamBufferReceive(s->rx, data, len, pdMS_TO_TICKS(timeout_ms));
    if (n == 0 && !s->info.open) {
        return -1;
    }
    return (int)n;
}

static void port_flush(void *ctx)
{
    slot_t *s = ctx;
    /* Drained, not reset: the driver task may be adding bytes (one writer, one reader). */
    uint8_t junk[32];
    while (xStreamBufferReceive(s->rx, junk, sizeof junk, 0) > 0) {
    }
}

/* ------------------------------------------------------------------------------------------ */
/* CDC-ACM callbacks (driver task)                                                             */
/* ------------------------------------------------------------------------------------------ */

static bool on_rx(const uint8_t *data, size_t len, void *arg)
{
    slot_t *s = arg;
    size_t n = xStreamBufferSend(s->rx, data, len, 0);
    s->info.rx_bytes += n;
    s->info.rx_dropped += len - n;
    s->info.rx_events++;
    return true;
}

static void on_event(const cdc_acm_host_dev_event_data_t *ev, void *arg)
{
    slot_t *s = arg;
    switch (ev->type) {
    case CDC_ACM_HOST_DEVICE_DISCONNECTED: {
        ev_t e = { .kind = EV_GONE, .hdl = ev->data.cdc_hdl };
        (void)xQueueSend(s_evq, &e, 0);
        break;
    }
    case CDC_ACM_HOST_ERROR:
        /* An error on the bulk IN stops the driver's receive polling (in_xfer_cb() does not
         * resubmit a failed transfer), so the cable is closed and opened again ("usb_ser").
         * Not for a gone device or a cancelled transfer: the disconnect event follows. */
        s->info.errors++;
        s->info.last_error = ev->data.error;
        ESP_LOGW(TAG, "slot %d: transfer error %d", (int)(s - s_slot), ev->data.error);
        if (ev->data.error != USB_TRANSFER_STATUS_NO_DEVICE && ev->data.error != USB_TRANSFER_STATUS_CANCELED &&
            !s->recover_queued) {
            ev_t e = { .kind = EV_RECOVER, .slot = (int8_t)(s - s_slot) };
            s->recover_queued = xQueueSend(s_evq, &e, 0) == pdTRUE;
        }
        break;
    case CDC_ACM_HOST_SERIAL_STATE:
        s->info.state_events++;
        s->info.serial_state = ev->data.serial_state.val;
        break;
    default:
        break;
    }
}

static void on_new_dev(usb_device_handle_t dev)
{
    const usb_device_desc_t *dd = NULL;
    usb_device_info_t di;
    if (usb_host_get_device_descriptor(dev, &dd) != ESP_OK || usb_host_device_info(dev, &di) != ESP_OK) {
        return;
    }
    ESP_LOGI(TAG, "USB device %04x:%04x at address %u, hub port %u, %s speed", dd->idVendor, dd->idProduct,
             di.dev_addr, di.parent.port_num, di.speed == USB_SPEED_FULL ? "full" : di.speed == USB_SPEED_LOW ? "low" : "high");
    if (dd->idVendor != PL2303_VID || dd->bDeviceClass == USB_CLASS_HUB) {
        return;
    }
    ev_t e = {
        .kind = EV_NEW,
        .dev_addr = di.dev_addr,
        .hub_port = di.parent.port_num,
        .dev_class = dd->bDeviceClass,
        .mps0 = dd->bMaxPacketSize0,
        .vid = dd->idVendor,
        .pid = dd->idProduct,
        .bcd_device = dd->bcdDevice,
    };
    (void)xQueueSend(s_evq, &e, 0);
}

/* ------------------------------------------------------------------------------------------ */
/* Open / close ("usb_ser")                                                                    */
/* ------------------------------------------------------------------------------------------ */

/*
 * Open the cable through the CDC-ACM driver and, unless `pipes_only`, bring the PL2303 up. A
 * re-open after a transfer error only needs new pipes: the chip keeps its line coding and flow
 * control, and its start-up sequence would reset the data pipes and drop the bytes it holds.
 */
static esp_err_t open_dev(slot_t *s, const ev_t *e, bool pipes_only, pl2303_type_t known,
                          cdc_acm_dev_hdl_t *h_out, pl2303_type_t *type_out)
{
    const cdc_acm_host_open_config_t oc = {
        .vid = e->vid,
        .pid = e->pid,
        .interface_idx = 0,
        .dev_addr = e->dev_addr,
        .connection_timeout_ms = 1000,
        .out_buffer_size = 256,
        .in_buffer_size = 0, /* endpoint MPS (64 at Full Speed) */
        .event_cb = on_event,
        .data_cb = on_rx,
        .user_arg = s,
    };
    cdc_acm_dev_hdl_t h = NULL;
    esp_err_t err = cdc_acm_host_open(&oc, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "open %04x:%04x at hub port %u: %s", e->vid, e->pid, e->hub_port, esp_err_to_name(err));
        return err;
    }
    if (pipes_only) {
        *h_out = h;
        *type_out = known;
        return ESP_OK;
    }
    pl2303_type_t type = pl2303_detect(h, e->dev_class, e->mps0);
    err = pl2303_init(h, type);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s init at hub port %u: %s", pl2303_type_name(type), e->hub_port, esp_err_to_name(err));
        cdc_acm_host_close(h);
        return err;
    }
    *h_out = h;
    *type_out = type;
    return ESP_OK;
}

/* Wait until no write runs on the slot (callers have blocked new ones). */
static void wait_writers(slot_t *s)
{
    for (int t = 0; t < 200; t++) { /* 2 s covers any write time-out */
        xSemaphoreTake(s_lock, portMAX_DELAY);
        uint8_t w = s->writers;
        xSemaphoreGive(s_lock);
        if (w == 0) {
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/*
 * After a transfer error: close the cable and open new pipes to it. Keeps the slot and its `gen`,
 * so the user of the slot keeps its role. Seen on the board (2026-11-28) with a PL2303GT
 * (067b:23c3) behind the hub, in whichever hub port: a bulk IN transfer error (status 1) every
 * 15-40 s; the PL2303GC (067b:23a3) on the same hub had none. Linux resubmits after such an error;
 * the CDC-ACM driver stops receiving instead.
 */
static void recover_cable(int idx)
{
    slot_t *s = &s_slot[idx];
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s->recover_queued = false;
    cdc_acm_dev_hdl_t h = s->info.open ? s->hdl : NULL;
    if (h) {
        s->recovering = true;
    }
    const ev_t dev = s->dev;
    const pl2303_type_t known = s->type;
    xSemaphoreGive(s_lock);
    if (h == NULL) {
        return;
    }
    wait_writers(s);
    cdc_acm_host_close(h);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s->hdl = NULL;
    xSemaphoreGive(s_lock);
    vTaskDelay(pdMS_TO_TICKS(20));

    cdc_acm_dev_hdl_t nh = NULL;
    pl2303_type_t type;
    esp_err_t err = open_dev(s, &dev, true, known, &nh, &type);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (err == ESP_OK) {
        s->hdl = nh;
        s->type = type;
        s->info.recoveries++;
    } else {
        s->info.open = false; /* gone: the slot is free again */
    }
    s->recovering = false;
    xSemaphoreGive(s_lock);
    if (err == ESP_OK) {
        ESP_LOGW(TAG, "slot %d: re-opened after the transfer error (%lu so far)", idx, (unsigned long)s->info.recoveries);
    } else {
        ESP_LOGE(TAG, "slot %d: re-open failed (%s), slot closed", idx, esp_err_to_name(err));
    }
}

static void open_cable(const ev_t *e)
{
    int idx = -1;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < USB_SERIAL_MAX_PORTS; i++) {
        if (!s_slot[i].info.open && s_slot[i].hdl == NULL) {
            idx = i;
            break;
        }
    }
    xSemaphoreGive(s_lock);
    if (idx < 0) {
        ESP_LOGW(TAG, "no free slot for the cable at hub port %u", e->hub_port);
        return;
    }
    slot_t *s = &s_slot[idx];
    cdc_acm_dev_hdl_t h = NULL;
    pl2303_type_t type;
    if (open_dev(s, e, false, PL2303_TYPE_HX, &h, &type) != ESP_OK) {
        return;
    }
    port_flush(s);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s->dev = *e;
    s->recover_queued = false;
    s->hdl = h;
    s->type = type;
    usb_serial_info_t *in = &s->info;
    in->vid = e->vid;
    in->pid = e->pid;
    in->bcd_device = e->bcd_device;
    in->dev_addr = e->dev_addr;
    in->hub_port = e->hub_port;
    strlcpy(in->chip, pl2303_type_name(type), sizeof in->chip);
    in->baud = 0;
    /* Counters belong to this cable, not to the one the slot held before. */
    in->rx_bytes = in->tx_bytes = in->rx_dropped = in->rx_events = 0;
    in->errors = in->recoveries = in->state_events = 0;
    in->last_error = 0;
    in->serial_state = 0;
    in->gen++;
    in->open = true;
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "slot %d: %s (bcdDevice %04x) at hub port %u", idx, in->chip, e->bcd_device, e->hub_port);
}

static void close_cable(cdc_acm_dev_hdl_t h)
{
    for (int i = 0; i < USB_SERIAL_MAX_PORTS; i++) {
        slot_t *s = &s_slot[i];
        xSemaphoreTake(s_lock, portMAX_DELAY);
        bool match = s->hdl == h;
        if (match) {
            s->info.open = false;
        }
        xSemaphoreGive(s_lock);
        if (match) {
            ESP_LOGW(TAG, "slot %d: cable at hub port %u unplugged", i, s->info.hub_port);
            /* No new write starts now that `open` is false; wait for one in progress (its
             * transfer fails at once on a gone device). */
            wait_writers(s);
            cdc_acm_host_close(h);
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s->hdl = NULL;
            xSemaphoreGive(s_lock);
            return;
        }
    }
}

static void usb_ser_task(void *arg)
{
    (void)arg;
    for (;;) {
        ev_t e;
        if (xQueueReceive(s_evq, &e, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (e.kind == EV_NEW) {
            open_cable(&e);
        } else if (e.kind == EV_RECOVER) {
            recover_cable(e.slot);
        } else {
            close_cable(e.hdl);
        }
    }
}

/* ------------------------------------------------------------------------------------------ */
/* API                                                                                         */
/* ------------------------------------------------------------------------------------------ */

esp_err_t usb_serial_start(void)
{
    ESP_RETURN_ON_FALSE(s_lock == NULL, ESP_ERR_INVALID_STATE, TAG, "started twice");
    s_lock = xSemaphoreCreateMutex();
    s_evq = xQueueCreate(8, sizeof(ev_t));
    ESP_RETURN_ON_FALSE(s_lock && s_evq, ESP_ERR_NO_MEM, TAG, "no memory");
    for (int i = 0; i < USB_SERIAL_MAX_PORTS; i++) {
        slot_t *s = &s_slot[i];
        s->rx = xStreamBufferCreate(RX_BUF_BYTES, 1);
        ESP_RETURN_ON_FALSE(s->rx, ESP_ERR_NO_MEM, TAG, "no memory");
        s->port = (serial_port_t){ .write = port_write, .read = port_read, .flush_rx = port_flush, .ctx = s };
    }

    const usb_host_config_t hc = {
        .intr_flags = ESP_INTR_FLAG_LOWMED,
#ifdef USB_DWC_HAL_INIT_HAS_CONFIG
        .fsls_only = FSLS_ONLY,
#endif
    };
    ESP_RETURN_ON_ERROR(usb_host_install(&hc), TAG, "usb_host_install");
    BaseType_t ok = xTaskCreatePinnedToCore(usb_fs_task, "usb_fs", 3072, NULL, PRIO_FS, NULL, CORE);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "usb_fs task");
    ok = xTaskCreatePinnedToCore(usb_lib_task, "usb_lib", 4096, NULL, PRIO_LIB, NULL, CORE);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "usb_lib task");

    const cdc_acm_host_driver_config_t dc = {
        .driver_task_stack_size = 4096,
        .driver_task_priority = PRIO_CDC,
        .xCoreID = CORE,
        .new_dev_cb = on_new_dev,
    };
    ESP_RETURN_ON_ERROR(cdc_acm_host_install(&dc), TAG, "cdc_acm_host_install");
    ok = xTaskCreatePinnedToCore(usb_ser_task, "usb_ser", 4096, NULL, PRIO_SER, NULL, CORE);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "usb_ser task");
    ESP_LOGI(TAG, "USB host on the HS port (hub support on), waiting for PL2303 cables");
    return ESP_OK;
}

bool usb_serial_info(int slot, usb_serial_info_t *out)
{
    if (slot < 0 || slot >= USB_SERIAL_MAX_PORTS || s_lock == NULL) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_slot[slot].info;
    xSemaphoreGive(s_lock);
    return true;
}

esp_err_t usb_serial_set_line(int slot, uint32_t baud, uint8_t data_bits, char parity, uint8_t stop_bits)
{
    ESP_RETURN_ON_FALSE(slot >= 0 && slot < USB_SERIAL_MAX_PORTS && s_lock, ESP_ERR_INVALID_ARG, TAG, "slot %d", slot);
    slot_t *s = &s_slot[slot];
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cdc_acm_dev_hdl_t h = (s->info.open && !s->recovering) ? s->hdl : NULL;
    /* Only when it changes, as Linux's pl2303 driver does: a SET_LINE_CODING while a bulk IN
     * transfer waits is suspected of the transfer errors seen on the board (2026-11-28). */
    bool same = s->info.baud == baud && s->info.data_bits == data_bits && s->info.parity == parity &&
                s->info.stop_bits == stop_bits;
    xSemaphoreGive(s_lock);
    ESP_RETURN_ON_FALSE(h, ESP_ERR_INVALID_STATE, TAG, "slot %d not open", slot);
    if (same) {
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(pl2303_set_line(h, baud, data_bits, parity, stop_bits), TAG, "slot %d line", slot);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s->info.baud = baud;
    s->info.data_bits = data_bits;
    s->info.parity = parity;
    s->info.stop_bits = stop_bits;
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

void usb_serial_print_info(int slot)
{
    usb_serial_info_t in;
    if (!usb_serial_info(slot, &in) || !in.open) {
        printf("slot %d not open\n", slot);
        return;
    }
    slot_t *s = &s_slot[slot];
    printf("slot %d: %s %04x:%04x bcdDevice %04x, hub port %u\n", slot, in.chip, in.vid, in.pid, in.bcd_device, in.hub_port);
    printf("  rx %lu bytes in %lu transfers, dropped %lu; tx %lu bytes\n", (unsigned long)in.rx_bytes,
           (unsigned long)in.rx_events, (unsigned long)in.rx_dropped, (unsigned long)in.tx_bytes);
    printf("  transfer errors %lu (last status %d), re-opened %lu time(s)\n", (unsigned long)in.errors, in.last_error,
           (unsigned long)in.recoveries);
    printf("  line status reports %lu, last 0x%04x (bit 0 DCD, 1 DSR, 2 break, 3 ring, 4 framing, 5 parity, 6 overrun)\n",
           (unsigned long)in.state_events, in.serial_state);
    uint8_t lc[7] = { 0 };
    esp_err_t err = pl2303_get_line(s->hdl, lc);
    if (err == ESP_OK) {
        printf("  chip line coding: %lu baud, stop code %u, parity %u, %u data bits (set: %lu %u%c%u)\n",
               (unsigned long)(lc[0] | lc[1] << 8 | lc[2] << 16 | (uint32_t)lc[3] << 24), lc[4], lc[5], lc[6],
               (unsigned long)in.baud, in.data_bits, in.parity ? in.parity : '-', in.stop_bits);
    } else {
        printf("  GET_LINE_CODING: %s\n", esp_err_to_name(err));
    }
    uint8_t flow = 0;
    err = pl2303_read_flow(s->hdl, s->type, &flow);
    if (err == ESP_OK) {
        printf("  flow control register 0x%02x (%s)\n", flow,
               s->type == PL2303_TYPE_HXN ? ((flow & 0x1C) == 0x1C ? "HXN: none" : (flow & 0x1C) == 0x18 ? "HXN: RTS/CTS" : "HXN: other")
                                          : ((flow & 0xF0) == 0 ? "HX: none" : "HX: on"));
    } else {
        printf("  flow control register: %s\n", esp_err_to_name(err));
    }
}

const serial_port_t *usb_serial_port(int slot)
{
    if (slot < 0 || slot >= USB_SERIAL_MAX_PORTS) {
        return NULL;
    }
    return &s_slot[slot].port;
}
