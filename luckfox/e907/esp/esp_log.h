/* Stand-in for ESP-IDF's esp_log.h on the E907: lines go to a ring that a low-priority task sends
 * to Linux over RPMsg (master/e907_esp.c), so logging never blocks the caller. Debug and verbose
 * levels are compiled out. */
#pragma once

void e907_log(char level, const char *tag, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

#define ESP_LOGE(tag, fmt, ...) e907_log('E', tag, fmt, ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) e907_log('W', tag, fmt, ##__VA_ARGS__)
#define ESP_LOGI(tag, fmt, ...) e907_log('I', tag, fmt, ##__VA_ARGS__)
#define ESP_LOGD(tag, fmt, ...) do { (void)(tag); } while (0)
#define ESP_LOGV(tag, fmt, ...) do { (void)(tag); } while (0)
