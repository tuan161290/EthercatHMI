/*
 * Application core (app_core.h): machine data, the HMI, the EtherCAT master (ecat_master.h, run
 * here on the board's EMAC), alarms, Wi-Fi and the console. Every app in firmware/apps calls
 * app_core_start() from its app_main().
 *
 * Core 1: EMAC RX task + "ecat" task (scan, configuration, cyclic process data).
 * Core 0: "ecat_mon" (statistics, HMI status), "ecat_chk" (slave recovery), console REPL, LVGL HMI.
 */

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "app_alarms.h"
#ifdef ESP_PLATFORM
#include "app_cache.h"
#include "app_restart.h"
#endif
#include "app_console.h"
#include "app_core.h"
#include "board_eth.h"
#include "ecat_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hmi.h"
#include "machine_alarm.h"
#include "machine_clock.h"
#include "machine_params.h"
#include "machine_store.h"
#include "net.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "soem_esp.h"


static const char *TAG = "ecat";

#define EMAC_RX_TASK_PRIO (CONFIG_SOEM_RT_TASK_PRIO + 1) /* must preempt the cycle task on core 1 */

/* ---- EtherCAT master on the board's EMAC ---- */

static void eth_start(void)
{
    esp_eth_handle_t eth;
    bool full_100m = false;
    ESP_ERROR_CHECK(board_eth_init(EMAC_RX_TASK_PRIO, &eth));
    ESP_ERROR_CHECK(soem_esp_attach(eth));
    ESP_ERROR_CHECK(esp_eth_start(eth));
    while (board_eth_wait_link(eth, 5000, &full_100m) == ESP_ERR_TIMEOUT) {
        ESP_LOGW(TAG, "no Ethernet link yet, plug in the first EtherCAT slave (IN port)");
    }
    if (!full_100m) {
        ESP_LOGW(TAG, "link is not 100M full duplex: EtherCAT will not work reliably");
    }
}

#if CONFIG_APP_HMI
/* EtherCAT chip in the HMI title bar, every monitor period. */
static void on_status(const ecat_master_status_t *s)
{
    static const hmi_bus_state_t map[] = {
        [ECAT_MASTER_NO_LINK] = HMI_BUS_NO_LINK, [ECAT_MASTER_STARTING] = HMI_BUS_STARTING,
        [ECAT_MASTER_HELD] = HMI_BUS_HELD,       [ECAT_MASTER_OP] = HMI_BUS_OP,
        [ECAT_MASTER_OP_FAULT] = HMI_BUS_OP_FAULT,
    };
    const hmi_bus_status_t st = {
        .state = map[s->state],
        .slaves = s->slaves,
        .cycle_us = s->cycle_us,
        .jitter_us = s->jitter_us,
        .rtt_avg_us = s->rtt_avg_us,
        .rtt_max_us = s->rtt_max_us,
        .overruns = s->overruns,
    };
    hmi_publish_bus_status(&st);
}

/* From the HMI (LVGL task, core 0). */
static bool hmi_bus_request(hmi_bus_req_t req)
{
    static const char *const names[] = {[HMI_BUS_REQ_SCAN] = "scan", [HMI_BUS_REQ_ACCEPT] = "accept",
                                        [HMI_BUS_REQ_RECHECK] = "re-check"};
    ecat_master_cmd_t cmd;
    switch (req) {
    case HMI_BUS_REQ_SCAN:
        cmd = ECAT_MASTER_CMD_SCAN;
        break;
    case HMI_BUS_REQ_RECHECK:
        cmd = ECAT_MASTER_CMD_RECHECK;
        break;
    case HMI_BUS_REQ_ACCEPT:
        cmd = ECAT_MASTER_CMD_ACCEPT;
        break;
    default:
        return false;
    }
    ESP_LOGI(TAG, "HMI request: %s", names[req]);
    return ecat_master_request(cmd, ECAT_MASTER_FROM_HMI);
}
#endif

#if CONFIG_APP_ECAT_GO_OP
#define GO_OP true
#else
#define GO_OP false
#endif
#if CONFIG_APP_TOPOLOGY_AUTO_ACCEPT
#define AUTO_ACCEPT true
#else
#define AUTO_ACCEPT false
#endif

static const ecat_master_port_t s_ecat_port = {
    .ifname = "eth0",
    .cycle_us = CONFIG_APP_ECAT_CYCLE_US,
    .monitor_period_ms = CONFIG_APP_ECAT_MONITOR_PERIOD_MS,
    .go_op = GO_OP,
    .auto_accept = AUTO_ACCEPT,
    .rt_core = CONFIG_SOEM_RT_CORE,
    .rt_prio = CONFIG_SOEM_RT_TASK_PRIO,
    .worker_prio = CONFIG_SOEM_WORKER_TASK_PRIO,
    .net_start = eth_start,
    .link_is_up = board_eth_link_is_up,
#if CONFIG_APP_HMI
    .on_status = on_status,
#endif
};

/* Called from the console task (core 0). */
bool app_ecat_request(app_cmd_t cmd)
{
    static const ecat_master_cmd_t map[] = {
        [APP_CMD_SHOW] = ECAT_MASTER_CMD_SHOW,       [APP_CMD_SCAN] = ECAT_MASTER_CMD_SCAN,
        [APP_CMD_ACCEPT] = ECAT_MASTER_CMD_ACCEPT,   [APP_CMD_RECHECK] = ECAT_MASTER_CMD_RECHECK,
        [APP_CMD_FORGET] = ECAT_MASTER_CMD_FORGET,   [APP_CMD_STOP] = ECAT_MASTER_CMD_STOP,
        [APP_CMD_SELFTEST] = ECAT_MASTER_CMD_SELFTEST,
    };
    return ecat_master_request(map[cmd], ECAT_MASTER_FROM_CONSOLE);
}

/* ---- LCD panel variant (New/Old), stored in NVS so it can be changed without rebuilding ---- */

#define NVS_BOARD_NS  "board"
#define NVS_PANEL_KEY "panel"

static board_lcd_panel_t s_panel_active;

static board_lcd_panel_t panel_load(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open(NVS_BOARD_NS, NVS_READONLY, &h) == ESP_OK) {
        (void)nvs_get_u8(h, NVS_PANEL_KEY, &v);
        nvs_close(h);
    }
    return (v == BOARD_LCD_PANEL_NEW || v == BOARD_LCD_PANEL_OLD) ? (board_lcd_panel_t)v : board_lcd_panel_default();
}

/* Called from the console task (core 0). */
bool app_panel_request(const char *arg)
{
    if (arg == NULL) {
        printf("Panel in use: %s. Stored for the next start: %s. menuconfig default: %s.\n",
               board_lcd_panel_name(s_panel_active), board_lcd_panel_name(panel_load()),
               board_lcd_panel_name(board_lcd_panel_default()));
        return true;
    }
    board_lcd_panel_t p = strcmp(arg, "new") == 0 ? BOARD_LCD_PANEL_NEW
                          : strcmp(arg, "old") == 0 ? BOARD_LCD_PANEL_OLD
                                                    : (board_lcd_panel_t)0;
    if (p == 0) {
        printf("Use 'panel new' or 'panel old'.\n");
        return false;
    }
    if (ecat_master_in_op()) {
        printf("The bus is in OP and flash is not written in OP: stop the machine and type 'stop' first.\n");
        return false;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_BOARD_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_u8(h, NVS_PANEL_KEY, (uint8_t)p);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    if (err != ESP_OK) {
        printf("Saving failed: %s\n", esp_err_to_name(err));
        return false;
    }
    printf("Saved: %s panel. Press RESET or power-cycle the board to apply.\n", board_lcd_panel_name(p));
    return true;
}

/* Flash is erased only outside OP: an erase stalls both cores for longer than the drives' watchdog.
 * The machine store appends in OP (page programs only) and compacts when this allows it. */
static bool flash_write_allowed(void)
{
    return !ecat_master_in_op();
}

/* Called from the alarm supervisor (core 0). Torn reads only delay an alarm by one poll. */
void app_bus_info(app_bus_info_t *out)
{
    ecat_master_status_t st;
    ecat_master_status(&st);
    out->link_up = st.link_up;
    out->in_op = st.in_op;
    out->holding = st.holding;
    out->n_blocked = st.n_blocked;
    out->wkc_errors = st.wkc_errors;
}

void app_core_start(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    /* Machine data, clock and alarms (core 0). */
    ESP_ERROR_CHECK(machine_store_init(flash_write_allowed));
    ESP_ERROR_CHECK(machine_alarm_init());
    machine_timers_init();
    (void)machine_clock_init(); /* logs its own errors; the HMI shows "Clock not set" */
#ifdef ESP_PLATFORM
    app_restart_init(); /* why this start; after the clock, which runs on across a software reset */
    app_cache_check();  /* the esp-idf#19369 workaround is in place */
#endif

    s_panel_active = panel_load();
#if CONFIG_APP_HMI
    /* Before the EtherCAT tasks: the HMI's 96 KB draw buffer needs one contiguous DMA-capable
     * block of internal RAM, which their stacks would split. This runs in app_main on core 0, so
     * the display and touch interrupts land there. */
    const hmi_config_t hmi_cfg = {
        .panel = s_panel_active,
        .brightness = CONFIG_HMI_BRIGHTNESS,
        .bus_request = hmi_bus_request,
    };
    err = hmi_start(&hmi_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HMI start failed (%s); EtherCAT keeps running", esp_err_to_name(err));
    }
#if CONFIG_BOARD_GUITION_JC1060
    ESP_LOGI(TAG, "LCD panel: %s. Wrong colours, flicker or a black screen: type 'panel old' or 'panel new', "
             "then press RESET.", board_lcd_panel_name(s_panel_active));
#else
    ESP_LOGI(TAG, "Board %s, panel %s", BOARD_NAME, board_lcd_panel_name(s_panel_active));
#endif
#endif

    ecat_master_start(&s_ecat_port);
    app_alarms_start();
    /* Wi-Fi (ESP32-C6) and NTP, core 0. After the HMI and EtherCAT have their internal RAM. */
    err = net_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "network start failed (%s)", esp_err_to_name(err));
    }
#if CONFIG_APP_ECAT_CONSOLE
    ESP_ERROR_CHECK(app_console_start());
#endif
}
