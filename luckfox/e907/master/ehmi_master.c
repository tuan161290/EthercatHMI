/*
 * EtherCAT master on the E907: the port of components/ecat/ecat_master.c to GMAC1 (soem/oshw_e907.c).
 *
 * Priorities (configMAX_PRIORITIES - n): the cycle task "ecat" n = 2, just below the FreeRTOS
 * timer task; the endpoint's command task n = 4; slave recovery "ecat_chk" n = 5; the monitor
 * (2), the SDO worker (3) and the log task (1) below everything else.
 */
#include <string.h>
#include "ecat_master.h"
#include "ehmi_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soem_e907.h"

static const char *TAG = "e907";
static bool s_started;

static void net_start(void)
{
    /* hal_dwmac_init() needs the PHY's receive clock: release its reset first. */
    soem_e907_phy_reset(false);
    vTaskDelay(pdMS_TO_TICKS(50));
    while (soem_e907_gmac_up() != 0) {
        ESP_LOGE(TAG, "gmac1: init failed (is eth1 down in Linux with its clocks kept on?), retrying");
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
    for (int waited = 0; !soem_e907_link_is_up(); waited += 100) {
        if (waited && waited % 5000 == 0) {
            ESP_LOGW(TAG, "no Ethernet link yet, plug in the first EtherCAT slave (IN port)");
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    ESP_LOGI(TAG, "gmac1: link up");
}

static void on_status(const ecat_master_status_t *st)
{
    (void)st; /* stage 3: to Linux for the HMI */
}

static const ecat_master_port_t s_port = {
    .ifname = "gmac1",
    .cycle_us = 1000,
    .monitor_period_ms = 1000,
    .go_op = true,
    .auto_accept = false,
    .rt_core = 0,
    .rt_prio = configMAX_PRIORITIES - 2,
    .worker_prio = configMAX_PRIORITIES - 5,
    .net_start = net_start,
    .link_is_up = soem_e907_link_is_up,
    .align_deadline = e907_align_deadline,
    .on_status = on_status,
};

void ehmi_master_start(void)
{
    if (s_started) {
        return;
    }
    s_started = true;
    ecat_master_start(&s_port);
}

bool ehmi_master_started(void)
{
    return s_started;
}

static const char *const STATE[] = {
    [ECAT_MASTER_NO_LINK] = "no link", [ECAT_MASTER_STARTING] = "starting", [ECAT_MASTER_HELD] = "held in PRE-OP",
    [ECAT_MASTER_OP] = "OP",           [ECAT_MASTER_OP_FAULT] = "OP with faults",
};

bool ehmi_master_command(const char *t)
{
    static const struct {
        const char *text;
        ecat_master_cmd_t cmd;
    } map[] = {
        {"topo", ECAT_MASTER_CMD_SHOW},       {"scan", ECAT_MASTER_CMD_SCAN},
        {"accept", ECAT_MASTER_CMD_ACCEPT},   {"recheck", ECAT_MASTER_CMD_RECHECK},
        {"forget yes", ECAT_MASTER_CMD_FORGET}, {"stop", ECAT_MASTER_CMD_STOP},
        {"selftest", ECAT_MASTER_CMD_SELFTEST},
    };
    if (strcmp(t, "status") == 0) {
        ecat_master_status_t st;
        ecat_master_status(&st);
        /* plain %u/%d: this toolchain's PRIu32 is "lu" while uint32_t is unsigned int */
        ESP_LOGI(TAG, "master %s: %s, %u slave(s), link %s, cycles %u, WKC %d/%d err %u, overruns %u",
                 s_started ? "started" : "not started", STATE[st.state], (unsigned)st.slaves,
                 st.link_up ? "up" : "down", (unsigned)st.cycles, (int)st.last_wkc, (int)st.expected_wkc,
                 (unsigned)st.wkc_errors, (unsigned)st.overruns);
        return true;
    }
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (strcmp(t, map[i].text) == 0) {
            if (!s_started) {
                ESP_LOGW(TAG, "the master is not started ('master')");
                return true;
            }
            bool ok = ecat_master_request(map[i].cmd, ECAT_MASTER_FROM_CONSOLE);
            if (map[i].cmd == ECAT_MASTER_CMD_SELFTEST) {
                ESP_LOGI(TAG, "selftest %s", ok ? "passed" : "FAILED");
            }
            return true;
        }
    }
    return false;
}

/* Stage 3: to Linux, which stores it. */
void ehmi_topology_changed(const ecat_topology_t *topo, const ecat_topo_meta_t *meta)
{
    (void)meta;
    ESP_LOGI(TAG, "topology %s (kept in E907 RAM until Linux stores it)", topo ? "saved" : "erased");
}
