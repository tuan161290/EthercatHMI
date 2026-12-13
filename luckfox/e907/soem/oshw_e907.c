/*
 * SOEM hardware layer for the T153's E907: GMAC1 (Linux eth1 on the Luckfox Lume) through the SDK's
 * hal_v2 dwmac driver (rtos/lichee/hal_v2/hal/source/ethernet/dwmac), polling.
 *
 * Implements oshw.h of the shared SOEM port (firmware/components/soem/port), so its nicdrv.c runs
 * unchanged: oshw_mac_wait_rx() polls the RX descriptor and keeps the first EtherCAT frame in a
 * one-frame slot, oshw_mac_recv() hands that frame (or the next one) to nicdrv.
 *
 * Lume values (device/config/chips/t153/configs/luckfox_lume/linux-5.10-origin/board.dts, &gmac1):
 * RGMII, tx-delay 10, rx-delay 8, PHY Maxio 7b74.4412 at address 2 on mdio0. Base 0x04510000
 * (hal_v2 dwmac_sun8iw22.h). At 100 Mbit/s the RGMII TX clock must be the internal one
 * (2026-12-12, PHY loopback: no frame back with the external clock that Linux uses at 1 Gbit/s).
 *
 * This software is dual-licensed under GPLv3 and a commercial
 * license. See the file SOEM/LICENSE.md distributed with this software for
 * full license information.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "FreeRTOS.h"
#include "task.h"
#include <sunxi_hal_common.h>
#include <hal_time.h>
#include <hal_ethernet.h>
#include <hal_gpio.h>
#include "oshw.h"
#include "soem_e907.h"
#include "soem_esp.h"

#define GMAC1_BASE     0x04510000u
#define GMAC1_TX_DELAY 10
#define GMAC1_RX_DELAY 8
/* PHY 2 reset, active low (board.dts mdio0 ethernet-phy@2 reset-gpios = PC8). Linux's
 * phy_detach() asserts it on ifdown; the E907 releases it before it starts the MAC. */
#define GMAC1_PHY_RST  SUNXI_GPC(8)
/* GMAC_PHYIF_CONTROL_STATUS: the RGMII in-band status the PHY sends between frames. Read on the
 * Lume 2026-12-13: 0 before the link, 0x000b0000 with the link up to a slave (LNKSTS, 100 Mbit/s,
 * full duplex). It keeps its last value while the PHY is held in reset (no receive clock). */
#define GMAC_PHYIF     0x00f8
#define PHYIF_LNKSTS   (1u << 19)

#define DESC_SIZE      64   /* one cache line per descriptor, as the SDK example */
#define RX_DESC_CNT    8
#define TX_DESC_CNT    8
#define BUF_LEN        1536 /* multiple of the AXI width, > EC_MAXECATFRAME (1518) */
#define RX_BUF_CNT     16   /* > RX_DESC_CNT: a received buffer stays valid for 8 more frames */
#define TX_BUF_CNT     8

#define ETH_P_ECAT     0x88A4

/* The non-cache region is 100 KB (docs/LUCKFOX_LUME.md 5); these take 38 KB. */
static __nocache uint8_t s_rxdesc[RX_DESC_CNT * DESC_SIZE] __attribute__((aligned(512)));
static __nocache uint8_t s_txdesc[TX_DESC_CNT * DESC_SIZE] __attribute__((aligned(512)));
static __nocache uint8_t s_rxpool[RX_BUF_CNT][BUF_LEN] __attribute__((aligned(64)));
static __nocache uint8_t s_txpool[TX_BUF_CNT][BUF_LEN] __attribute__((aligned(64)));

static struct dwmac_instance s_mac;
static unsigned s_rxpool_idx, s_txpool_idx;
static bool s_mac_up;
static uint8_t s_hwaddr[6] = {0x02, 0x00, 0x00, 0x00, 0xe9, 0x07};
static soem_e907_stats_t s_stats;

static uint8_t s_pend[BUF_LEN]; /* one EtherCAT frame seen by oshw_mac_wait_rx(), not yet taken */
static int s_pend_len;

static u64 tick_us(void)
{
   return hal_get_timestamp();
}

static void *rx_alloc(struct dwmac_instance *dwmac, int len)
{
   uint8_t *buf;

   (void)dwmac;
   if (len > BUF_LEN)
   {
      return NULL;
   }
   buf = s_rxpool[s_rxpool_idx];
   s_rxpool_idx = (s_rxpool_idx + 1) % RX_BUF_CNT;
   return buf;
}

int soem_e907_gmac_up(void)
{
   struct dwmac_top_cfg top;
   struct dwmac_mac_cfg maccfg;
   struct dwmac_filter_cfg filt;
   int ret;

   if (s_mac_up)
   {
      return 0;
   }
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
   s_pend_len = 0;

   top.interface = HAL_DWMAC_RGMII_MODE;
   top.tx_clk_src = HAL_DWMAC_TX_CLK_RGMII_INT;
   top.tx_delay = GMAC1_TX_DELAY;
   top.rx_delay = GMAC1_RX_DELAY;

   ret = hal_dwmac_init(&s_mac, &top);
   if (ret)
   {
      printf("gmac1: init failed %d (clocks off or no PHY rx clock?)\n", ret);
      return ret;
   }
   ret = hal_dwmac_start(&s_mac);
   if (ret)
   {
      printf("gmac1: start failed %d\n", ret);
      return ret;
   }
   /* EtherCAT runs at 100 Mbit/s full duplex; the PHY negotiates that with the first slave. */
   hal_dwmac_get_cfg(&s_mac, HAL_DWMAC_MAC_CFG, &maccfg);
   maccfg.speed = DWMAC_SPEED_100M;
   maccfg.duplex = true;
   hal_dwmac_set_cfg(&s_mac, HAL_DWMAC_MAC_CFG, &maccfg);

   hal_dwmac_get_cfg(&s_mac, HAL_DWMAC_FILTER_CFG, &filt);
   filt.promisc = true;
   hal_dwmac_set_cfg(&s_mac, HAL_DWMAC_FILTER_CFG, &filt);

   s_mac_up = true;
   return 0;
}

void soem_e907_gmac_down(void)
{
   if (!s_mac_up)
   {
      return;
   }
   hal_dwmac_stop(&s_mac);
   hal_dwmac_deinit(&s_mac);
   s_mac_up = false;
}

bool soem_e907_gmac_is_up(void)
{
   return s_mac_up;
}

void soem_e907_phy_reset(bool hold)
{
   hal_gpio_set_data(GMAC1_PHY_RST, hold ? 0 : 1);
}

int soem_e907_phy_reset_level(void)
{
   return hal_gpio_get_data(GMAC1_PHY_RST);
}

bool soem_e907_link_is_up(void)
{
   return s_mac_up && (readl(GMAC1_BASE + GMAC_PHYIF) & PHYIF_LNKSTS) != 0;
}

struct dwmac_instance *soem_e907_mac(void)
{
   return &s_mac;
}

int soem_e907_raw_send(const uint8_t *frame, int len)
{
   struct dwmac_buffer_list txbuf;
   struct dwmac_tx_pakcet_cfg cfg;
   uint8_t *buf;

   if (!s_mac_up || len <= 0 || len > BUF_LEN)
   {
      s_stats.tx_errors++;
      return -1;
   }
   buf = s_txpool[s_txpool_idx];
   s_txpool_idx = (s_txpool_idx + 1) % TX_BUF_CNT;
   memcpy(buf, frame, len);
   txbuf.buf = buf;
   txbuf.len = len;
   txbuf.next = NULL;
   cfg.len = len;
   cfg.txbuf = &txbuf;
   cfg.data = NULL;
   if (hal_dwmac_send(&s_mac, &cfg, 1000) < 0)
   {
      s_stats.tx_errors++;
      return -1;
   }
   s_stats.tx_frames++;
   return len;
}

int soem_e907_raw_recv(uint8_t **buf, uint32_t timeout_us)
{
   if (!s_mac_up)
   {
      return -1;
   }
   /* hal_dwmac_recv() waits forever with a timeout of 0 */
   return hal_dwmac_recv(&s_mac, buf, timeout_us ? timeout_us : 1);
}

void soem_e907_get_stats(soem_e907_stats_t *out)
{
   *out = s_stats;
}

/* soem_esp.h, for the shared ecat_master.c. Frames are polled, so none is dropped by a queue. */
void soem_esp_get_stats(soem_esp_stats_t *out)
{
   out->rx_frames = s_stats.rx_frames;
   out->rx_dropped = 0;
   out->rx_non_ecat = s_stats.rx_other;
   out->tx_frames = s_stats.tx_frames;
   out->tx_errors = s_stats.tx_errors;
}

/* Poll for the next EtherCAT frame until timeout_us; keep it in the slot. 1 = a frame is there. */
static int poll_ecat(uint32_t timeout_us)
{
   const u64 deadline = tick_us() + timeout_us;
   uint8_t *rx;

   if (s_pend_len)
   {
      return 1;
   }
   for (;;)
   {
      const u64 now = tick_us();
      const uint32_t left = now < deadline ? (uint32_t)(deadline - now) : 1;
      const int len = soem_e907_raw_recv(&rx, left);
      if (len <= 0)
      {
         return 0;
      }
      if (len >= 14 && len <= BUF_LEN && rx[12] == (ETH_P_ECAT >> 8) && rx[13] == (ETH_P_ECAT & 0xff))
      {
         memcpy(s_pend, rx, len);
         s_pend_len = len;
         s_stats.rx_frames++;
         return 1;
      }
      s_stats.rx_other++;
      if (tick_us() >= deadline)
      {
         return 0;
      }
   }
}

/* ---- oshw.h of the shared SOEM port ---- */

int oshw_mac_init(const uint8_t *mac_address)
{
   (void)mac_address;
   return soem_e907_gmac_up() == 0 ? 0 : -1;
}

int oshw_mac_send(const void *payload, size_t tot_len)
{
   return soem_e907_raw_send(payload, (int)tot_len);
}

int oshw_mac_recv(void *buffer, size_t buffer_length)
{
   int n;

   if (!poll_ecat(1))
   {
      return 0;
   }
   n = s_pend_len < (int)buffer_length ? s_pend_len : (int)buffer_length;
   memcpy(buffer, s_pend, n);
   s_pend_len = 0;
   return n;
}

int oshw_mac_wait_rx(uint32_t timeout_us)
{
   return poll_ecat(timeout_us ? timeout_us : 1);
}

uint16 oshw_htons(uint16 host)
{
   return __builtin_bswap16(host);
}

uint16 oshw_ntohs(uint16 network)
{
   return __builtin_bswap16(network);
}

ec_adaptert *oshw_find_adapters(void)
{
   ec_adaptert *adapter = calloc(1, sizeof(*adapter));

   if (adapter)
   {
      strncpy(adapter->name, "gmac1", EC_MAXLEN_ADAPTERNAME - 1);
      strncpy(adapter->desc, "T153 GMAC1 (Linux eth1)", EC_MAXLEN_ADAPTERNAME - 1);
   }
   return adapter;
}

void oshw_free_adapters(ec_adaptert *adapter)
{
   while (adapter)
   {
      ec_adaptert *next = adapter->next;
      free(adapter);
      adapter = next;
   }
}
