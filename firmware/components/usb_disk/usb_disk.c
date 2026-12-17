/*
 * USB flash disk for result files (usb_disk.h). Adapted from WatchButtonInspect's
 * components/result/result.c (disk part, 2026-12-16).
 *
 * Tasks, all on core 0: "usb_disk" owns the disk (mount, append, eject, format); the MSC driver's
 * own "USB MSC" task runs its transfers; "usb_dlib" runs the USB Host Library only when this
 * component installed the host itself.
 */

#include "usb_disk.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_intr_alloc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "usb/msc_host.h"
#include "usb/msc_host_vfs.h"
#include "usb/usb_host.h"

static const char *TAG = "usb_disk";

#define CORE        0
#define PRIO_DISK   3
#define PRIO_MSC    4
#define PRIO_LIB    5
#define TICK_MS     500
#define RETRY_US    5000000 /* after a failed write */
#define FREE_EVERY  20      /* lines between two looks at the free space */

typedef struct {
    enum { EV_CONNECT, EV_GONE, EV_EJECT, EV_WAKE, EV_FORMAT } id;
    uint8_t addr;
    msc_host_device_handle_t dev;
} event_t;

typedef struct {
    char file[USB_DISK_FILE_LEN];
    char hdr[USB_DISK_LINE_LEN];
    char line[USB_DISK_LINE_LEN];
} entry_t;

static QueueHandle_t s_q;
static SemaphoreHandle_t s_lock;
/* Guarded by s_lock */
static usb_disk_status_t s_st;
static EXT_RAM_BSS_ATTR entry_t s_wait[USB_DISK_WAIT_MAX];
static uint32_t s_head; /* oldest line waiting */

/* Task "usb_disk" only */
static msc_host_device_handle_t s_dev;
static msc_host_vfs_handle_t s_vfs;
static EXT_RAM_BSS_ATTR entry_t s_cur;
static EXT_RAM_BSS_ATTR char s_buf[2 * USB_DISK_LINE_LEN + 8];
static char s_path[USB_DISK_FILE_LEN + 8]; /* file whose header was looked at since the mount */
static EXT_RAM_BSS_ATTR char s_hdr[USB_DISK_LINE_LEN + 4]; /* its header, as it stands in the file */
static bool s_cut;       /* its last line has no end (pulled out or power cut while writing) */
static int64_t s_retry_at;

static void lock(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
}

static void unlock(void)
{
    xSemaphoreGive(s_lock);
}

static void post(event_t e)
{
    if (s_q) {
        (void)xQueueSend(s_q, &e, 0);
    }
}

/* ---- USB host ---- */

static void msc_event(const msc_host_event_t *ev, void *arg)
{
    (void)arg;
    event_t e = {0};
    if (ev->event == MSC_DEVICE_CONNECTED) {
        e.id = EV_CONNECT;
        e.addr = ev->device.address;
    } else if (ev->event == MSC_DEVICE_DISCONNECTED) {
        e.id = EV_GONE;
        e.dev = ev->device.handle;
    } else {
        return;
    }
    (void)xQueueSend(s_q, &e, portMAX_DELAY);
}

/* Only when this component installed the host (nobody else runs the library then). */
static void usb_lib_task(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t flags = 0;
        (void)usb_host_lib_handle_events(portMAX_DELAY, &flags);
        if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) {
            (void)usb_host_device_free_all();
        }
    }
}

/* ---- Disk (task "usb_disk") ---- */

static void disk_free_space(void)
{
    uint64_t total = 0, avail = 0;
    if (esp_vfs_fat_info(USB_DISK_MOUNT, &total, &avail) == ESP_OK) {
        lock();
        s_st.total_mb = (uint32_t)(total >> 20);
        s_st.free_mb = (uint32_t)(avail >> 20);
        unlock();
    }
}

static void disk_release(uint8_t state)
{
    if (s_vfs) {
        (void)msc_host_vfs_unregister(s_vfs);
        s_vfs = NULL;
    }
    if (s_dev) {
        const esp_err_t err = msc_host_uninstall_device(s_dev);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "releasing the disk: %s", esp_err_to_name(err));
        }
        s_dev = NULL;
    }
    s_path[0] = '\0';
    lock();
    s_st.state = state;
    s_st.write_error = false;
    s_st.format_failed = false;
    s_st.total_mb = s_st.free_mb = 0;
    unlock();
}

static void disk_ready(void)
{
    s_path[0] = '\0';
    s_retry_at = 0;
    lock();
    s_st.state = USB_DISK_OK;
    s_st.write_error = false;
    s_st.format_failed = false;
    unlock();
    disk_free_space();
    ESP_LOGI(TAG, "USB disk ready: %" PRIu32 " MB free of %" PRIu32 " MB", s_st.free_mb, s_st.total_mb);
}

static void disk_mount(uint8_t addr)
{
    if (s_dev) {
        ESP_LOGW(TAG, "a second USB disk is ignored");
        return;
    }
    esp_err_t err = msc_host_install_device(addr, &s_dev);
    if (err == ESP_OK) {
        const esp_vfs_fat_mount_config_t mount = {.format_if_mount_failed = false, .max_files = 2};
        err = msc_host_vfs_register(s_dev, USB_DISK_MOUNT, &mount, &s_vfs);
    } else {
        s_dev = NULL;
    }
    if (err != ESP_OK) {
        s_vfs = NULL;
        ESP_LOGE(TAG, "USB disk not usable: %s (it must be FAT32)", esp_err_to_name(err));
        lock();
        s_st.state = USB_DISK_BAD; /* s_dev stays open, so that pulling it out is seen */
        unlock();
        return;
    }
    disk_ready();
}

/* A disk that did not mount (s_dev open, no s_vfs): mount it again, formatting it if it has no FAT */
static void disk_format(void)
{
    if (s_dev == NULL || s_vfs != NULL || s_st.state != USB_DISK_BAD) {
        return;
    }
    lock();
    s_st.state = USB_DISK_FORMATTING;
    s_st.format_failed = false;
    unlock();
    ESP_LOGW(TAG, "formatting the USB disk (FAT)");
    const int64_t t0 = esp_timer_get_time();
    /* Clusters of 32 KB: small FATs, so the format is quick also on a big disk */
    const esp_vfs_fat_mount_config_t mount = {
        .format_if_mount_failed = true, .max_files = 2, .allocation_unit_size = 32 * 1024};
    const esp_err_t err = msc_host_vfs_register(s_dev, USB_DISK_MOUNT, &mount, &s_vfs);
    if (err != ESP_OK) {
        s_vfs = NULL;
        ESP_LOGE(TAG, "formatting the USB disk failed: %s", esp_err_to_name(err));
        lock();
        s_st.state = USB_DISK_BAD;
        s_st.format_failed = true;
        unlock();
        return;
    }
    ESP_LOGI(TAG, "USB disk formatted in %lld ms", (long long)((esp_timer_get_time() - t0) / 1000));
    disk_ready();
}

/* What stands in the file already: its header (first line), and whether its last line is complete. */
static void file_look(const char *path)
{
    snprintf(s_path, sizeof(s_path), "%s", path);
    s_hdr[0] = '\0';
    s_cut = false;
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return; /* a new file */
    }
    if (fgets(s_hdr, sizeof(s_hdr), f) == NULL) {
        s_hdr[0] = '\0';
    }
    s_hdr[strcspn(s_hdr, "\r\n")] = '\0';
    if (fseek(f, -1, SEEK_END) == 0) {
        s_cut = fgetc(f) != '\n';
    }
    fclose(f);
}

static bool line_write(const entry_t *e)
{
    char path[USB_DISK_FILE_LEN + 8];
    snprintf(path, sizeof(path), USB_DISK_MOUNT "/%s", e->file);
    if (strcmp(path, s_path) != 0) {
        file_look(path);
    }
    size_t n = 0;
    if (s_cut) {
        n += (size_t)snprintf(s_buf, sizeof(s_buf), "\r\n");
    }
    const bool hdr = e->hdr[0] && strcmp(e->hdr, s_hdr) != 0; /* new file, or other columns than before */
    if (hdr) {
        n += (size_t)snprintf(s_buf + n, sizeof(s_buf) - n, "%s\r\n", e->hdr);
    }
    n += (size_t)snprintf(s_buf + n, sizeof(s_buf) - n, "%s\r\n", e->line);
    if (n >= sizeof(s_buf)) {
        n = sizeof(s_buf) - 1;
    }
    FILE *f = fopen(path, "ab");
    if (f == NULL) {
        ESP_LOGE(TAG, "open %s: %s", path, strerror(errno));
        s_path[0] = '\0';
        return false;
    }
    bool ok = fwrite(s_buf, 1, n, f) == n;
    ok = fflush(f) == 0 && ok;
    ok = fsync(fileno(f)) == 0 && ok;
    ok = fclose(f) == 0 && ok;
    if (!ok) {
        ESP_LOGE(TAG, "write %s: %s", path, strerror(errno));
        s_path[0] = '\0'; /* look at the file again: part of the line may be there */
        return false;
    }
    s_cut = false;
    if (hdr) {
        snprintf(s_hdr, sizeof(s_hdr), "%s", e->hdr);
    }
    lock();
    snprintf(s_st.file, sizeof(s_st.file), "%s", e->file);
    unlock();
    return true;
}

static void write_waiting(void)
{
    while (s_vfs != NULL && esp_timer_get_time() >= s_retry_at) {
        lock();
        const bool any = s_st.waiting > 0 && s_st.state == USB_DISK_OK;
        const uint32_t lost = s_st.lost;
        if (any) {
            s_cur = s_wait[s_head];
        }
        unlock();
        if (!any) {
            return;
        }
        const bool ok = line_write(&s_cur);
        uint32_t written = 0;
        lock();
        s_st.write_error = !ok;
        if (ok) {
            written = ++s_st.written;
            if (lost == s_st.lost) { /* else the oldest one, this one, was dropped meanwhile */
                s_head = (s_head + 1) % USB_DISK_WAIT_MAX;
                s_st.waiting--;
            }
        }
        unlock();
        if (!ok) {
            s_retry_at = esp_timer_get_time() + RETRY_US;
            disk_free_space();
            return;
        }
        if (written % FREE_EVERY == 1) {
            disk_free_space();
        }
        if (uxQueueMessagesWaiting(s_q)) {
            return; /* the disk may be gone */
        }
    }
}

static void disk_task(void *arg)
{
    (void)arg;
    for (;;) {
        event_t e = {.id = EV_WAKE};
        (void)xQueueReceive(s_q, &e, pdMS_TO_TICKS(TICK_MS));
        if (e.id == EV_CONNECT) {
            disk_mount(e.addr);
        } else if (e.id == EV_GONE && e.dev == s_dev) {
            ESP_LOGW(TAG, "USB disk removed");
            disk_release(USB_DISK_NONE);
        } else if (e.id == EV_EJECT && s_dev) {
            write_waiting();
            disk_release(USB_DISK_EJECTED);
            ESP_LOGI(TAG, "USB disk ejected");
        } else if (e.id == EV_FORMAT) {
            disk_format();
        }
        write_waiting();
    }
}

/* ---- API ---- */

bool usb_disk_append(const char *file, const char *header, const char *line)
{
    if (s_lock == NULL || file == NULL || line == NULL) {
        return false;
    }
    lock();
    bool kept = true;
    if (s_st.waiting >= USB_DISK_WAIT_MAX) { /* drop the oldest */
        s_head = (s_head + 1) % USB_DISK_WAIT_MAX;
        s_st.waiting--;
        s_st.lost++;
        kept = false;
    }
    entry_t *e = &s_wait[(s_head + s_st.waiting) % USB_DISK_WAIT_MAX];
    snprintf(e->file, sizeof(e->file), "%s", file);
    snprintf(e->hdr, sizeof(e->hdr), "%s", header ? header : "");
    snprintf(e->line, sizeof(e->line), "%s", line);
    s_st.waiting++;
    unlock();
    post((event_t){.id = EV_WAKE});
    return kept;
}

void usb_disk_status(usb_disk_status_t *out)
{
    if (s_lock == NULL) {
        memset(out, 0, sizeof(*out));
        return;
    }
    lock();
    *out = s_st;
    unlock();
}

void usb_disk_eject(void)
{
    post((event_t){.id = EV_EJECT});
}

void usb_disk_format(void)
{
    post((event_t){.id = EV_FORMAT});
}

esp_err_t usb_disk_start(void)
{
    ESP_RETURN_ON_FALSE(s_lock == NULL, ESP_ERR_INVALID_STATE, TAG, "started twice");
    s_q = xQueueCreate(8, sizeof(event_t));
    s_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_q && s_lock, ESP_ERR_NO_MEM, TAG, "no memory");

    /* The interrupt on core 0, never on EtherCAT's core: install from a core-0 caller. */
    const usb_host_config_t host = {.intr_flags = ESP_INTR_FLAG_LOWMED};
    esp_err_t err = usb_host_install(&host);
    if (err == ESP_OK) {
        ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCore(usb_lib_task, "usb_dlib", 4096, NULL, PRIO_LIB, NULL, CORE) == pdPASS,
                            ESP_ERR_NO_MEM, TAG, "task");
    } else if (err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "USB host not started: %s", esp_err_to_name(err));
        return err;
    } /* else installed by someone else (components/usb_serial), who runs the library */

    const msc_host_driver_config_t msc = {
        .create_backround_task = true, .task_priority = PRIO_MSC, .stack_size = 4096, .core_id = CORE,
        .callback = msc_event,
    };
    ESP_RETURN_ON_ERROR(msc_host_install(&msc), TAG, "msc_host_install");
    /* 8 KB as WatchButtonInspect's result task: FATFS and stdio (fopen, fwrite, fsync) go deep */
    ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCore(disk_task, "usb_disk", 8192, NULL, PRIO_DISK, NULL, CORE) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "task");
    ESP_LOGI(TAG, "waiting for a USB flash disk (FAT32), mounted at " USB_DISK_MOUNT);
    return ESP_OK;
}
