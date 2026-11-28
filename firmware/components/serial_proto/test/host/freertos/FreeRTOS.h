/* Host test stand-in for FreeRTOS (only what modbus_rtu.c uses). */
#pragma once
#include <stdint.h>
typedef uint32_t TickType_t;
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
