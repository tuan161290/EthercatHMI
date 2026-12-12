/*
 * Display, touch and backlight of the selected board (board_lcd_res.h has the sizes):
 *   Guition JC1060: 7" 1024x600 MIPI-DSI panel (JD9165), GT911 touch, LEDC backlight
 *     (board_display.c; docs/BOARD.md sections 3.2, 3.3 and 5).
 *   Waveshare P4 DEV-KIT + 10.1-DSI-TOUCH-A: 800x1280 JD9365, GT9271 touch, backlight through the
 *     panel's controller at I2C 0x45 (board_display_ws101.c; docs/BOARD_WAVESHARE.md).
 *
 * Call everything from a task on core 0: the DSI/DMA2D and I2C interrupts are installed on the
 * calling core, and core 1 belongs to EtherCAT.
 */

#pragma once

#include "esp_err.h"
#include "esp_lcd_touch.h"
#include "esp_lcd_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#include "board_lcd_res.h"

/**
 * Guition only: the board ships with one of two glass panels behind the same JD9165. They need different
 * init tables and horizontal timing, and cannot be told apart at run time (docs/BOARD.md 5).
 */
typedef enum {
    BOARD_LCD_PANEL_NEW = 1, /*!< "V2" label on the back; factory firmware V3.7 */
    BOARD_LCD_PANEL_OLD = 2, /*!< HKC QD070AS01-1 (inferred); factory firmware V2.x */
} board_lcd_panel_t;

typedef struct {
    esp_lcd_panel_handle_t panel;
    esp_lcd_panel_io_handle_t io;
} board_lcd_t;

/** @return the panel selected in menuconfig (Board > LCD panel variant) */
board_lcd_panel_t board_lcd_panel_default(void);

/** @return "New", "Old" or "?"; on the Waveshare board its panel's name */
const char *board_lcd_panel_name(board_lcd_panel_t panel);

/**
 * Bring up the display (Guition: for `panel`; Waveshare: `panel` is ignored): backlight off, D-PHY
 * power, DSI bus, panel init.
 * The panel then shows its frame buffer; turn the backlight on with board_lcd_backlight_set().
 */
esp_err_t board_lcd_init(board_lcd_panel_t panel, board_lcd_t *out);

/** Backlight brightness 0..100 %. Requires board_lcd_init(). */
esp_err_t board_lcd_backlight_set(int percent);

/**
 * I2C bus 1 (shared with the ES8311 codec and the RTC) and the touch controller (GT911 driver).
 * Guition: RST and INT are driven so the controller always comes up at address 0x5D.
 * Waveshare: GT9271 without RST/INT lines; 0x5D is tried first, then 0x14.
 */
esp_err_t board_touch_init(esp_lcd_touch_handle_t *out);

#ifdef __cplusplus
}
#endif
