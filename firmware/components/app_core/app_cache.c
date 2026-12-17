/*
 * ESP32-P4 cache arbiter livelock workaround (app_cache.h).
 *
 * esp-idf#19369 (IDFGH-18624), confirmed by Espressif as a hardware issue of every P4 revision
 * (2026-11-18/20): with the L1 D-cache arbitration field l1_dcache_undef_op at 1, 2 or 3, a CPU
 * spinning on a load and a branch to a cacheable address while the other CPU has a cache miss can
 * livelock the arbiter. The access never completes, the HP core's DBUS time-out fires and the CPU
 * panics with a Load or Store access fault at a valid address. IDF 6.1's cache_hal_init() sets all
 * three fields to 2 (CACHE_LL_PRELOAD_ARBITRARY, components/hal/cache_hal.c:108). Espressif: 0 fixes
 * it, at some cost to preload performance; the I-cache and L2 fields may stay at 2. Their own fix
 * (CONFIG_CACHE_ARBITER_LIVELOCK_FIX) was not merged into v6.1 when this was written.
 *
 * Seen here (2026-12-17, Waveshare board, P4 v3.2): the EtherCAT task on core 1 panicked with Load or
 * Store access faults at valid internal RAM (its TCB, the EMAC driver, the osal sleep semaphore)
 * while core 0 redrew the HMI (code and rodata from PSRAM through the 128 KB L2 cache): three times
 * in two minutes of machine cycles, twice in 100 s of `bench 6`.
 *
 * The workaround as Espressif posted it in the issue: a constructor of priority 101, so it runs
 * right after cache_hal_init() and before every other constructor and app_main. Only chips of
 * revision 3 have the field (cache_ll_preload_set_strategy() is empty for older ones, such as the
 * Guition board's v1.3).
 */

#include "app_cache.h"

#include "esp_log.h"
#include "sdkconfig.h"

#if CONFIG_IDF_TARGET_ESP32P4
#include "hal/cache_ll.h"
#include "soc/cache_struct.h"

static void __attribute__((constructor(101))) cache_arbiter_round_robin(void)
{
    cache_ll_preload_set_strategy(1, CACHE_TYPE_DATA, CACHE_LL_ID_ALL, CACHE_LL_PRELOAD_UNTIL_FETCH_DONE);
}
#endif

void app_cache_check(void)
{
#if CONFIG_IDF_TARGET_ESP32P4 && CONFIG_ESP32P4_REV_MIN_FULL >= 300
    ESP_LOGI("cache", "L1 D-cache arbitration %u, L1 I-cache %u, L2 %u (0 = round robin: esp-idf#19369 workaround)",
             (unsigned)CACHE.l1_dcache_ctrl.l1_dcache_undef_op, (unsigned)CACHE.l1_icache_ctrl.l1_icache_undef_op,
             (unsigned)CACHE.l2_cache_ctrl.l2_cache_undef_op);
#endif
}
