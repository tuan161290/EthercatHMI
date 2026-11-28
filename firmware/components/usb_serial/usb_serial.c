/*
 * USB host for the USB-RS232 cables (usb_serial.h).
 *
 * Tasks (all on core 0):
 *   - "usb_lib": runs the USB Host Library and keeps the root port Full Speed only;
 *   - the CDC-ACM driver's own task: calls new_dev_cb() and the data/event callbacks;
 *   - "usb_ser": opens and closes cables (cdc_acm_host_open() blocks, so never from a callback).
 */

#include "usb_serial.h"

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
#include "usb/cdc_acm_host.h"
#include "usb/usb_host.h"
#include "pl2303.h"

static const char *TAG = "usb_ser";

#define RX_BUF_BYTES   1024
#define CORE           0
#define PRIO_LIB       5
#define PRIO_CDC       6   /* above the users of the driver (esp-usb: "higher than the application task") */
#define PRIO_SER       4

typedef struct {
    usb_serial_info_t info;
    cdc_acm_dev_hdl_t hdl;
    pl2303_type_t type;
    StreamBufferHandle_t rx;
    serial_port_t port;
    uint8_t writers;       /* writes in progress: the handle is not closed under them */
} slot_t;

typedef enum { EV_NEW, EV_GONE } ev_kind_t;

typedef struct {
    ev_kind_t kind;
    uint8_t dev_addr;
    uint8_t hub_port;
    uint8_t dev_class;
    uint8_t mps0;
    uint16_t vid, pid, bcd_device;
    cdc_acm_dev_hdl_t hdl; /* EV_GONE */
} ev_t;

static slot_t s_slot[USB_SERIAL_MAX_PORTS];
static SemaphoreHandle_t s_lock;
static QueueHandle_t s_evq;
static volatile bool s_fsls_pending;
static volatile uint8_t s_root_state; /* 0 unknown, 1 FS only, 2 FS only failed */

/* ------------------------------------------------------------------------------------------ */
/* Full Speed only root port (see usb_serial.h)                                                */
/* ------------------------------------------------------------------------------------------ */

/*
 * IDF 6.1 does not have IDF master's usb_dwc_hal_init_with_config() (commit e8032f6, 2026-09-11),
 * which sets HCFG.FSLSSupp before each port reset. Until it does, the two HAL calls that set up
 * the core (init at install, soft reset when the root port recovers) are wrapped (-Wl,--wrap in
 * CMakeLists.txt) and mark the bit as pending. HCFG is a host mode register, and the core switches
 * to host mode some milliseconds after set_defaults() forced it, so the bit is written once
 * GINTSTS.CurMod reads host. The soft reset runs inside the HCD's critical section, so the wrapper
 * must not wait there: the "usb_lib" task writes it within 10 ms, long before the hub's connection
 * debounce (CONFIG_USB_HOST_DEBOUNCE_DELAY_MS, 250 ms) ends and the port is reset.
 */
#ifndef USB_DWC_HAL_INIT_HAS_CONFIG
static usb_dwc_dev_t *volatile s_dwc_hs;

static bool fsls_try_apply(void)
{
    usb_dwc_dev_t *dev = s_dwc_hs;
    if (dev == NULL || !dev->gintsts_reg.curmod) {
        return false;
    }
    usb_dwc_ll_hcfg_set_fsls_supp_only(dev);
    s_fsls_pending = false;
    s_root_state = dev->hcfg_reg.fslssupp ? 1 : 2;
    return true;
}

static void fsls_mark(usb_dwc_hal_context_t *hal)
{
    if (hal->constant_config.hsphy_type == 0) {
        return; /* Full Speed PHY: nothing to do */
    }
    s_dwc_hs = hal->dev;
    s_fsls_pending = true;
    (void)fsls_try_apply();
}

void __real_usb_dwc_hal_init(usb_dwc_hal_context_t *hal, int port_id);
void __real_usb_dwc_hal_core_soft_reset(usb_dwc_hal_context_t *hal);

void __wrap_usb_dwc_hal_init(usb_dwc_hal_context_t *hal, int port_id)
{
    __real_usb_dwc_hal_init(hal, port_id);
    fsls_mark(hal);
}

void __wrap_usb_dwc_hal_core_soft_reset(usb_dwc_hal_context_t *hal)
{
    __real_usb_dwc_hal_core_soft_reset(hal);
    fsls_mark(hal);
}
#else
/* The HAL has the option: usb_host_install() sets it (fsls_only). The wraps stay linked. */
void __real_usb_dwc_hal_init(usb_dwc_hal_context_t *hal, int port_id);
void __real_usb_dwc_hal_core_soft_reset(usb_dwc_hal_context_t *hal);
void __wrap_usb_dwc_hal_init(usb_dwc_hal_context_t *hal, int port_id) { __real_usb_dwc_hal_init(hal, port_id); }
void __wrap_usb_dwc_hal_core_soft_reset(usb_dwc_hal_context_t *hal) { __real_usb_dwc_hal_core_soft_reset(hal); }
static bool fsls_try_apply(void) { return true; }
#endif

const char *usb_serial_root_text(void)
{
    switch (s_root_state) {
    case 1: return "Full Speed only";
    case 2: return "Full Speed only NOT set (HS hub: FS cables will not work)";
    default: return "starting";
    }
}

static void usb_lib_task(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t flags = 0;
        /* Time-out so a pending FS-only write is made within 10 ms (see above). */
        (void)usb_host_lib_handle_events(s_fsls_pending ? pdMS_TO_TICKS(10) : pdMS_TO_TICKS(100), &flags);
        if (s_fsls_pending) {
            (void)fsls_try_apply();
        }
    }
}

/* ------------------------------------------------------------------------------------------ */
/* serial_port_t of a slot                                                                     */
/* ------------------------------------------------------------------------------------------ */

static int port_write(void *ctx, const uint8_t *data, size_t len, uint32_t timeout_ms)
{
    slot_t *s = ctx;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cdc_acm_dev_hdl_t h = s->info.open ? s->hdl : NULL;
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
        ESP_LOGW(TAG, "slot %d: transfer error %d", (int)(s - s_slot), ev->data.error);
        break;
    default:
        break; /* serial state (the PL2303's interrupt endpoint) */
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
        return;
    }
    pl2303_type_t type = pl2303_detect(h, e->dev_class, e->mps0);
    err = pl2303_init(h, type);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s init at hub port %u: %s", pl2303_type_name(type), e->hub_port, esp_err_to_name(err));
        cdc_acm_host_close(h);
        return;
    }
    port_flush(s);
    xSemaphoreTake(s_lock, portMAX_DELAY);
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
             * transfer fails at once on a gone device; 2 s covers any write time-out). */
            for (int t = 0; t < 200; t++) {
                xSemaphoreTake(s_lock, portMAX_DELAY);
                uint8_t w = s->writers;
                xSemaphoreGive(s_lock);
                if (w == 0) {
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(10));
            }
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
        .fsls_only = true,
#endif
    };
    ESP_RETURN_ON_ERROR(usb_host_install(&hc), TAG, "usb_host_install");
#ifdef USB_DWC_HAL_INIT_HAS_CONFIG
    s_root_state = 1;
#endif
    BaseType_t ok = xTaskCreatePinnedToCore(usb_lib_task, "usb_lib", 4096, NULL, PRIO_LIB, NULL, CORE);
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
    cdc_acm_dev_hdl_t h = s->info.open ? s->hdl : NULL;
    xSemaphoreGive(s_lock);
    ESP_RETURN_ON_FALSE(h, ESP_ERR_INVALID_STATE, TAG, "slot %d not open", slot);
    ESP_RETURN_ON_ERROR(pl2303_set_line(h, baud, data_bits, parity, stop_bits), TAG, "slot %d line", slot);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s->info.baud = baud;
    s->info.data_bits = data_bits;
    s->info.parity = parity;
    s->info.stop_bits = stop_bits;
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

const serial_port_t *usb_serial_port(int slot)
{
    if (slot < 0 || slot >= USB_SERIAL_MAX_PORTS) {
        return NULL;
    }
    return &s_slot[slot].port;
}
