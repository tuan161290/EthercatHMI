/*
 * The two HMI files that depend on the ESP32-P4 (hmi_cpu.c, hmi_present.c), for the Luckfox Lume.
 *
 * CPU load (title bar chips "CPU 0 · 1 · 2 %" and "EtherCAT CPU 3 · n %", console 'cpu'), from
 * /proc/stat every 250 ms: each CPU, rt_cpu = the EtherCAT CPU (LUME_RT_CPU), plus load[1] = that CPU
 * and load[0] = the mean of the others for the code written for the ESP's two cores. The E907's
 * state (title bar chip while it runs or after it crashed) is its remoteproc's
 * /sys/class/remoteproc/remoteprocN/state, the N whose name is "e907_rproc".
 * The frame rate and the longest refresh are counted as in hmi_cpu.c.
 *
 * hmi_present_front(): the picture as the screen shows it, for the console 'screenshot'
 * (hmi_screenshot.c prints BOARD_LCD_H_RES x BOARD_LCD_V_RES XRGB8888 pixels, the Lume's picture).
 */

#include <dirent.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "board_display_lume.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "hmi_internal.h"
#include "lume_port.h"

#define SAMPLE_US 250000 /* 4 samples a second (user, 2026-12-13); /proc/stat counts in jiffies */
#define MAX_CPUS  8

static const char *TAG = "hmi_cpu";

static esp_timer_handle_t s_timer;
static uint64_t s_busy[MAX_CPUS], s_total[MAX_CPUS];
static atomic_uint s_frames;
static pthread_mutex_t s_res_lock = PTHREAD_MUTEX_INITIALIZER;
static hmi_cpu_t s_res;
static bool s_res_valid;
static char s_rproc_state[96]; /* path of the E907's remoteproc state file, "" = none */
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

static void find_e907(void)
{
    DIR *d = opendir("/sys/class/remoteproc");
    struct dirent *e;
    while (d && (e = readdir(d)) != NULL) {
        char path[96], name[32];
        if (e->d_name[0] == '.') {
            continue;
        }
        snprintf(path, sizeof(path), "/sys/class/remoteproc/%.40s/name", e->d_name);
        if (lume_read_text(path, name, sizeof(name)) && strncmp(name, "e907", 4) == 0) {
            snprintf(s_rproc_state, sizeof(s_rproc_state), "/sys/class/remoteproc/%.40s/state", e->d_name);
            break;
        }
    }
    if (d) {
        closedir(d);
    }
}

static hmi_cop_state_t e907_state(void)
{
    char t[24];
    if (s_rproc_state[0] == 0) {
        return HMI_COP_NONE;
    }
    if (!lume_read_text(s_rproc_state, t, sizeof(t))) {
        return HMI_COP_OFF;
    }
    return strncmp(t, "running", 7) == 0 ? HMI_COP_RUNNING : strncmp(t, "crashed", 7) == 0 ? HMI_COP_CRASHED : HMI_COP_OFF;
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
    hmi_cpu_t r = {.load = {l0 > 100 ? 100 : l0, l1 > 100 ? 100 : l1}, .fps = (uint16_t)fps, .rt_cpu = (int8_t)rt,
                   .cop = e907_state(), .cop_name = "E907"};
    for (int c = 0; c < n && c < HMI_CPU_MAX; c++) {
        r.cpu[c] = load[c] > 100 ? 100 : (uint8_t)load[c];
        r.ncpu = (uint8_t)(c + 1);
    }
    pthread_mutex_lock(&s_res_lock);
    s_res = r;
    s_res_valid = true;
    pthread_mutex_unlock(&s_res_lock);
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
    find_e907();
    s_last_us = esp_timer_get_time();
    const esp_timer_create_args_t args = {.callback = sample_cb, .name = "hmi_cpu"};
    if (esp_timer_create(&args, &s_timer) != ESP_OK || esp_timer_start_periodic(s_timer, SAMPLE_US) != ESP_OK) {
        ESP_LOGE(TAG, "CPU load timer failed: the title bar shows no CPU load");
    }
}

bool hmi_cpu_get(hmi_cpu_t *out)
{
    pthread_mutex_lock(&s_res_lock);
    const bool ok = s_res_valid;
    *out = s_res;
    pthread_mutex_unlock(&s_res_lock);
    return ok;
}

uint32_t hmi_cpu_refr_max_us(void)
{
    return atomic_exchange_explicit(&s_refr_max_us, 0, memory_order_relaxed);
}

void *hmi_present_front(void)
{
    return lume_present_shadow();
}
