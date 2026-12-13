/*
 * GMAC1 of the T153 for SOEM on the E907 (oshw_e907.c): the MAC behind Linux's eth1 on the Luckfox
 * Lume, driven through the SDK's hal_v2 dwmac driver with polling (no interrupt, no lwIP).
 *
 * Linux keeps the MAC's clocks (runtime PM forced on), its pins and the PHY (MDIO is on GMAC0's bus):
 * eth1 must be down in Linux while the E907 uses the MAC (docs/LUCKFOX_LUME.md 5).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

struct dwmac_instance;

typedef struct {
    uint32_t tx_frames, tx_errors;
    uint32_t rx_frames;   /* EtherCAT frames handed to SOEM */
    uint32_t rx_other;    /* frames of other EtherTypes, dropped */
} soem_e907_stats_t;

/** Start GMAC1 at 100 Mbit/s full duplex, promiscuous. SOEM's ecx_init() calls it too. 0 = OK. */
int soem_e907_gmac_up(void);
void soem_e907_gmac_down(void);
bool soem_e907_gmac_is_up(void);
struct dwmac_instance *soem_e907_mac(void);

/** Raw frames, for the stage-1 test that bypasses SOEM. recv: length (buffer valid for 8 more
 *  frames) or <= 0 after timeout_us (>= 1). */
int soem_e907_raw_send(const uint8_t *frame, int len);
int soem_e907_raw_recv(uint8_t **buf, uint32_t timeout_us);

void soem_e907_get_stats(soem_e907_stats_t *out);
/** PHY 2's reset line (PC8): hold = true asserts it. */
void soem_e907_phy_reset(bool hold);
int soem_e907_phy_reset_level(void);
/** Link to the first slave, from the RGMII in-band status (needs the MAC up). */
bool soem_e907_link_is_up(void);
/** osal_e907.c: first cycle deadline at or after t (us) that the cycle task can wake up for on a tick. */
int64_t e907_align_deadline(int64_t t);
