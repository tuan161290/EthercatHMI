/* Stand-in for ESP-IDF's esp_err.h: the shared SOEM port (pdo_layout.c, soem_esp.h) on the E907. */
#pragma once

typedef int esp_err_t;
#define ESP_OK              0
#define ESP_FAIL            -1
#define ESP_ERR_INVALID_ARG 0x102
