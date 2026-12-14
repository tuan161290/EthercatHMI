/*
 * Display, backlight and touch of the Waveshare ESP32-P4-Module-DEV-KIT with the 10.1-DSI-TOUCH-A
 * (docs/BOARD_WAVESHARE.md). Compiled only with CONFIG_BOARD_WAVESHARE_P4_DEVKIT_101.
 *
 * Sources (waveshareteam/Waveshare-ESP32-components, read 2026-12-12):
 *   JD  = display/lcd/esp_lcd_jd9365/esp_lcd_jd9365.c (v2.0.0, Apache-2.0, (c) 2024 Espressif Systems)
 *   JDH = display/lcd/esp_lcd_jd9365/include/esp_lcd_jd9365.h
 *   BSP = bsp/esp32_p4_nano/esp32_p4_nano.c and its Kconfig
 *
 * Differences from the vendor driver, on purpose:
 *   - the panel controller at I2C 0x45 goes through our I2C bus 1 (board_i2c.c): the driver opens
 *     I2C_NUM_1 itself with the legacy API, which clashes with the touch on the same bus;
 *   - the backlight stays off until the HMI has drawn its first frame (the driver turns it on);
 *   - no vendor panel object: the init table goes out on the DBI channel, then the plain DPI panel
 *     is started, which is what the driver's init does.
 * UNVERIFIED on hardware: nothing here has run on the board yet.
 */

#include "sdkconfig.h"

#if CONFIG_BOARD_WAVESHARE_P4_DEVKIT_101

#include "board_display.h"
#include "board_i2c.h"
#include "board_pins.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "board_lcd";

#define DSI_LANES          2      /* "MIPI 2-lane" (waveshare.com DEV-KIT DSI table); BSP lane_num = 2 */
/* CONFIG_BOARD_LCD_RGB888: 24-bit panel and frame buffers (user, 2026-12-14). At 80 MHz the DPI needs
 * 80 x 24 = 1920 Mbit/s on the link, within 2 lanes x 1500 Mbps (CONFIG_BOARD_LCD_DSI_LANE_MBPS). */
#if CONFIG_BOARD_LCD_RGB888
#define LCD_COLMOD    0x77
#define LCD_FB_FORMAT LCD_COLOR_FMT_RGB888
#else
#define LCD_COLMOD    0x55
#define LCD_FB_FORMAT LCD_COLOR_FMT_RGB565
#endif
#define DSI_PHY_LDO_CHAN   3      /* BSP_MIPI_DSI_PHY_PWR_LDO_CHAN; esp_lcd_jd9365_10_1 README: chan 3, 2500 mV */
#define DSI_PHY_LDO_MV     2500
#define CTRL_HZ            100000 /* BSP brightness: scl_speed_hz 100 kHz */
#define CTRL_REG_POWER     0x95   /* JD:133-137: 0x11, then 0x17 */
#define CTRL_REG_BACKLIGHT 0x96   /* JD:139-142 and BSP (10.1-DSI-TOUCH-A: data_addr 0x96, 0..255) */
#define TOUCH_I2C_HZ       400000

/* JD9365 commands (JD:24-29) */
#define JD9365_CMD_PAGE     0xE0
#define JD9365_PAGE_USER    0x00
#define JD9365_CMD_DSI_INT0 0x80
#define JD9365_DSI_2_LANE   0x01
#define LCD_CMD_MADCTL_     0x36
#define LCD_CMD_COLMOD_     0x3A

typedef struct {
    uint8_t cmd;
    const uint8_t *data;
    uint8_t len;
    uint16_t delay_ms;
} init_cmd_t;

/* Init table of the 10.1" 800x1280 panel: the #else branch of vendor_specific_init_default (JD:1231-1454),
 * the one the driver uses for the 10.1-DSI-TOUCH-A (no other CONFIG_BSP_LCD_TYPE_* set). Comments dropped. */
static const init_cmd_t s_init[] = {
    {0xE0, (const uint8_t[]){0x00}, 1, 0},
    {0xE1, (const uint8_t[]){0x93}, 1, 0},
    {0xE2, (const uint8_t[]){0x65}, 1, 0},
    {0xE3, (const uint8_t[]){0xF8}, 1, 0},
    {0x80, (const uint8_t[]){0x01}, 1, 0},
    {0xE0, (const uint8_t[]){0x01}, 1, 0},
    {0x00, (const uint8_t[]){0x00}, 1, 0},
    {0x01, (const uint8_t[]){0x38}, 1, 0},
    {0x03, (const uint8_t[]){0x10}, 1, 0},
    {0x04, (const uint8_t[]){0x38}, 1, 0},
    {0x0C, (const uint8_t[]){0x74}, 1, 0},
    {0x17, (const uint8_t[]){0x00}, 1, 0},
    {0x18, (const uint8_t[]){0xAF}, 1, 0},
    {0x19, (const uint8_t[]){0x00}, 1, 0},
    {0x1A, (const uint8_t[]){0x00}, 1, 0},
    {0x1B, (const uint8_t[]){0xAF}, 1, 0},
    {0x1C, (const uint8_t[]){0x00}, 1, 0},
    {0x35, (const uint8_t[]){0x26}, 1, 0},
    {0x37, (const uint8_t[]){0x09}, 1, 0},
    {0x38, (const uint8_t[]){0x04}, 1, 0},
    {0x39, (const uint8_t[]){0x00}, 1, 0},
    {0x3A, (const uint8_t[]){0x01}, 1, 0},
    {0x3C, (const uint8_t[]){0x78}, 1, 0},
    {0x3D, (const uint8_t[]){0xFF}, 1, 0},
    {0x3E, (const uint8_t[]){0xFF}, 1, 0},
    {0x3F, (const uint8_t[]){0x7F}, 1, 0},
    {0x40, (const uint8_t[]){0x06}, 1, 0},
    {0x41, (const uint8_t[]){0xA0}, 1, 0},
    {0x42, (const uint8_t[]){0x81}, 1, 0},
    {0x43, (const uint8_t[]){0x1E}, 1, 0},
    {0x44, (const uint8_t[]){0x0D}, 1, 0},
    {0x45, (const uint8_t[]){0x28}, 1, 0},
    {0x55, (const uint8_t[]){0x02}, 1, 0},
    {0x57, (const uint8_t[]){0x69}, 1, 0},
    {0x59, (const uint8_t[]){0x0A}, 1, 0},
    {0x5A, (const uint8_t[]){0x2A}, 1, 0},
    {0x5B, (const uint8_t[]){0x17}, 1, 0},
    {0x5D, (const uint8_t[]){0x7F}, 1, 0},
    {0x5E, (const uint8_t[]){0x6A}, 1, 0},
    {0x5F, (const uint8_t[]){0x5B}, 1, 0},
    {0x60, (const uint8_t[]){0x4F}, 1, 0},
    {0x61, (const uint8_t[]){0x4A}, 1, 0},
    {0x62, (const uint8_t[]){0x3D}, 1, 0},
    {0x63, (const uint8_t[]){0x41}, 1, 0},
    {0x64, (const uint8_t[]){0x2A}, 1, 0},
    {0x65, (const uint8_t[]){0x44}, 1, 0},
    {0x66, (const uint8_t[]){0x43}, 1, 0},
    {0x67, (const uint8_t[]){0x44}, 1, 0},
    {0x68, (const uint8_t[]){0x62}, 1, 0},
    {0x69, (const uint8_t[]){0x52}, 1, 0},
    {0x6A, (const uint8_t[]){0x59}, 1, 0},
    {0x6B, (const uint8_t[]){0x4C}, 1, 0},
    {0x6C, (const uint8_t[]){0x48}, 1, 0},
    {0x6D, (const uint8_t[]){0x3A}, 1, 0},
    {0x6E, (const uint8_t[]){0x26}, 1, 0},
    {0x6F, (const uint8_t[]){0x00}, 1, 0},
    {0x70, (const uint8_t[]){0x7F}, 1, 0},
    {0x71, (const uint8_t[]){0x6A}, 1, 0},
    {0x72, (const uint8_t[]){0x5B}, 1, 0},
    {0x73, (const uint8_t[]){0x4F}, 1, 0},
    {0x74, (const uint8_t[]){0x4A}, 1, 0},
    {0x75, (const uint8_t[]){0x3D}, 1, 0},
    {0x76, (const uint8_t[]){0x41}, 1, 0},
    {0x77, (const uint8_t[]){0x2A}, 1, 0},
    {0x78, (const uint8_t[]){0x44}, 1, 0},
    {0x79, (const uint8_t[]){0x43}, 1, 0},
    {0x7A, (const uint8_t[]){0x44}, 1, 0},
    {0x7B, (const uint8_t[]){0x62}, 1, 0},
    {0x7C, (const uint8_t[]){0x52}, 1, 0},
    {0x7D, (const uint8_t[]){0x59}, 1, 0},
    {0x7E, (const uint8_t[]){0x4C}, 1, 0},
    {0x7F, (const uint8_t[]){0x48}, 1, 0},
    {0x80, (const uint8_t[]){0x3A}, 1, 0},
    {0x81, (const uint8_t[]){0x26}, 1, 0},
    {0x82, (const uint8_t[]){0x00}, 1, 0},
    {0xE0, (const uint8_t[]){0x02}, 1, 0},
    {0x00, (const uint8_t[]){0x42}, 1, 0},
    {0x01, (const uint8_t[]){0x42}, 1, 0},
    {0x02, (const uint8_t[]){0x40}, 1, 0},
    {0x03, (const uint8_t[]){0x40}, 1, 0},
    {0x04, (const uint8_t[]){0x5E}, 1, 0},
    {0x05, (const uint8_t[]){0x5E}, 1, 0},
    {0x06, (const uint8_t[]){0x5F}, 1, 0},
    {0x07, (const uint8_t[]){0x5F}, 1, 0},
    {0x08, (const uint8_t[]){0x5F}, 1, 0},
    {0x09, (const uint8_t[]){0x57}, 1, 0},
    {0x0A, (const uint8_t[]){0x57}, 1, 0},
    {0x0B, (const uint8_t[]){0x77}, 1, 0},
    {0x0C, (const uint8_t[]){0x77}, 1, 0},
    {0x0D, (const uint8_t[]){0x47}, 1, 0},
    {0x0E, (const uint8_t[]){0x47}, 1, 0},
    {0x0F, (const uint8_t[]){0x45}, 1, 0},
    {0x10, (const uint8_t[]){0x45}, 1, 0},
    {0x11, (const uint8_t[]){0x4B}, 1, 0},
    {0x12, (const uint8_t[]){0x4B}, 1, 0},
    {0x13, (const uint8_t[]){0x49}, 1, 0},
    {0x14, (const uint8_t[]){0x49}, 1, 0},
    {0x15, (const uint8_t[]){0x5F}, 1, 0},
    {0x16, (const uint8_t[]){0x41}, 1, 0},
    {0x17, (const uint8_t[]){0x41}, 1, 0},
    {0x18, (const uint8_t[]){0x40}, 1, 0},
    {0x19, (const uint8_t[]){0x40}, 1, 0},
    {0x1A, (const uint8_t[]){0x5E}, 1, 0},
    {0x1B, (const uint8_t[]){0x5E}, 1, 0},
    {0x1C, (const uint8_t[]){0x5F}, 1, 0},
    {0x1D, (const uint8_t[]){0x5F}, 1, 0},
    {0x1E, (const uint8_t[]){0x5F}, 1, 0},
    {0x1F, (const uint8_t[]){0x57}, 1, 0},
    {0x20, (const uint8_t[]){0x57}, 1, 0},
    {0x21, (const uint8_t[]){0x77}, 1, 0},
    {0x22, (const uint8_t[]){0x77}, 1, 0},
    {0x23, (const uint8_t[]){0x46}, 1, 0},
    {0x24, (const uint8_t[]){0x46}, 1, 0},
    {0x25, (const uint8_t[]){0x44}, 1, 0},
    {0x26, (const uint8_t[]){0x44}, 1, 0},
    {0x27, (const uint8_t[]){0x4A}, 1, 0},
    {0x28, (const uint8_t[]){0x4A}, 1, 0},
    {0x29, (const uint8_t[]){0x48}, 1, 0},
    {0x2A, (const uint8_t[]){0x48}, 1, 0},
    {0x2B, (const uint8_t[]){0x5F}, 1, 0},
    {0x2C, (const uint8_t[]){0x01}, 1, 0},
    {0x2D, (const uint8_t[]){0x01}, 1, 0},
    {0x2E, (const uint8_t[]){0x00}, 1, 0},
    {0x2F, (const uint8_t[]){0x00}, 1, 0},
    {0x30, (const uint8_t[]){0x1F}, 1, 0},
    {0x31, (const uint8_t[]){0x1F}, 1, 0},
    {0x32, (const uint8_t[]){0x1E}, 1, 0},
    {0x33, (const uint8_t[]){0x1E}, 1, 0},
    {0x34, (const uint8_t[]){0x1F}, 1, 0},
    {0x35, (const uint8_t[]){0x17}, 1, 0},
    {0x36, (const uint8_t[]){0x17}, 1, 0},
    {0x37, (const uint8_t[]){0x37}, 1, 0},
    {0x38, (const uint8_t[]){0x37}, 1, 0},
    {0x39, (const uint8_t[]){0x08}, 1, 0},
    {0x3A, (const uint8_t[]){0x08}, 1, 0},
    {0x3B, (const uint8_t[]){0x0A}, 1, 0},
    {0x3C, (const uint8_t[]){0x0A}, 1, 0},
    {0x3D, (const uint8_t[]){0x04}, 1, 0},
    {0x3E, (const uint8_t[]){0x04}, 1, 0},
    {0x3F, (const uint8_t[]){0x06}, 1, 0},
    {0x40, (const uint8_t[]){0x06}, 1, 0},
    {0x41, (const uint8_t[]){0x1F}, 1, 0},
    {0x42, (const uint8_t[]){0x02}, 1, 0},
    {0x43, (const uint8_t[]){0x02}, 1, 0},
    {0x44, (const uint8_t[]){0x00}, 1, 0},
    {0x45, (const uint8_t[]){0x00}, 1, 0},
    {0x46, (const uint8_t[]){0x1F}, 1, 0},
    {0x47, (const uint8_t[]){0x1F}, 1, 0},
    {0x48, (const uint8_t[]){0x1E}, 1, 0},
    {0x49, (const uint8_t[]){0x1E}, 1, 0},
    {0x4A, (const uint8_t[]){0x1F}, 1, 0},
    {0x4B, (const uint8_t[]){0x17}, 1, 0},
    {0x4C, (const uint8_t[]){0x17}, 1, 0},
    {0x4D, (const uint8_t[]){0x37}, 1, 0},
    {0x4E, (const uint8_t[]){0x37}, 1, 0},
    {0x4F, (const uint8_t[]){0x09}, 1, 0},
    {0x50, (const uint8_t[]){0x09}, 1, 0},
    {0x51, (const uint8_t[]){0x0B}, 1, 0},
    {0x52, (const uint8_t[]){0x0B}, 1, 0},
    {0x53, (const uint8_t[]){0x05}, 1, 0},
    {0x54, (const uint8_t[]){0x05}, 1, 0},
    {0x55, (const uint8_t[]){0x07}, 1, 0},
    {0x56, (const uint8_t[]){0x07}, 1, 0},
    {0x57, (const uint8_t[]){0x1F}, 1, 0},
    {0x58, (const uint8_t[]){0x40}, 1, 0},
    {0x5B, (const uint8_t[]){0x30}, 1, 0},
    {0x5C, (const uint8_t[]){0x00}, 1, 0},
    {0x5D, (const uint8_t[]){0x34}, 1, 0},
    {0x5E, (const uint8_t[]){0x05}, 1, 0},
    {0x5F, (const uint8_t[]){0x02}, 1, 0},
    {0x63, (const uint8_t[]){0x00}, 1, 0},
    {0x64, (const uint8_t[]){0x6A}, 1, 0},
    {0x67, (const uint8_t[]){0x73}, 1, 0},
    {0x68, (const uint8_t[]){0x07}, 1, 0},
    {0x69, (const uint8_t[]){0x08}, 1, 0},
    {0x6A, (const uint8_t[]){0x6A}, 1, 0},
    {0x6B, (const uint8_t[]){0x08}, 1, 0},
    {0x6C, (const uint8_t[]){0x00}, 1, 0},
    {0x6D, (const uint8_t[]){0x00}, 1, 0},
    {0x6E, (const uint8_t[]){0x00}, 1, 0},
    {0x6F, (const uint8_t[]){0x88}, 1, 0},
    {0x75, (const uint8_t[]){0xFF}, 1, 0},
    {0x77, (const uint8_t[]){0xDD}, 1, 0},
    {0x78, (const uint8_t[]){0x2C}, 1, 0},
    {0x79, (const uint8_t[]){0x15}, 1, 0},
    {0x7A, (const uint8_t[]){0x17}, 1, 0},
    {0x7D, (const uint8_t[]){0x14}, 1, 0},
    {0x7E, (const uint8_t[]){0x82}, 1, 0},
    {0xE0, (const uint8_t[]){0x04}, 1, 0},
    {0x00, (const uint8_t[]){0x0E}, 1, 0},
    {0x02, (const uint8_t[]){0xB3}, 1, 0},
    {0x09, (const uint8_t[]){0x61}, 1, 0},
    {0x0E, (const uint8_t[]){0x48}, 1, 0},
    {0x37, (const uint8_t[]){0x58}, 1, 0},
    {0x2B, (const uint8_t[]){0x0F}, 1, 0},
    {0xE0, (const uint8_t[]){0x00}, 1, 0},
    {0xE6, (const uint8_t[]){0x02}, 1, 0},
    {0xE7, (const uint8_t[]){0x0C}, 1, 0},
    {0x11, (const uint8_t[]){0x00}, 1, 120},
    {0x29, (const uint8_t[]){0x00}, 1, 20},
};

static i2c_master_dev_handle_t s_ctrl;
static esp_lcd_panel_handle_t s_panel;

static esp_err_t ctrl_write(uint8_t reg, uint8_t value)
{
    if (s_ctrl == NULL) {
        i2c_master_bus_handle_t bus;
        ESP_RETURN_ON_ERROR(board_i2c_bus(&bus), TAG, "I2C bus");
        const i2c_device_config_t dev = {.device_address = BOARD_LCD_CTRL_I2C_ADDR, .scl_speed_hz = CTRL_HZ};
        ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &dev, &s_ctrl), TAG, "panel controller");
    }
    const uint8_t b[2] = {reg, value};
    return i2c_master_transmit(s_ctrl, b, sizeof(b), 50);
}

board_lcd_panel_t board_lcd_panel_default(void)
{
    return BOARD_LCD_PANEL_NEW; /* one panel only; kept so 'panel' and the NVS value stay harmless */
}

const char *board_lcd_panel_name(board_lcd_panel_t panel)
{
    (void)panel;
    return "10.1-DSI-TOUCH-A";
}

esp_err_t board_lcd_backlight_set(int percent)
{
    ESP_RETURN_ON_FALSE(s_panel, ESP_ERR_INVALID_STATE, TAG, "display not initialised");
    percent = percent < 0 ? 0 : (percent > 100 ? 100 : percent);
    return ctrl_write(CTRL_REG_BACKLIGHT, (uint8_t)(255 * percent / 100)); /* BSP: 255 * percent / 100 */
}

esp_err_t board_lcd_init(board_lcd_panel_t panel, board_lcd_t *out)
{
    (void)panel;
    ESP_RETURN_ON_FALSE(out, ESP_ERR_INVALID_ARG, TAG, "no output");
    esp_err_t ret = ESP_OK;
    esp_lcd_dsi_bus_handle_t dsi = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_handle_t lcd = NULL;

    ESP_LOGI(TAG, "10.1-DSI-TOUCH-A, %d lanes at %d Mbps, rotation %d, %d bpp", DSI_LANES,
             CONFIG_BOARD_LCD_DSI_LANE_MBPS, BOARD_LCD_ROTATION, LCD_COLMOD == 0x77 ? 24 : 16);
    /* Panel power through its controller (JD:133-142), backlight off; the vendor then waits 1 s
     * before it starts the DPI panel (JD:146). */
    ESP_RETURN_ON_ERROR(ctrl_write(CTRL_REG_POWER, 0x11), TAG, "panel controller at 0x%02X does not answer",
                        BOARD_LCD_CTRL_I2C_ADDR);
    ESP_RETURN_ON_ERROR(ctrl_write(CTRL_REG_POWER, 0x17), TAG, "panel power");
    ESP_RETURN_ON_ERROR(ctrl_write(CTRL_REG_BACKLIGHT, 0x00), TAG, "backlight off");
    vTaskDelay(pdMS_TO_TICKS(1100));

    static esp_ldo_channel_handle_t phy_ldo;
    if (phy_ldo == NULL) {
        const esp_ldo_channel_config_t ldo = {.chan_id = DSI_PHY_LDO_CHAN, .voltage_mv = DSI_PHY_LDO_MV};
        ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo, &phy_ldo), TAG, "D-PHY LDO");
    }
    const esp_lcd_dsi_bus_config_t bus = {
        .bus_id = 0,
        .num_data_lanes = DSI_LANES,
        /* 0: IDF picks the source the chip revision has (XTAL on v3.x). MIPI_DSI_PHY_CLK_SRC_DEFAULT is
         * the v1.x PLL_F20M and aborts in mipi_dsi_ll.h on the user's v3.2 chip (2026-12-12). */
        .phy_clk_src = 0,
        .lane_bit_rate_mbps = CONFIG_BOARD_LCD_DSI_LANE_MBPS,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus, &dsi), TAG, "DSI bus");
    const esp_lcd_dbi_io_config_t dbi = {.virtual_channel = 0, .lcd_cmd_bits = 8, .lcd_param_bits = 8};
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_io_dbi(dsi, &dbi, &io), err, TAG, "DBI io");

    /* JD panel_jd9365_init: user page, MADCTL, COLMOD, lane count, then the table. COLMOD 0x55 = RGB565,
     * 0x77 = RGB888 (JD:99-108, by bits_per_pixel). */
    uint8_t id[3] = {0};
    if (esp_lcd_panel_io_rx_param(io, 0x04, id, 3) == ESP_OK) {
        ESP_LOGI(TAG, "LCD ID %02X %02X %02X", id[0], id[1], id[2]);
    }
    ESP_GOTO_ON_ERROR(esp_lcd_panel_io_tx_param(io, JD9365_CMD_PAGE, (const uint8_t[]){JD9365_PAGE_USER}, 1), err, TAG, "page");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_MADCTL_, (const uint8_t[]){0x00}, 1), err, TAG, "MADCTL");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_COLMOD_, (const uint8_t[]){LCD_COLMOD}, 1), err, TAG, "COLMOD");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_io_tx_param(io, JD9365_CMD_DSI_INT0, (const uint8_t[]){JD9365_DSI_2_LANE}, 1), err, TAG,
                      "lanes");
    for (size_t i = 0; i < sizeof(s_init) / sizeof(s_init[0]); i++) {
        ESP_GOTO_ON_ERROR(esp_lcd_panel_io_tx_param(io, s_init[i].cmd, s_init[i].data, s_init[i].len), err, TAG,
                          "init command %u", (unsigned)i);
        if (s_init[i].delay_ms) {
            vTaskDelay(pdMS_TO_TICKS(s_init[i].delay_ms));
        }
    }

    /* JDH:138-156, JD9365_800_1280_PANEL_60HZ_DPI_CONFIG */
    const esp_lcd_dpi_panel_config_t dpi = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = 80,
        .in_color_format = LCD_FB_FORMAT, /* the frame buffers (hmi_present.c writes them with the PPA) */
        .out_color_format = LCD_FB_FORMAT,
        .num_fbs = BOARD_LCD_FBS,
        .video_timing = {
            .h_size = BOARD_LCD_H_RES,
            .v_size = BOARD_LCD_V_RES,
            .hsync_back_porch = 20,
            .hsync_pulse_width = 20,
            .hsync_front_porch = 40,
            .vsync_back_porch = 10,
            .vsync_pulse_width = 4,
            .vsync_front_porch = 30,
        },
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_dpi(dsi, &dpi, &lcd), err, TAG, "DPI panel");
    ESP_GOTO_ON_ERROR(esp_lcd_dpi_panel_enable_dma2d(lcd), err, TAG, "DPI DMA2D");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_init(lcd), err, TAG, "DPI start");

    s_panel = lcd;
    out->panel = lcd;
    out->io = io;
    return ESP_OK;

err:
    if (lcd) {
        esp_lcd_panel_del(lcd);
    }
    if (io) {
        esp_lcd_panel_io_del(io);
    }
    if (dsi) {
        esp_lcd_del_dsi_bus(dsi);
    }
    return ret;
}

/* GT9271 behind the GT911 driver (BSP: esp_lcd_touch_new_i2c_gt911 with ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS).
 * Without RST/INT lines its address depends on how the panel powered it up: 0x5D first, then 0x14. */
esp_err_t board_touch_init(esp_lcd_touch_handle_t *out)
{
    ESP_RETURN_ON_FALSE(out, ESP_ERR_INVALID_ARG, TAG, "no output");
    i2c_master_bus_handle_t i2c;
    ESP_RETURN_ON_ERROR(board_i2c_bus(&i2c), TAG, "I2C bus");
    static const uint8_t addrs[] = {ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS, ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP};
    esp_err_t ret = ESP_ERR_NOT_FOUND;
    for (size_t i = 0; i < sizeof(addrs); i++) {
        if (i2c_master_probe(i2c, addrs[i], 50) != ESP_OK) {
            continue;
        }
        esp_lcd_panel_io_handle_t io = NULL;
        esp_lcd_panel_io_i2c_config_t io_cfg = ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG();
        io_cfg.dev_addr = addrs[i];
        io_cfg.scl_speed_hz = TOUCH_I2C_HZ;
        ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(i2c, &io_cfg, &io), TAG, "touch io");
        static esp_lcd_touch_io_gt911_config_t gt;
        gt.dev_addr = addrs[i];
        const esp_lcd_touch_config_t cfg = {
            .x_max = BOARD_LCD_H_RES, /* the panel's own axes; LVGL turns them with the display */
            .y_max = BOARD_LCD_V_RES,
            .rst_gpio_num = BOARD_TOUCH_RST_GPIO,
            .int_gpio_num = BOARD_TOUCH_INT_GPIO,
            .levels = {.reset = 0, .interrupt = 0},
            .flags = {.swap_xy = 0, .mirror_x = 0, .mirror_y = 0},
            .driver_data = &gt,
        };
        ret = esp_lcd_touch_new_i2c_gt911(io, &cfg, out);
        if (ret == ESP_OK) {
            ESP_LOGI(TAG, "touch controller at 0x%02X", addrs[i]);
            return ESP_OK;
        }
        esp_lcd_panel_io_del(io);
    }
    return ret;
}

#endif /* CONFIG_BOARD_WAVESHARE_P4_DEVKIT_101 */
