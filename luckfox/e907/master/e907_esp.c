/*
 * What the shared code (components/ecat, the SOEM port) needs from ESP-IDF besides headers, on the
 * E907: logging, esp_err_to_name() and the error-check hook. esp_timer_get_time() is in
 * soem/osal_e907.c (same clock as SOEM's).
 *
 * Logging: e907_log() formats the line on the caller's stack and copies it into a ring inside a
 * short critical section, so the cycle task never waits for RPMsg. A task of the lowest priority
 * sends the lines to Linux (ehmi_send()); when the ring is full new lines are counted and dropped.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ehmi_master.h"

#define LOG_LINES 64
#define LOG_LEN   200

static char s_ring[LOG_LINES][LOG_LEN];
static volatile uint32_t s_head, s_tail, s_dropped;
static TaskHandle_t s_log_task;

void e907_log(char level, const char *tag, const char *fmt, ...)
{
    char line[LOG_LEN];
    va_list ap;
    int n = snprintf(line, sizeof(line), "%c (%u) %s: ", level, (unsigned)(esp_timer_get_time() / 1000), tag);
    if (n < 0 || n >= (int)sizeof(line) - 2) {
        return;
    }
    va_start(ap, fmt);
    int m = vsnprintf(line + n, sizeof(line) - (size_t)n - 1, fmt, ap);
    va_end(ap);
    if (m < 0) {
        return;
    }
    n += m;
    if (n > (int)sizeof(line) - 2) {
        n = (int)sizeof(line) - 2;
    }
    line[n++] = '\n';
    line[n] = '\0';

    taskENTER_CRITICAL();
    if (s_head - s_tail < LOG_LINES) {
        memcpy(s_ring[s_head % LOG_LINES], line, (size_t)n + 1);
        s_head++;
    } else {
        s_dropped++;
    }
    taskEXIT_CRITICAL();
    if (s_log_task) {
        xTaskNotifyGive(s_log_task);
    }
}

static void log_task(void *arg)
{
    char line[LOG_LEN];
    uint32_t dropped_seen = 0;
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(200));
        while (s_tail != s_head) {
            memcpy(line, s_ring[s_tail % LOG_LINES], sizeof(line));
            s_tail++;
            ehmi_send(line, (int)strlen(line));
        }
        if (s_dropped != dropped_seen) {
            snprintf(line, sizeof(line), "W (%u) log: %u line(s) dropped (ring full)\n",
                     (unsigned)(esp_timer_get_time() / 1000), (unsigned)(s_dropped - dropped_seen));
            dropped_seen = s_dropped;
            ehmi_send(line, (int)strlen(line));
        }
    }
}

void e907_log_start(void)
{
    xTaskCreate(log_task, "log", 3072 / sizeof(StackType_t), NULL, 1, &s_log_task);
}

const char *esp_err_to_name(esp_err_t code)
{
    switch (code) {
    case ESP_OK:                     return "ESP_OK";
    case ESP_FAIL:                   return "ESP_FAIL";
    case ESP_ERR_NO_MEM:             return "ESP_ERR_NO_MEM";
    case ESP_ERR_INVALID_ARG:        return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_INVALID_STATE:      return "ESP_ERR_INVALID_STATE";
    case ESP_ERR_INVALID_SIZE:       return "ESP_ERR_INVALID_SIZE";
    case ESP_ERR_NOT_FOUND:          return "ESP_ERR_NOT_FOUND";
    case ESP_ERR_NOT_SUPPORTED:      return "ESP_ERR_NOT_SUPPORTED";
    case ESP_ERR_TIMEOUT:            return "ESP_ERR_TIMEOUT";
    case ESP_ERR_NVS_NOT_FOUND:      return "ESP_ERR_NVS_NOT_FOUND";
    case ESP_ERR_NVS_INVALID_LENGTH: return "ESP_ERR_NVS_INVALID_LENGTH";
    default:                         return "ESP_ERR_?";
    }
}

/* ESP_ERROR_CHECK: on the boards a failed check aborts; here the task stops (the bus is then left
 * to the drives' watchdog), and Linux sees the reason in the log. */
void e907_error_check_failed(esp_err_t rc, const char *file, int line, const char *expr, int fatal)
{
    e907_log('E', "check", "%s failed: %s (0x%x) at %s:%d", expr, esp_err_to_name(rc), (unsigned)rc, file, line);
    if (fatal) {
        vTaskDelay(pdMS_TO_TICKS(500)); /* let the log task send it */
        vTaskSuspend(NULL);
    }
}
