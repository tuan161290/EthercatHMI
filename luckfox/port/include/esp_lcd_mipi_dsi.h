#pragma once
#include <stdint.h>
#include "esp_lcd_types.h"
/* hmi_screenshot.c asks for the DPI frame buffer only when hmi_present_front() gives none. */
static inline esp_err_t esp_lcd_dpi_panel_get_frame_buffer(esp_lcd_panel_handle_t p, uint32_t n, void **fb, ...)
{
    (void)p; (void)n; *fb = NULL; return ESP_ERR_NOT_SUPPORTED;
}
