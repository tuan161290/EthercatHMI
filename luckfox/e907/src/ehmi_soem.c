/*
 * SOEM on the E907: the commands of the "ehmi" endpoint that use SOEM (ehmi_e907.c dispatches them).
 * Apart from ehmi_e907.c because SOEM's OSAL and the SDK's (via OpenAMP) cannot share a file
 * (soem/osal_defs.h).
 */
#include <stdbool.h>
#include <stdint.h>
#include <hal_time.h>

#include "soem/soem.h"
#include "ehmi_soem.h"

static ecx_contextt s_ctx; /* about 55 KB with 20 slaves: in the E907's DRAM */
static bool s_soem_open;
static uint32_t s_freq;

static uint64_t now_cnt(void)
{
    return hal_get_count_value();
}

static uint64_t cnt_to_us(uint64_t c)
{
    if (s_freq == 0)
        s_freq = hal_get_count_freq();
    return c / s_freq * 1000000u + c % s_freq * 1000000u / s_freq;
}

void ehmi_soem_info(void)
{
    ehmi_out("soem: %s, %d slave(s)\n", s_soem_open ? "open" : "closed", s_soem_open ? s_ctx.slavecount : 0);
}

static bool soem_open(void)
{
    if (s_soem_open)
        return true;
    if (ecx_init(&s_ctx, "gmac1") <= 0) {
        ehmi_out("soem: ecx_init failed (GMAC1 not up)\n");
        return false;
    }
    s_soem_open = true;
    return true;
}

void ehmi_soem_close(void)
{
    if (s_soem_open) {
        ecx_close(&s_ctx);
        s_soem_open = false;
    }
}

static const char *al_state(uint16 st)
{
    switch (st & 0x0f) {
    case EC_STATE_INIT: return "INIT";
    case EC_STATE_PRE_OP: return "PRE-OP";
    case EC_STATE_BOOT: return "BOOT";
    case EC_STATE_SAFE_OP: return "SAFE-OP";
    case EC_STATE_OPERATIONAL: return "OP";
    default: return "?";
    }
}

void ehmi_soem_scan(void)
{
    uint64_t t0;
    int n, i;

    if (!soem_open())
        return;
    t0 = now_cnt();
    n = ecx_config_init(&s_ctx);
    ehmi_out("scan: %d slave(s) in %u ms\n", n, (unsigned)(cnt_to_us(now_cnt() - t0) / 1000u));
    if (n <= 0)
        return;
    ecx_readstate(&s_ctx);
    for (i = 1; i <= s_ctx.slavecount; i++) {
        ec_slavet *sl = &s_ctx.slavelist[i];
        ehmi_out("  %2d %-24s man %08x id %08x rev %08x %s%s\n", i, sl->name, (unsigned)sl->eep_man,
            (unsigned)sl->eep_id, (unsigned)sl->eep_rev, al_state(sl->state),
            (sl->state & EC_STATE_ERROR) ? " +ERR" : "");
    }
}

/* One broadcast read of the ESC type register: -1 no frame came back, 0 a frame came back
 * that no slave touched (PHY loopback, or a bus with no slave), n = slaves on the bus. */
void ehmi_soem_brd(void)
{
    uint16 w = 0;
    uint64_t t0;
    int wkc;

    if (!soem_open())
        return;
    t0 = now_cnt();
    wkc = ecx_BRD(&s_ctx.port, 0x0000, ECT_REG_TYPE, sizeof(w), &w, EC_TIMEOUTRET);
    ehmi_out("brd: wkc %d (%s) in %u us\n", wkc, wkc < 0 ? "no frame back" : wkc == 0 ? "frame back, no slave" : "slaves",
        (unsigned)cnt_to_us(now_cnt() - t0));
}
