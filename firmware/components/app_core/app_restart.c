/*
 * Why the controller started (app_restart.h; user, 2026-12-16, after an unexplained restart of the
 * rotary machine while its log was not kept).
 *
 * At start-up the reset reason (esp_reset_reason()) is logged. After a software error or a watchdog
 * the panic handler has also left what it knew in a record that survives a software reset
 * (.noinit RAM): the error, abort() text, core, task and instruction address. The record is taken
 * by __wrap_esp_panic_handler (linked with -Wl,--wrap=esp_panic_handler, CMakeLists.txt, as IDF's
 * own panic test app does), which then calls the real handler. A record from before a power-on is
 * garbage: it counts only with its magic and checksum and an abnormal reset reason.
 *
 * The clock: this board has no RTC, but the system time runs on across a software reset, so the
 * time of the restart is "now" at start-up (a second or two after the error).
 */

#include "app_restart.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_private/panic_internal.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "machine_clock.h"

static const char *TAG = "restart";

#define MAGIC 0x52535452u /* "RSTR" */

typedef struct {
    uint32_t magic;
    uint32_t sum;          /* over everything after it */
    int32_t core;
    uint32_t addr;
    char reason[48];       /* "Load access fault", "abort() was called", ... */
    char detail[96];       /* abort() text ("assert failed: ..."), or the exception's description */
    char task[16];
} panic_rec_t;

static __NOINIT_ATTR panic_rec_t s_rec;
static char s_text[APP_RESTART_TEXT_LEN];
static char s_when[24]; /* "2026-12-16 16:45:38", or "" without a clock */
static bool s_abnormal;

/* ---- In the panic handler: IRAM only, no library calls ---- */

static IRAM_ATTR void rec_copy(char *dst, size_t n, const char *src)
{
    size_t i = 0;
    if (src) {
        for (; i + 1 < n && src[i]; i++) {
            dst[i] = src[i];
        }
    }
    for (; i < n; i++) {
        dst[i] = '\0';
    }
}

static IRAM_ATTR uint32_t rec_sum(const panic_rec_t *r)
{
    const uint8_t *p = (const uint8_t *)&r->core;
    const uint8_t *end = (const uint8_t *)r + sizeof(*r);
    uint32_t s = 0x9E3779B9u;
    for (; p < end; p++) {
        s = (s ^ *p) * 0x01000193u;
    }
    return s;
}

void __real_esp_panic_handler(panic_info_t *info);

void IRAM_ATTR __wrap_esp_panic_handler(panic_info_t *info)
{
    s_rec.magic = 0;
    s_rec.core = info->core;
    s_rec.addr = (uint32_t)(uintptr_t)info->addr;
    rec_copy(s_rec.reason, sizeof(s_rec.reason), g_panic_abort ? "abort() was called" : info->reason);
    rec_copy(s_rec.detail, sizeof(s_rec.detail), g_panic_abort ? g_panic_abort_details : info->description);
    const TaskHandle_t t = xTaskGetCurrentTaskHandleForCore(info->core);
    rec_copy(s_rec.task, sizeof(s_rec.task), t ? pcTaskGetName(t) : "");
    s_rec.sum = rec_sum(&s_rec);
    s_rec.magic = MAGIC;
    __real_esp_panic_handler(info);
}

/* ---- At start-up ---- */

static const char *reason_text(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON: return "power-on";
    case ESP_RST_EXT: return "reset pin";
    case ESP_RST_SW: return "software restart";
    case ESP_RST_PANIC: return "software error (panic)";
    case ESP_RST_INT_WDT: return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_DEEPSLEEP: return "wake from deep sleep";
    case ESP_RST_BROWNOUT: return "supply voltage dropped (brown-out)";
    case ESP_RST_SDIO: return "reset over SDIO";
    case ESP_RST_USB: return "reset from the PC over USB (flashing or a serial tool)";
    case ESP_RST_JTAG: return "reset over JTAG";
    case ESP_RST_EFUSE: return "eFuse error";
    case ESP_RST_PWR_GLITCH: return "power glitch";
    case ESP_RST_CPU_LOCKUP: return "CPU lock-up (an error inside the error handler)";
    default: return "unknown reason";
    }
}

void app_restart_init(void)
{
    const esp_reset_reason_t r = esp_reset_reason();
    s_abnormal = r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT ||
                 r == ESP_RST_BROWNOUT || r == ESP_RST_PWR_GLITCH || r == ESP_RST_CPU_LOCKUP || r == ESP_RST_EFUSE ||
                 r == ESP_RST_UNKNOWN;
    const bool panic = r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT ||
                       r == ESP_RST_CPU_LOCKUP;
    const bool rec = panic && s_rec.magic == MAGIC && s_rec.sum == rec_sum(&s_rec);
    size_t n = (size_t)snprintf(s_text, sizeof(s_text), "%s", reason_text(r));
    if (rec && n < sizeof(s_text)) {
        s_rec.reason[sizeof(s_rec.reason) - 1] = s_rec.detail[sizeof(s_rec.detail) - 1] = '\0';
        s_rec.task[sizeof(s_rec.task) - 1] = '\0';
        n += (size_t)snprintf(s_text + n, sizeof(s_text) - n, ": %s%s%s, task %s, core %ld, PC 0x%08lx", s_rec.reason,
                              s_rec.detail[0] ? " - " : "", s_rec.detail, s_rec.task[0] ? s_rec.task : "?",
                              (long)s_rec.core, (unsigned long)s_rec.addr);
    }
    s_when[0] = '\0';
    if (machine_clock_valid()) { /* kept across a software reset (no RTC needed) */
        const time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        strftime(s_when, sizeof(s_when), "%Y-%m-%d %H:%M:%S", &tm);
    }
    s_rec.magic = 0; /* reported once */
    if (s_abnormal) {
        ESP_LOGW(TAG, "started after: %s%s%s", s_text, s_when[0] ? ", at " : "", s_when);
    } else {
        ESP_LOGI(TAG, "started after: %s%s%s", s_text, s_when[0] ? ", at " : "", s_when);
    }
}

bool app_restart_abnormal(void)
{
    return s_abnormal;
}

const char *app_restart_text(void)
{
    return s_text;
}

const char *app_restart_when(void)
{
    return s_when;
}
