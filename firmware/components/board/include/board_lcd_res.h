/*
 * Screen size of the selected board, apart from board_display.h so the HMI simulator can use it too.
 *
 *   BOARD_LCD_H_RES / BOARD_LCD_V_RES: the panel as wired (its frame buffer).
 *   BOARD_UI_H_RES  / BOARD_UI_V_RES:  what the HMI lays out, after BOARD_LCD_ROTATION degrees.
 */

#pragma once

#include "sdkconfig.h"

#if CONFIG_BOARD_WAVESHARE_P4_DEVKIT_101
/* 10.1-DSI-TOUCH-A: "800x1280 resolution (H x V)", portrait (waveshare.com/10.1-dsi-touch-a.htm) */
#define BOARD_LCD_H_RES 800
#define BOARD_LCD_V_RES 1280
#if CONFIG_BOARD_LCD_ROTATION_270
#define BOARD_LCD_ROTATION 270
#else
#define BOARD_LCD_ROTATION 90
#endif
#define BOARD_NAME "Waveshare P4 DEV-KIT 10.1\""
#define BOARD_LCD_FBS 2 /* DPI frame buffers: the HMI draws into the hidden one (hmi_present.c) */
#elif CONFIG_BOARD_LUCKFOX_LUME
/* Luckfox Lume (Linux, luckfox/): the panel is turned by the port's present stage (G2D or software,
 * luckfox/board/board_display_lume.c), not by LVGL, so to the HMI the screen is the landscape picture. */
#define BOARD_LCD_H_RES LUME_UI_H_RES
#define BOARD_LCD_V_RES LUME_UI_V_RES
#define BOARD_LCD_ROTATION 0
#define BOARD_NAME "Luckfox Lume " LUME_PANEL_NAME
#define BOARD_LCD_FBS 1
#else
#define BOARD_LCD_H_RES 1024
#define BOARD_LCD_V_RES 600
#define BOARD_LCD_ROTATION 0
#define BOARD_NAME "Guition JC1060 7\""
#define BOARD_LCD_FBS 1
#endif

#if BOARD_LCD_ROTATION == 90 || BOARD_LCD_ROTATION == 270
#define BOARD_UI_H_RES BOARD_LCD_V_RES
#define BOARD_UI_V_RES BOARD_LCD_H_RES
#else
#define BOARD_UI_H_RES BOARD_LCD_H_RES
#define BOARD_UI_V_RES BOARD_LCD_V_RES
#endif
