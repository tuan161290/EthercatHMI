/*
 * EthercatHMI on the Luckfox Lume: EtherCAT core on the T153's E907 (AMP).
 *
 * Commands and replies over the RPMsg endpoint "ehmi" (Linux: echo ehmi > the
 * "open" file of /sys/class/rpmsg/rpmsg_ctrl-e907_rproc@1a00000, then read and
 * write /dev/rpmsgN).
 *
 * Stage 3: "master" starts the EtherCAT master of components/ecat (ecat_master.c,
 * luckfox/e907/master): PHY, GMAC1, link, scan -> compare -> OP with the 1 ms cycle.
 * Then "topo", "scan", "accept", "recheck", "forget yes", "stop", "selftest" and
 * "status" go to it, and its log lines come out on the endpoint.
 * Stage 2, before "master": SOEM alone on GMAC1 (Linux eth1; luckfox/e907/soem):
 * "scan" (ecx_init + ecx_config_init, the slave list), "brd" (one broadcast read:
 * frame back or not, and the working counter), "stats".
 * Stage 1, still here: "run N" sends raw frames every 1 ms and measures the
 * round trip and the cycle (docs/LUCKFOX_LUME.md 5).
 *
 * Linux keeps GMAC1's clocks (runtime PM forced on), pins and PHY (MDIO is on
 * GMAC0's bus, reached from Linux with phytool eth0/2/<reg>); eth1 must be
 * down in Linux while this core uses the MAC.
 */
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>

#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"

#include <sunxi_hal_common.h>
#include <hal_time.h>
#include <hal_ethernet.h>
#include <openamp/sunxi_helper/openamp.h>
#include <openamp/sunxi_helper/rpmsg_master.h>

#include "soem_e907.h"
#include "ehmi_soem.h"
#include "ehmi_master.h"

#define EHMI_EPT_NAME     "ehmi"
#define EHMI_TASK_PRIO    (configMAX_PRIORITIES - 4)   /* below the EtherCAT cycle task (ehmi_master.c) */
#define EHMI_TASK_STACK   (16 * 1024)  /* SOEM's configuration walks the SII on this stack */

#define GMAC1_BASE        0x04510000u   /* for "regs" */

#define ETH_P_ECAT        0x88A4
#define ECAT_CMD_BRD      0x07
#define FRAME_LEN         60

static uint8_t s_hwaddr[6] = { 0x02, 0x00, 0x00, 0x00, 0xe9, 0x07 };

static struct rpmsg_endpoint *volatile s_ept;
static QueueHandle_t s_cmdq;

typedef struct {
    char text[64];
} ehmi_cmd_t;

/* ---- output: UART console and the RPMsg endpoint ---- */

void ehmi_out(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0)
        return;
    if (n >= (int)sizeof(buf))
        n = sizeof(buf) - 1;
    printf("%s", buf);
    if (s_ept)
        openamp_rpmsg_send(s_ept, buf, (uint32_t)n);
}

void ehmi_send(const char *buf, int len)
{
    if (s_ept && len > 0)
        openamp_rpmsg_send(s_ept, (void *)buf, (uint32_t)len);
}

/* ---- time ---- */

static uint32_t s_cnt_freq;

static inline uint64_t now_cnt(void)
{
    return hal_get_count_value();
}

static uint32_t cnt_to_ns(uint64_t c)   /* intervals under 4 s */
{
    return (uint32_t)(c * 1000000000ull / s_cnt_freq);
}

/* ---- test: one BRD of AL status (0x0130) per cycle ---- */

struct stats {
    uint32_t cycles, ok, lost, other, bad_send;
    uint32_t rtt_min, rtt_max, over_100us;
    uint64_t rtt_sum;
    uint32_t per_min, per_max;
    uint16_t wkc_first, wkc_changes, wkc_last;
    uint32_t lost_first, lost_last;
};

static void build_brd(uint8_t *f, uint8_t idx)
{
    memset(f, 0, FRAME_LEN);
    memset(f, 0xff, 6);                     /* broadcast */
    memcpy(f + 6, s_hwaddr, 6);
    f[12] = ETH_P_ECAT >> 8;
    f[13] = ETH_P_ECAT & 0xff;
    f[14] = 14;                             /* EtherCAT header: length 14, type 1 */
    f[15] = 0x10;
    f[16] = ECAT_CMD_BRD;
    f[17] = idx;
    f[18] = 0; f[19] = 0;                   /* ADP */
    f[20] = 0x30; f[21] = 0x01;             /* ADO 0x0130 AL status */
    f[22] = 2; f[23] = 0;                   /* len 2, not circulating, no more */
    /* 24..25 IRQ, 26..27 data, 28..29 WKC */
}

static bool poll_cmd_stop(void)
{
    ehmi_cmd_t c;

    if (xQueueReceive(s_cmdq, &c, 0) == pdTRUE && strncmp(c.text, "stop", 4) == 0)
        return true;
    return false;
}

static void run_test(uint32_t n)
{
    static uint8_t frame[FRAME_LEN];
    struct stats st;
    TickType_t last;
    uint64_t prev = 0;
    uint32_t i;

    if (soem_e907_gmac_up())
        return;

    memset(&st, 0, sizeof(st));
    st.rtt_min = 0xffffffffu;
    st.per_min = 0xffffffffu;
    ehmi_out("run: %u cycles of 1 ms\n", (unsigned)n);

    last = xTaskGetTickCount();
    for (i = 0; i < n; i++) {
        uint8_t *rx;
        uint64_t t0, t1, w, deadline;
        int len, got = 0;

        vTaskDelayUntil(&last, 1);
        w = now_cnt();
        if (prev) {
            uint32_t p = cnt_to_ns(w - prev);
            if (p < st.per_min) st.per_min = p;
            if (p > st.per_max) st.per_max = p;
        }
        prev = w;

        while (soem_e907_raw_recv(&rx, 1) > 0)   /* drop anything left over */
            st.other++;

        build_brd(frame, (uint8_t)i);
        t0 = now_cnt();
        if (soem_e907_raw_send(frame, FRAME_LEN) < 0) {
            st.bad_send++;
            st.cycles++;
            continue;
        }
        deadline = t0 + s_cnt_freq / 2000;            /* 500 us */
        while (!got && now_cnt() < deadline) {
            len = soem_e907_raw_recv(&rx, 50);
            if (len <= 0)
                continue;
            if (len >= 30 && rx[12] == (ETH_P_ECAT >> 8) && rx[13] == (ETH_P_ECAT & 0xff)
                && rx[16] == ECAT_CMD_BRD && rx[17] == (uint8_t)i) {
                uint16_t wkc = rx[28] | (rx[29] << 8);
                uint32_t rtt;

                t1 = now_cnt();
                rtt = cnt_to_ns(t1 - t0);
                got = 1;
                st.ok++;
                st.rtt_sum += rtt;
                if (rtt < st.rtt_min) st.rtt_min = rtt;
                if (rtt > st.rtt_max) st.rtt_max = rtt;
                if (rtt > 100000) st.over_100us++;
                if (st.ok == 1)
                    st.wkc_first = st.wkc_last = wkc;
                else if (wkc != st.wkc_last) {
                    st.wkc_changes++;
                    st.wkc_last = wkc;
                }
            } else {
                st.other++;
            }
        }
        if (!got) {
            if (!st.lost)
                st.lost_first = i;
            st.lost_last = i;
            st.lost++;
        }
        st.cycles++;

        if ((i & 1023) == 1023 && poll_cmd_stop()) {
            ehmi_out("run: stopped by command\n");
            break;
        }
    }

    ehmi_out("result: cycles %u ok %u lost %u other %u send_err %u\n",
        (unsigned)st.cycles, (unsigned)st.ok, (unsigned)st.lost,
        (unsigned)st.other, (unsigned)st.bad_send);
    if (st.lost)
        ehmi_out("result: lost cycles from %u to %u\n", (unsigned)st.lost_first, (unsigned)st.lost_last);
    if (st.ok)
        ehmi_out("result: rtt ns min %u avg %u max %u, >100us %u, wkc %u (changed %u times)\n",
            (unsigned)st.rtt_min, (unsigned)(st.rtt_sum / st.ok), (unsigned)st.rtt_max,
            (unsigned)st.over_100us, (unsigned)st.wkc_first, (unsigned)st.wkc_changes);
    ehmi_out("result: period ns min %u max %u\n", (unsigned)st.per_min, (unsigned)st.per_max);
}

/* Register offsets of the DWMAC 5.x core (Linux stmmac dwmac4.h, mmc_core.c with
 * MMC_GMAC4_OFFSET 0x700, dwmac4_dma.h); the top block is Allwinner's syscfg. */
static uint32_t rd(uint32_t off)
{
    return *(volatile uint32_t *)(GMAC1_BASE + off);
}

static void show_regs(void)
{
    ehmi_out("mac cfg %08x filt %08x debug %08x phyif %08x rxq0 %08x top %08x\n",
        (unsigned)rd(0x000), (unsigned)rd(0x008), (unsigned)rd(0x114), (unsigned)rd(0x0f8),
        (unsigned)rd(0x0a0), soem_e907_mac()->top_regs ? (unsigned)readl(&soem_e907_mac()->top_regs->configuration) : 0u);
    ehmi_out("mmc tx frames %u bcast %u underflow %u | rx frames %u bcast %u crc %u runt %u undersize %u\n",
        (unsigned)rd(0x718), (unsigned)rd(0x71c), (unsigned)rd(0x748),
        (unsigned)rd(0x780), (unsigned)rd(0x78c), (unsigned)rd(0x794), (unsigned)rd(0x79c),
        (unsigned)rd(0x7a4));
    ehmi_out("mtl rxq0 op %08x dbg %08x txq0 dbg %08x | dma ch0 status %08x rxctl %08x txctl %08x cur rxdesc %08x\n",
        (unsigned)rd(0xd30), (unsigned)rd(0xd38), (unsigned)rd(0xd08),
        (unsigned)rd(0x1160), (unsigned)rd(0x1108), (unsigned)rd(0x1104), (unsigned)rd(0x114c));
}

#define SPEED_KEEP 0xffffffffu

static void set_mac(const char *what, uint32_t speed, int loopback)
{
    struct dwmac_mac_cfg maccfg;

    if (soem_e907_gmac_up())
        return;
    hal_dwmac_get_cfg(soem_e907_mac(), HAL_DWMAC_MAC_CFG, &maccfg);
    if (speed != SPEED_KEEP)
        maccfg.speed = speed;          /* DWMAC_SPEED_1000M is 0 */
    if (loopback >= 0)
        maccfg.loopback = loopback;
    hal_dwmac_set_cfg(soem_e907_mac(), HAL_DWMAC_MAC_CFG, &maccfg);
    ehmi_out("mac: %s, cfg %08x\n", what, (unsigned)rd(0x000));
}

static void show_info(void)
{
    ehmi_out("ehmi-e907: built " __DATE__ " " __TIME__ ", counter %u Hz, tick %u Hz\n",
        (unsigned)s_cnt_freq, (unsigned)configTICK_RATE_HZ);
    ehmi_out("gmac1: %s, state %d\n", soem_e907_gmac_is_up() ? "up" : "down", (int)soem_e907_mac()->state);
    ehmi_soem_info();
}

static void show_stats(void)
{
    soem_e907_stats_t st;

    soem_e907_get_stats(&st);
    ehmi_out("gmac1: tx %u (errors %u), rx EtherCAT %u, other %u\n", (unsigned)st.tx_frames,
        (unsigned)st.tx_errors, (unsigned)st.rx_frames, (unsigned)st.rx_other);
}

/* ---- RPMsg endpoint "ehmi" ---- */

static int ept_rx(struct rpmsg_endpoint *ept, void *data, size_t len, uint32_t src, void *priv)
{
    ehmi_cmd_t c;

    (void)ept; (void)src; (void)priv;
    if (len >= sizeof(c.text))
        len = sizeof(c.text) - 1;
    memcpy(c.text, data, len);
    c.text[len] = '\0';
    while (len && (c.text[len - 1] == '\n' || c.text[len - 1] == '\r'))
        c.text[--len] = '\0';
    xQueueSend(s_cmdq, &c, 0);
    return 0;
}

static int ept_bind(struct rpmsg_ept_client *client)
{
    s_ept = client->ept;
    ehmi_out("ehmi-e907 ready (rpmsg%u)\n", (unsigned)client->id);
    return 0;
}

static int ept_unbind(struct rpmsg_ept_client *client)
{
    (void)client;
    s_ept = NULL;
    return 0;
}

static void ehmi_task(void *arg)
{
    ehmi_cmd_t c;
    int tries;

    (void)arg;
    s_cnt_freq = hal_get_count_freq();
    vTaskDelay(pdMS_TO_TICKS(300));
    for (tries = 0; tries < 50; tries++) {
        if (rpmsg_client_bind(EHMI_EPT_NAME, ept_rx, ept_bind, ept_unbind, 2, NULL) == 0)
            break;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    printf("ehmi-e907: endpoint '%s' %s\n", EHMI_EPT_NAME, tries < 50 ? "bound" : "NOT bound");

    for (;;) {
        if (xQueueReceive(s_cmdq, &c, portMAX_DELAY) != pdTRUE)
            continue;
        if (ehmi_master_started() && ehmi_master_command(c.text)) {
            continue;
        }
        if (strcmp(c.text, "master") == 0) {
            ehmi_master_start();
        } else if (strncmp(c.text, "run", 3) == 0) {
            uint32_t n = (uint32_t)strtoul(c.text + 3, NULL, 0);
            run_test(n ? n : 10000);
        } else if (strcmp(c.text, "init") == 0) {
            if (soem_e907_gmac_up() == 0)
                ehmi_out("gmac1: up\n");
        } else if (strcmp(c.text, "down") == 0) {
            ehmi_soem_close();
            soem_e907_gmac_down();
            ehmi_out("gmac1: stopped\n");
        } else if (strcmp(c.text, "scan") == 0) {
            ehmi_soem_scan();
        } else if (strcmp(c.text, "brd") == 0) {
            ehmi_soem_brd();
        } else if (strcmp(c.text, "stats") == 0) {
            show_stats();
        } else if (strcmp(c.text, "info") == 0) {
            show_info();
        } else if (strcmp(c.text, "regs") == 0) {
            show_regs();
        } else if (strcmp(c.text, "mlb on") == 0 || strcmp(c.text, "mlb off") == 0) {
            set_mac(c.text, SPEED_KEEP, c.text[5] == 'n');
        } else if (strncmp(c.text, "txclk ", 6) == 0 && soem_e907_gmac_is_up()) {
            struct dwmac_top_cfg top;

            hal_dwmac_get_cfg(soem_e907_mac(), HAL_DWMAC_TOP_CFG, &top);
            top.tx_clk_src = (enum dwmac_tx_clock_src)strtoul(c.text + 6, NULL, 0);
            hal_dwmac_set_cfg(soem_e907_mac(), HAL_DWMAC_TOP_CFG, &top);
            ehmi_out("top: tx clock source %d, cfg %08x\n", (int)top.tx_clk_src,
                (unsigned)readl(&soem_e907_mac()->top_regs->configuration));
        } else if (strcmp(c.text, "speed 100") == 0) {
            set_mac(c.text, DWMAC_SPEED_100M, -1);
        } else if (strcmp(c.text, "speed 1000") == 0) {
            set_mac(c.text, DWMAC_SPEED_1000M, -1);
        } else if (strcmp(c.text, "phy on") == 0 || strcmp(c.text, "phy off") == 0) {
            soem_e907_phy_reset(c.text[5] != 'n');
            ehmi_out("phy2 reset %s (PC8 = %d)\n", c.text[5] == 'n' ? "released" : "asserted",
                soem_e907_phy_reset_level());
        } else {
            ehmi_out("commands: master (then topo | scan | accept | recheck | forget yes | stop | selftest | status)"
                " | info | scan | brd | stats | regs | phy on|off | init | speed 100|1000 | mlb on|off"
                " | run [cycles] | stop | down\n");
        }
    }
}

void ehmi_e907_start(void)
{
    s_cmdq = xQueueCreate(4, sizeof(ehmi_cmd_t));
    e907_log_start();
    xTaskCreate(ehmi_task, "ehmi", EHMI_TASK_STACK / sizeof(StackType_t), NULL, EHMI_TASK_PRIO, NULL);
}
