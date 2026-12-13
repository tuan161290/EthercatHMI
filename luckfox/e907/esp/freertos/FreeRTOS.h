/* ESP-IDF's FreeRTOS include paths on the E907 (the SDK's FreeRTOS is included without "freertos/").
 * xTaskCreatePinnedToCore: the E907 has one core, and ESP-IDF counts stack sizes in bytes where
 * FreeRTOS counts StackType_t words. */
#pragma once

#include <FreeRTOS.h>
#include <task.h>

#define xTaskCreatePinnedToCore(fn, name, stack_bytes, arg, prio, handle, core) \
    xTaskCreate((fn), (name), (stack_bytes) / sizeof(StackType_t), (arg), (prio), (handle))
