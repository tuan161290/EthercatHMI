/*
 * Pin map of the board selected in Kconfig (CONFIG_BOARD_*). Every GPIO number used by the firmware
 * lives here.
 *
 * Guition JC1060P470C_I_W_Y (ESP32-P4 in module U3 "JC-ESP32P4-M3"). Sources:
 *   SCH = vendor/JC1060/5-Schematic/JC1060P470C_I_W_Y-V1.0.pdf p.1
 *   docs/BOARD.md section 2 has the full reconciled table.
 *
 * Waveshare ESP32-P4-Module-DEV-KIT (SKU 30560) with the 10.1-DSI-TOUCH-A. Sources:
 *   WS-DOC = https://docs.waveshare.com/ESP32-P4-Module-DEV-KIT (pin table, read 2026-12-12)
 *   WS-BSP = waveshareteam/Waveshare-ESP32-components bsp/esp32_p4_nano, include/bsp/esp32_p4_nano.h
 *   docs/BOARD_WAVESHARE.md has the table and what is still unverified.
 */

#pragma once

#include "sdkconfig.h"

/* ---- Ethernet: RMII PHY, the same pins on both boards ---- */
/* Guition: SCH net-label box next to U3; identical to ETH_ESP32_EMAC_DEFAULT_CONFIG() for P4.
 * Waveshare: WS-DOC pin table (MDC 31, MDIO 52, PHY reset 51, REF_CLK 50, TXD0 34, TXD1 35,
 * TXEN 49, RXD0 29, RXD1 30, RXDV 28). */
#define BOARD_ETH_MDC_GPIO        31
#define BOARD_ETH_MDIO_GPIO       52   /* Guition: R41 1.5k pull-up */
#define BOARD_ETH_PHY_RST_GPIO    51   /* IDF default (5) is wrong for both boards */
#define BOARD_ETH_PHY_ADDR        1    /* Guition: PHY_AD0 pulled up by R47. Waveshare: UNVERIFIED (IP101 pin names in its schematic) */
#define BOARD_ETH_REF_CLK_GPIO    50   /* Guition: 50 MHz from PHY 50M_CLKO -> EMAC_CLK_EXT_IN. Waveshare: direction UNVERIFIED */
#define BOARD_ETH_TX_EN_GPIO      49
#define BOARD_ETH_TXD0_GPIO       34
#define BOARD_ETH_TXD1_GPIO       35   /* also the BOOT button on both boards: do not press it at runtime */
#define BOARD_ETH_CRS_DV_GPIO     28
#define BOARD_ETH_RXD0_GPIO       29
#define BOARD_ETH_RXD1_GPIO       30

/* ---- I2C bus 1: touch and everything else on it ---- */
#define BOARD_I2C_SDA_GPIO        7    /* Guition BSP-H:70, FPC3 pin 5. Waveshare WS-DOC, WS-BSP BSP_I2C_SDA */
#define BOARD_I2C_SCL_GPIO        8    /* Guition BSP-H:69, FPC3 pin 4. Waveshare WS-DOC, WS-BSP BSP_I2C_SCL */

#if CONFIG_BOARD_WAVESHARE_P4_DEVKIT_101

/* ---- Display: 10.1-DSI-TOUCH-A, 800x1280 JD9365, MIPI-DSI 2 lanes ---- */
/* Reset, backlight and touch reset/interrupt are not GPIOs on this panel: its own controller at
 * I2C 0x45 powers it up and sets the backlight (WS-BSP: BSP_LCD_RST, BSP_LCD_BACKLIGHT,
 * BSP_LCD_TOUCH_RST and BSP_LCD_TOUCH_INT are all GPIO_NUM_NC). */
#define BOARD_LCD_RST_GPIO        (-1)
#define BOARD_TOUCH_INT_GPIO      (-1)
#define BOARD_TOUCH_RST_GPIO      (-1)
#define BOARD_LCD_CTRL_I2C_ADDR   0x45 /* panel controller: power (reg 0x95) and backlight (reg 0x96) */

/* ---- Free header pins usable as scope/debug outputs (40-pin header; UNVERIFIED as free) ---- */
#define BOARD_DEBUG_GPIO_A        32
#define BOARD_DEBUG_GPIO_B        33

#else /* Guition JC1060P470C_I_W_Y */

/* ---- Display: 7" 1024x600 MIPI-DSI panel, JD9165 driver IC, on FPC1 (docs/BOARD.md 3.2) ---- */
/* The DSI data/clock lanes are dedicated pads, not GPIOs. */
#define BOARD_LCD_RST_GPIO        0    /* FPC1 pin 4 (SCH DSI_LCD; BSP-H:91). Vendor Arduino/video demos use 5: wrong */
#define BOARD_LCD_BACKLIGHT_GPIO  23   /* MP3202 boost EN, LEDC PWM (SCH; BSP-H:90) */

/* GT911 touch (0x5D), ES8311 codec (0x18) and RX8025T RTC share I2C bus 1. */
#define BOARD_TOUCH_INT_GPIO      21   /* FPC3 pin 2 (SCH Capacitive touch); the vendor BSP leaves it NC */
#define BOARD_TOUCH_RST_GPIO      22   /* FPC3 pin 3 (SCH Capacitive touch); the vendor BSP leaves it NC */

/* ---- Free header pins (JP1) usable as scope/debug outputs ---- */
#define BOARD_DEBUG_GPIO_A        32
#define BOARD_DEBUG_GPIO_B        33

#endif
