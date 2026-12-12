/*
 * The two HMI files that depend on the ESP32-P4 (hmi_cpu.c, hmi_present.c), for the Luckfox Lume.
 *
 * CPU load (title bar chip "CPU core0 · core1", console 'cpu'): "core 1" is the EtherCAT CPU
 * (LUME_RT_CPU), "core 0" the mean of the other CPUs, from /proc/stat once a second.
 * The frame rate and the longest refresh are counted as in hmi_cpu.c.
 *
 * hmi_present_front(): the picture as the screen shows it, for the console 'screenshot'
 * (hmi_screenshot.c prints BOARD_LCD_H_RES x BOARD_LCD_V_RES RGB565, which is the Lume's picture).
 */

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "board_display_lume.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "hmi_internal.h"
#include "lume_port.h"

#define SAMPLE_US 1000000
#define MAX_CPUS  8

static const char *TAG = "hmi_cpu";

static esp_timer_handle_t s_timer;
static uint64_t s_busy[MAX_CPUS], s_total[MAX_CPUS];
static atomic_uint s_frames;
static atomic_uint s_result; /* load0 | load1 << 8 | fps << 16 | valid << 31 */
static int64_t s_refr_start;
static atomic_uint s_refr_max_us;
static int64_t s_last_us;

/* Busy % of each CPU since the last call; returns the number of CPUs read. */
static int cpu_loads(unsigned *load)
{
    FILE *f = fopen("/proc/stat", "r");
    if (f == NULL) {
        return 0;
    }
    char line[256];
    int n = 0;
    while (fgets(line, sizeof(line), f)) {
        int cpu;
        unsigned long long u, ni, sy, id, io, irq, sirq, st;
        if (sscanf(line, "cpu%d %llu %llu %llu %llu %llu %llu %llu %llu", &cpu, &u, &ni, &sy, &id, &io, &irq, &sirq,
                   &st) != 9 ||
            cpu < 0 || cpu >= MAX_CPUS) {
            continue;
        }
        const uint64_t idle = id + io;
        const uint64_t total = u + ni + sy + id + io + irq + sirq + st;
        const uint64_t busy = total - idle;
        const uint64_t dt = total - s_total[cpu], db = busy - s_busy[cpu];
        s_total[cpu] = total;
        s_busy[cpu] = busy;
        load[cpu] = dt ? (unsigned)((db * 100 + dt / 2) / dt) : 0;
        if (cpu + 1 > n) {
            n = cpu + 1;
        }
    }
    fclose(f);
    return n;
}

static void sample_cb(void *arg)
{
    (void)arg;
    const int64_t now = esp_timer_get_time();
    const int64_t dt = now - s_last_us;
    s_last_us = now;
    unsigned load[MAX_CPUS] = {0};
    const int n = cpu_loads(load);
    const int rt = lume_rt_cpu();
    unsigned sum = 0, cnt = 0, l1 = 0;
    for (int c = 0; c < n; c++) {
        if (c == rt) {
            l1 = load[c];
        } else {
            sum += load[c];
            cnt++;
        }
    }
    const unsigned l0 = cnt ? (sum + cnt / 2) / cnt : 0;
    const unsigned frames = atomic_exchange_explicit(&s_frames, 0, memory_order_relaxed);
    unsigned fps = dt > 0 ? (unsigned)(((uint64_t)frames * 1000000 + (uint64_t)dt / 2) / (uint64_t)dt) : 0;
    fps = fps > 0x7FFF ? 0x7FFF : fps;
    atomic_store_explicit(&s_result, (l0 > 100 ? 100 : l0) | (l1 > 100 ? 100 : l1) << 8 | fps << 16 | 1u << 31,
                          memory_order_relaxed);
}

static void frame_cb(lv_event_t *e)
{
    (void)e;
    atomic_fetch_add_explicit(&s_frames, 1, memory_order_relaxed);
}

static void refr_cb(lv_event_t *e)
{
    const int64_t now = esp_timer_get_time();
    if (lv_event_get_code(e) == LV_EVENT_REFR_START) {
        s_refr_start = now;
        return;
    }
    const unsigned us = (unsigned)(now - s_refr_start);
    if (us > atomic_load_explicit(&s_refr_max_us, memory_order_relaxed)) {
        atomic_store_explicit(&s_refr_max_us, us, memory_order_relaxed);
    }
}

void hmi_cpu_start(lv_display_t *disp)
{
    lv_display_add_event_cb(disp, frame_cb, LV_EVENT_RENDER_READY, NULL);
    lv_display_add_event_cb(disp, refr_cb, LV_EVENT_REFR_START, NULL);
    lv_display_add_event_cb(disp, refr_cb, LV_EVENT_REFR_READY, NULL);
    unsigned dummy[MAX_CPUS];
    (void)cpu_loads(dummy);
    s_last_us = esp_timer_get_time();
    const esp_timer_create_args_t args = {.callback = sample_cb, .name = "hmi_cpu"};
    if (esp_timer_create(&args, &s_timer) != ESP_OK || esp_timer_start_periodic(s_timer, SAMPLE_US) != ESP_OK) {
        ESP_LOGE(TAG, "CPU load timer failed: the title bar shows no CPU load");
    }
}

bool hmi_cpu_get(hmi_cpu_t *out)
{
    const unsigned r = atomic_load_explicit(&s_result, memory_order_relaxed);
    if (!(r & 1u << 31)) {
        return false;
    }
    out->load[0] = r & 0xFF;
    out->load[1] = r >> 8 & 0xFF;
    out->fps = r >> 16 & 0x7FFF;
    return true;
}

uint32_t hmi_cpu_refr_max_us(void)
{
    return atomic_exchange_explicit(&s_refr_max_us, 0, memory_order_relaxed);
}

void *hmi_present_front(void)
{
    return lume_present_shadow();
}
