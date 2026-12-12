/*
 * EthercatHMI on the Luckfox Lume: EtherCAT core on the T153's E907 (AMP).
 *
 * Stage 1, feasibility test: raw EtherCAT frames on GMAC1 (Linux eth1) every
 * 1 ms, with round-trip time and cycle jitter, reported over the RPMsg
 * endpoint "ehmi" (Linux: echo ehmi > the "open" file of
 * /sys/class/rpmsg/rpmsg_ctrl-e907_rproc@1a00000, then read and write
 * /dev/rpmsgN).
 *
 * Linux keeps GMAC1's clocks (runtime PM forced on), pins and PHY (MDIO is on
 * GMAC0's bus, reached from Linux with phytool eth0/2/<reg>). This core only
 * touches the MAC/MTL/DMA registers of GMAC1, through the SDK's hal_v2 dwmac
 * driver (rtos/lichee/hal_v2/hal/source/ethernet/dwmac).
 *
 * Lume values (device/config/chips/t153/configs/luckfox_lume/linux-5.10-origin/
 * board.dts, &gmac1): RGMII, tx-delay 10, rx-delay 8, PHY Maxio 7b74.4412 at
 * address 2 on mdio0. Base 0x04510000 (hal_v2 dwmac_sun8iw22.h).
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
#include <hal_gpio.h>
#include <openamp/sunxi_helper/openamp.h>
#include <openamp/sunxi_helper/rpmsg_master.h>

#define EHMI_EPT_NAME     "ehmi"
#define EHMI_TASK_PRIO    (configMAX_PRIORITIES - 2)   /* below the timer task only */
#define EHMI_TASK_STACK   (4 * 1024)

#define GMAC1_BASE        0x04510000u
/* PHY 2 reset, active low (board.dts mdio0 ethernet-phy@2 reset-gpios = PC8).
 * Linux's phy_detach() asserts it on ifdown; stage 1 releases it from here. */
#define GMAC1_PHY_RST     SUNXI_GPC(8)
#define GMAC1_TX_DELAY    10
#define GMAC1_RX_DELAY    8

#define DESC_SIZE         64      /* one cache line per descriptor, as the SDK example */
#define RX_DESC_CNT       8
#define TX_DESC_CNT       8
#define BUF_LEN           1536    /* multiple of the AXI width */
#define RX_BUF_CNT        16      /* > RX_DESC_CNT: a received buffer stays valid for 8 more frames */
#define TX_BUF_CNT        8

#define ETH_P_ECAT        0x88A4
#define ECAT_CMD_BRD      0x07
#define FRAME_LEN         60

static __nocache uint8_t s_rxdesc[RX_DESC_CNT * DESC_SIZE] __attribute__((aligned(512)));
static __nocache uint8_t s_txdesc[TX_DESC_CNT * DESC_SIZE] __attribute__((aligned(512)));
static __nocache uint8_t s_rxpool[RX_BUF_CNT][BUF_LEN] __attribute__((aligned(64)));
static __nocache uint8_t s_txpool[TX_BUF_CNT][BUF_LEN] __attribute__((aligned(64)));

static struct dwmac_instance s_mac;
static unsigned s_rxpool_idx, s_txpool_idx;
static bool s_mac_up;
static uint8_t s_hwaddr[6] = { 0x02, 0x00, 0x00, 0x00, 0xe9, 0x07 };

static struct rpmsg_endpoint *volatile s_ept;
static QueueHandle_t s_cmdq;

typedef struct {
    char text[64];
} ehmi_cmd_t;

/* ---- output: UART console and the RPMsg endpoint ---- */

static void out(const char *fmt, ...)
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

/* ---- time ---- */

static uint32_t s_cnt_freq;

static inline uint64_t now_cnt(void)
{
    return hal_get_count_value();
}

static uint32_t cnt_to_ns(uint64_t c)
{
    return (uint32_t)(c * 1000000000ull / s_cnt_freq);
}

static u64 tick_us(void)
{
    return hal_get_timestamp();
}

/* ---- GMAC1 ---- */

static void *rx_alloc(struct dwmac_instance *dwmac, int len)
{
    uint8_t *buf;

    (void)dwmac;
    if (len > BUF_LEN)
        return NULL;
    buf = s_rxpool[s_rxpool_idx];
    s_rxpool_idx = (s_rxpool_idx + 1) % RX_BUF_CNT;
    return buf;
}

static int gmac1_up(void)
{
    struct dwmac_top_cfg top;
    struct dwmac_mac_cfg maccfg;
    struct dwmac_filter_cfg filt;
    int ret;

    if (s_mac_up)
        return 0;

    memset(&s_mac, 0, sizeof(s_mac));
    memset(&top, 0, sizeof(top));
    s_mac.base_addr = GMAC1_BASE;
    s_mac.macaddr = s_hwaddr;
    s_mac.desc_size = DESC_SIZE;
    s_mac.align_size = DESC_SIZE;
    s_mac.rx_desc_list.desc = (struct dwmac_desc *)s_rxdesc;
    s_mac.rx_desc_list.desc_cnt = RX_DESC_CNT;
    s_mac.rx_desc_list.buf_len = BUF_LEN;
    s_mac.tx_desc_list.desc = (struct dwmac_desc *)s_txdesc;
    s_mac.tx_desc_list.desc_cnt = TX_DESC_CNT;
    s_mac.tx_desc_list.buf_len = BUF_LEN;
    s_mac.rx_alloc = rx_alloc;
    s_mac.get_tick = tick_us;
    s_rxpool_idx = s_txpool_idx = 0;

    top.interface = HAL_DWMAC_RGMII_MODE;
    /* Linux runs eth1 at 1 Gbit/s with the external TX clock. At 100 Mbit/s
     * that gives no frame back through the PHY loopback; the internal source
     * works (2026-12-12, test_loopback.sh: 2000/2000 frames). */
    top.tx_clk_src = HAL_DWMAC_TX_CLK_RGMII_INT;
    top.tx_delay = GMAC1_TX_DELAY;
    top.rx_delay = GMAC1_RX_DELAY;

    ret = hal_dwmac_init(&s_mac, &top);
    if (ret) {
        out("gmac1: init failed %d (clocks off or no PHY rx clock?)\n", ret);
        return ret;
    }
    ret = hal_dwmac_start(&s_mac);
    if (ret) {
        out("gmac1: start failed %d\n", ret);
        return ret;
    }

    /* EtherCAT runs at 100 Mbit/s full duplex; the PHY is set from Linux. */
    hal_dwmac_get_cfg(&s_mac, HAL_DWMAC_MAC_CFG, &maccfg);
    maccfg.speed = DWMAC_SPEED_100M;
    maccfg.duplex = true;
    hal_dwmac_set_cfg(&s_mac, HAL_DWMAC_MAC_CFG, &maccfg);

    hal_dwmac_get_cfg(&s_mac, HAL_DWMAC_FILTER_CFG, &filt);
    filt.promisc = true;
    hal_dwmac_set_cfg(&s_mac, HAL_DWMAC_FILTER_CFG, &filt);

    s_mac_up = true;
    out("gmac1: up, synopsys 0x%02x user 0x%02x, fifo tx %u rx %u\n",
        s_mac.snps_ver, s_mac.user_ver, (unsigned)s_mac.tx_fifo_sz, (unsigned)s_mac.rx_fifo_sz);
    return 0;
}

static void gmac1_down(void)
{
    if (!s_mac_up)
        return;
    hal_dwmac_stop(&s_mac);
    hal_dwmac_deinit(&s_mac);
    s_mac_up = false;
    out("gmac1: stopped\n");
}

static int gmac1_send(const uint8_t *frame, int len)
{
    struct dwmac_buffer_list txbuf;
    struct dwmac_tx_pakcet_cfg cfg;
    uint8_t *buf = s_txpool[s_txpool_idx];

    s_txpool_idx = (s_txpool_idx + 1) % TX_BUF_CNT;
    memcpy(buf, frame, len);
    txbuf.buf = buf;
    txbuf.len = len;
    txbuf.next = NULL;
    cfg.len = len;
    cfg.txbuf = &txbuf;
    cfg.data = NULL;
    return hal_dwmac_send(&s_mac, &cfg, 1000);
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

    if (gmac1_up())
        return;

    memset(&st, 0, sizeof(st));
    st.rtt_min = 0xffffffffu;
    st.per_min = 0xffffffffu;
    out("run: %u cycles of 1 ms\n", (unsigned)n);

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

        while (hal_dwmac_recv(&s_mac, &rx, 1) > 0)   /* drop anything left over */
            st.other++;

        build_brd(frame, (uint8_t)i);
        t0 = now_cnt();
        if (gmac1_send(frame, FRAME_LEN) < 0) {
            st.bad_send++;
            st.cycles++;
            continue;
        }
        deadline = t0 + s_cnt_freq / 2000;            /* 500 us */
        while (!got && now_cnt() < deadline) {
            len = hal_dwmac_recv(&s_mac, &rx, 50);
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
            out("run: stopped by command\n");
            break;
        }
    }

    out("result: cycles %u ok %u lost %u other %u send_err %u\n",
        (unsigned)st.cycles, (unsigned)st.ok, (unsigned)st.lost,
        (unsigned)st.other, (unsigned)st.bad_send);
    if (st.lost)
        out("result: lost cycles from %u to %u\n", (unsigned)st.lost_first, (unsigned)st.lost_last);
    if (st.ok)
        out("result: rtt ns min %u avg %u max %u, >100us %u, wkc %u (changed %u times)\n",
            (unsigned)st.rtt_min, (unsigned)(st.rtt_sum / st.ok), (unsigned)st.rtt_max,
            (unsigned)st.over_100us, (unsigned)st.wkc_first, (unsigned)st.wkc_changes);
    out("result: period ns min %u max %u\n", (unsigned)st.per_min, (unsigned)st.per_max);
}

/* Register offsets of the DWMAC 5.x core (Linux stmmac dwmac4.h, mmc_core.c with
 * MMC_GMAC4_OFFSET 0x700, dwmac4_dma.h); the top block is Allwinner's syscfg. */
static uint32_t rd(uint32_t off)
{
    return *(volatile uint32_t *)(GMAC1_BASE + off);
}

static void show_regs(void)
{
    out("mac cfg %08x filt %08x debug %08x phyif %08x rxq0 %08x top %08x\n",
        (unsigned)rd(0x000), (unsigned)rd(0x008), (unsigned)rd(0x114), (unsigned)rd(0x0f8),
        (unsigned)rd(0x0a0), s_mac.top_regs ? (unsigned)readl(&s_mac.top_regs->configuration) : 0u);
    out("mmc tx frames %u bcast %u underflow %u | rx frames %u bcast %u crc %u runt %u undersize %u\n",
        (unsigned)rd(0x718), (unsigned)rd(0x71c), (unsigned)rd(0x748),
        (unsigned)rd(0x780), (unsigned)rd(0x78c), (unsigned)rd(0x794), (unsigned)rd(0x79c),
        (unsigned)rd(0x7a4));
    out("mtl rxq0 op %08x dbg %08x txq0 dbg %08x | dma ch0 status %08x rxctl %08x txctl %08x cur rxdesc %08x\n",
        (unsigned)rd(0xd30), (unsigned)rd(0xd38), (unsigned)rd(0xd08),
        (unsigned)rd(0x1160), (unsigned)rd(0x1108), (unsigned)rd(0x1104), (unsigned)rd(0x114c));
}

#define SPEED_KEEP 0xffffffffu

static void set_mac(const char *what, uint32_t speed, int loopback)
{
    struct dwmac_mac_cfg maccfg;

    if (gmac1_up())
        return;
    hal_dwmac_get_cfg(&s_mac, HAL_DWMAC_MAC_CFG, &maccfg);
    if (speed != SPEED_KEEP)
        maccfg.speed = speed;          /* DWMAC_SPEED_1000M is 0 */
    if (loopback >= 0)
        maccfg.loopback = loopback;
    hal_dwmac_set_cfg(&s_mac, HAL_DWMAC_MAC_CFG, &maccfg);
    out("mac: %s, cfg %08x\n", what, (unsigned)rd(0x000));
}

static void show_info(void)
{
    out("ehmi-e907: built " __DATE__ " " __TIME__ ", counter %u Hz, tick %u Hz\n",
        (unsigned)s_cnt_freq, (unsigned)configTICK_RATE_HZ);
    out("gmac1: %s, state %d\n", s_mac_up ? "up" : "down", (int)s_mac.state);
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
    out("ehmi-e907 ready (rpmsg%u)\n", (unsigned)client->id);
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
        if (strncmp(c.text, "run", 3) == 0) {
            uint32_t n = (uint32_t)strtoul(c.text + 3, NULL, 0);
            run_test(n ? n : 10000);
        } else if (strcmp(c.text, "init") == 0) {
            gmac1_up();
        } else if (strcmp(c.text, "down") == 0) {
            gmac1_down();
        } else if (strcmp(c.text, "info") == 0) {
            show_info();
        } else if (strcmp(c.text, "regs") == 0) {
            show_regs();
        } else if (strcmp(c.text, "mlb on") == 0 || strcmp(c.text, "mlb off") == 0) {
            set_mac(c.text, SPEED_KEEP, c.text[5] == 'n');
        } else if (strncmp(c.text, "txclk ", 6) == 0 && s_mac_up) {
            struct dwmac_top_cfg top;

            hal_dwmac_get_cfg(&s_mac, HAL_DWMAC_TOP_CFG, &top);
            top.tx_clk_src = (enum dwmac_tx_clock_src)strtoul(c.text + 6, NULL, 0);
            hal_dwmac_set_cfg(&s_mac, HAL_DWMAC_TOP_CFG, &top);
            out("top: tx clock source %d, cfg %08x\n", (int)top.tx_clk_src,
                (unsigned)readl(&s_mac.top_regs->configuration));
        } else if (strcmp(c.text, "speed 100") == 0) {
            set_mac(c.text, DWMAC_SPEED_100M, -1);
        } else if (strcmp(c.text, "speed 1000") == 0) {
            set_mac(c.text, DWMAC_SPEED_1000M, -1);
        } else if (strcmp(c.text, "phy on") == 0 || strcmp(c.text, "phy off") == 0) {
            hal_gpio_set_data(GMAC1_PHY_RST, c.text[5] == 'n' ? 1 : 0);
            out("phy2 reset %s (PC8 = %d)\n", c.text[5] == 'n' ? "released" : "asserted",
                hal_gpio_get_data(GMAC1_PHY_RST));
        } else {
            out("commands: info | regs | phy on|off | init | speed 100|1000 | mlb on|off"
                " | run [cycles] | stop | down\n");
        }
    }
}

void ehmi_e907_start(void)
{
    s_cmdq = xQueueCreate(4, sizeof(ehmi_cmd_t));
    xTaskCreate(ehmi_task, "ehmi", EHMI_TASK_STACK / sizeof(StackType_t), NULL, EHMI_TASK_PRIO, NULL);
}
