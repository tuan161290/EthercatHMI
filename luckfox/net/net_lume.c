/*
 * net.h on the Luckfox Lume. The Lume has no Wi-Fi; its LAN is eth0, set up by Linux (DHCP by
 * udhcpc in the stock image). So the "Wi-Fi" the HMI shows is the LAN port: Connected with eth0's
 * IPv4 address while it has one, Retry ("no address on eth0") otherwise. Scan, join, forget and
 * switching it off are refused.
 *
 * Internet time: busybox `ntpd -n -q -p <server>` in the "net" task, on start-up, every hour and on
 * request, then the clock goes into the RTC (machine_clock_save_to_rtc). Settings in the machine
 * store, key "lume_ntp" (the ESP's "wifi" key has another layout).
 */

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lume_port.h"
#include "machine_clock.h"
#include "machine_store.h"
#include "net.h"

static const char *TAG = "net";

#define LAN_IF        "eth0"
#define NTP_PERIOD_MS (3600 * 1000)
#define CFG_VERSION   1

typedef struct {
    uint8_t version;
    bool ntp_on;
    char server[NET_SERVER_MAX + 1];
} cfg_t;

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static net_status_t s_st;
static SemaphoreHandle_t s_sync_now;

static bool lan_ip(uint8_t ip[4])
{
    struct ifaddrs *list = NULL;
    bool found = false;
    if (getifaddrs(&list) != 0) {
        return false;
    }
    for (struct ifaddrs *a = list; a; a = a->ifa_next) {
        if (a->ifa_addr && a->ifa_addr->sa_family == AF_INET && strcmp(a->ifa_name, LAN_IF) == 0 &&
            (a->ifa_flags & IFF_RUNNING)) {
            const uint32_t v = ntohl(((struct sockaddr_in *)a->ifa_addr)->sin_addr.s_addr);
            ip[0] = (uint8_t)(v >> 24);
            ip[1] = (uint8_t)(v >> 16);
            ip[2] = (uint8_t)(v >> 8);
            ip[3] = (uint8_t)v;
            found = true;
            break;
        }
    }
    freeifaddrs(list);
    return found;
}

static void refresh_lan(void)
{
    uint8_t ip[4] = {0};
    const bool up = lan_ip(ip);
    pthread_mutex_lock(&s_lock);
    s_st.state = up ? NET_WIFI_CONNECTED : NET_WIFI_RETRY;
    memcpy(s_st.ip, ip, 4);
    snprintf(s_st.reason, sizeof(s_st.reason), "%s", up ? "" : "no address on " LAN_IF);
    pthread_mutex_unlock(&s_lock);
}

static void save_cfg(void)
{
    cfg_t c = {.version = CFG_VERSION};
    pthread_mutex_lock(&s_lock);
    c.ntp_on = s_st.ntp_on;
    snprintf(c.server, sizeof(c.server), "%s", s_st.ntp_server);
    pthread_mutex_unlock(&s_lock);
    if (machine_store_save("lume_ntp", &c, sizeof(c)) != ESP_OK) {
        ESP_LOGW(TAG, "NTP settings not saved");
    }
}

static void ntp_sync(void)
{
    char server[NET_SERVER_MAX + 1], cmd[160];
    pthread_mutex_lock(&s_lock);
    const bool on = s_st.ntp_on && s_st.state == NET_WIFI_CONNECTED;
    snprintf(server, sizeof(server), "%s", s_st.ntp_server);
    pthread_mutex_unlock(&s_lock);
    if (!on) {
        return;
    }
    for (char *p = server; *p; p++) { /* the name goes into a shell command */
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '.' ||
              *p == '-')) {
            ESP_LOGW(TAG, "NTP server name '%s' refused", server);
            return;
        }
    }
    snprintf(cmd, sizeof(cmd), "ntpd -n -q -p %s >/dev/null 2>&1", server);
    const int r = system(cmd);
    pthread_mutex_lock(&s_lock);
    if (r == 0) {
        s_st.last_sync = time(NULL);
        s_st.ntp_error[0] = 0;
    } else {
        snprintf(s_st.ntp_error, sizeof(s_st.ntp_error), "ntpd failed (%d)", WIFEXITED(r) ? WEXITSTATUS(r) : -1);
    }
    pthread_mutex_unlock(&s_lock);
    if (r == 0) {
        ESP_LOGI(TAG, "clock set from %s", server);
        (void)machine_clock_save_to_rtc();
    } else {
        ESP_LOGW(TAG, "NTP sync with %s failed", server);
    }
}

static void net_task(void *arg)
{
    (void)arg;
    TickType_t last = 0;
    bool first = true;
    for (;;) {
        refresh_lan();
        const bool asked = xSemaphoreTake(s_sync_now, pdMS_TO_TICKS(5000)) == pdTRUE;
        refresh_lan();
        if (asked || first || xTaskGetTickCount() - last >= pdMS_TO_TICKS(NTP_PERIOD_MS)) {
            pthread_mutex_lock(&s_lock);
            const bool up = s_st.state == NET_WIFI_CONNECTED;
            pthread_mutex_unlock(&s_lock);
            if (up || asked) {
                ntp_sync();
                last = xTaskGetTickCount();
                first = false;
            }
        }
    }
}

esp_err_t net_start(void)
{
    cfg_t c;
    memset(&s_st, 0, sizeof(s_st));
    s_st.wifi_on = true;
    snprintf(s_st.ssid, sizeof(s_st.ssid), "LAN (" LAN_IF ")");
    s_st.ntp_on = true;
    snprintf(s_st.ntp_server, sizeof(s_st.ntp_server), "%s", NET_NTP_DEFAULT);
    if (machine_store_load("lume_ntp", &c, sizeof(c)) == ESP_OK && c.version == CFG_VERSION) {
        s_st.ntp_on = c.ntp_on;
        c.server[NET_SERVER_MAX] = 0;
        if (c.server[0]) {
            snprintf(s_st.ntp_server, sizeof(s_st.ntp_server), "%s", c.server);
        }
    }
    refresh_lan();
    s_sync_now = xSemaphoreCreateBinary();
    if (s_sync_now == NULL ||
        xTaskCreatePinnedToCore(net_task, "net", 4096, NULL, 3, NULL, 0) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void net_status(net_status_t *out)
{
    pthread_mutex_lock(&s_lock);
    *out = s_st;
    pthread_mutex_unlock(&s_lock);
}

int net_scan_results(net_ap_t *out, int max)
{
    (void)out;
    (void)max;
    return 0;
}

esp_err_t net_set_wifi(bool on)
{
    return on ? ESP_OK : ESP_ERR_NOT_SUPPORTED;
}

esp_err_t net_join(const char *ssid, const char *password)
{
    (void)ssid;
    (void)password;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t net_forget(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t net_scan(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t net_set_ntp(bool on, const char *server)
{
    pthread_mutex_lock(&s_lock);
    s_st.ntp_on = on;
    if (server && *server) {
        snprintf(s_st.ntp_server, sizeof(s_st.ntp_server), "%s", server);
    }
    pthread_mutex_unlock(&s_lock);
    save_cfg();
    if (on) {
        xSemaphoreGive(s_sync_now);
    }
    return ESP_OK;
}

esp_err_t net_ntp_sync_now(void)
{
    net_status_t st;
    net_status(&st);
    if (!st.ntp_on || st.state != NET_WIFI_CONNECTED) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreGive(s_sync_now);
    return ESP_OK;
}

const char *net_state_text(net_wifi_state_t s)
{
    switch (s) {
    case NET_WIFI_OFF: return "Off";
    case NET_WIFI_STARTING: return "Starting";
    case NET_WIFI_FAILED: return "Failed";
    case NET_WIFI_IDLE: return "Not connected";
    case NET_WIFI_CONNECTING: return "Connecting";
    case NET_WIFI_CONNECTED: return "Connected";
    case NET_WIFI_RETRY: return "No LAN address";
    default: return "?";
    }
}
