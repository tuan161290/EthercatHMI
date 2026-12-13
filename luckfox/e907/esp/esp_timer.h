/* Stand-in for ESP-IDF's esp_timer.h on the E907: microseconds of the 24 MHz system counter, the
 * same time base as SOEM's osal_get_monotonic_time() there (soem/osal_e907.c). */
#pragma once

#include <stdint.h>

int64_t esp_timer_get_time(void);
