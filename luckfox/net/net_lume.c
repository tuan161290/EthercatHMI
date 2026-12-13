/*
 * net.h on the Luckfox Lume. The Lume has no Wi-Fi; its LAN is eth0 (env EHMI_LAN_IF), set up by
 * Linux (DHCP by udhcpc in the stock image). So the "Wi-Fi" the HMI shows is the LAN port: Connected with eth0's
 * IPv4 address while it has one, Retry ("no address on eth0") otherwise. Scan, join, forget and
 * switching it off are refused.
 *
 * Internet time, in the "net" task on start-up, every hour and on request: one SNTP request (RFC
 * 4330, UDP from an ephemeral port) to the HMI's server, then the clock goes into the RTC
 * (machine_clock_save_to_rtc). The stock image also runs ntp.org's ntpd as a daemon
 * (/etc/init.d/S49ntp, servers in /etc/ntp.conf; seen on the board 2026-12-13): it holds UDP 123,
 * so a second ntpd cannot run (the first version's "ntpd failed (1)"), and the kernel kept
 * STA_UNSYNC set for over 10 minutes although its servers answered. So the request is our own;
 * while the daemon runs the clock is only stepped when it is off by more than a second (the daemon
 * slews the rest). A failed sync is tried again after a minute. Settings in the machine store, key
 * "lume_ntp" (the ESP's "wifi" key has another layout).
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
#include <math.h>
#include <netdb.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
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

#define LAN_IF_DEFAULT "eth0"
#define NTP_PERIOD_MS (3600 * 1000)
#define NTP_RETRY_MS  (60 * 1000)
#define NTPD_PIDFILE  "/var/run/ntpd.pid" /* the system's daemon (S49ntp) */
#define NTP_UNIX_OFS  2208988800.0        /* seconds from 1900 (NTP) to 1970 (Unix) */
#define NTP_STEP_S    1.0                 /* with the daemon running, step only beyond this */
#define CFG_VERSION   1

typedef struct {
    uint8_t version;
    bool ntp_on;
    char server[NET_SERVER_MAX + 1];
} cfg_t;

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static net_status_t s_st;
static SemaphoreHandle_t s_sync_now;
static const char *s_lan_if = LAN_IF_DEFAULT; /* env EHMI_LAN_IF */

static bool lan_ip(uint8_t ip[4])
{
    struct ifaddrs *list = NULL;
    bool found = false;
    if (getifaddrs(&list) != 0) {
        return false;
    }
    for (struct ifaddrs *a = list; a; a = a->ifa_next) {
        if (a->ifa_addr && a->ifa_addr->sa_family == AF_INET && strcmp(a->ifa_name, s_lan_if) == 0 &&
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
    snprintf(s_st.reason, sizeof(s_st.reason), "%s%s", up ? "" : "no address on ", up ? "" : s_lan_if);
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

static bool system_ntpd_running(void)
{
    char t[16];
    if (!lume_read_text(NTPD_PIDFILE, t, sizeof(t))) {
        return false;
    }
    const int pid = atoi(t);
    return pid > 0 && kill(pid, 0) == 0;
}

static void ntp_result(bool ok, const char *error, const char *server)
{
    pthread_mutex_lock(&s_lock);
    if (ok) {
        s_st.last_sync = time(NULL);
    }
    snprintf(s_st.ntp_error, sizeof(s_st.ntp_error), "%s", error);
    pthread_mutex_unlock(&s_lock);
    if (ok) {
        ESP_LOGI(TAG, "clock set from %s", server);
        (void)machine_clock_save_to_rtc();
    } else {
        ESP_LOGW(TAG, "NTP: %s", error);
    }
}

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (double)t.tv_sec + t.tv_nsec / 1e9;
}

static double ntp_ts(const uint8_t *p) /* 64-bit NTP timestamp -> Unix seconds */
{
    const uint32_t sec = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
    const uint32_t frac = (uint32_t)p[4] << 24 | (uint32_t)p[5] << 16 | (uint32_t)p[6] << 8 | p[7];
    return (double)sec - NTP_UNIX_OFS + frac / 4294967296.0;
}

/* One SNTP exchange; the clock offset (server - here) in seconds. Tries each IPv4 address. */
static bool sntp_offset(const char *server, double *offset, char *err, size_t len)
{
    struct addrinfo hint = {.ai_family = AF_INET, .ai_socktype = SOCK_DGRAM}, *res = NULL;
    if (getaddrinfo(server, "123", &hint, &res) != 0 || res == NULL) {
        snprintf(err, len, "Server name not found");
        return false;
    }
    snprintf(err, len, "No answer from the server");
    bool ok = false;
    for (struct addrinfo *a = res; a && !ok; a = a->ai_next) {
        const int fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (fd < 0) {
            continue;
        }
        const struct timeval tmo = {.tv_sec = 3};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tmo, sizeof(tmo));
        uint8_t pkt[48] = {0x23}; /* LI 0, version 4, mode 3 (client) */
        const double t1 = now_s();
        if (sendto(fd, pkt, sizeof(pkt), 0, a->ai_addr, a->ai_addrlen) == (ssize_t)sizeof(pkt)) {
            uint8_t r[48];
            const ssize_t n = recv(fd, r, sizeof(r), 0);
            const double t4 = now_s();
            if (n == (ssize_t)sizeof(r) && (r[0] & 7) == 4 && r[1] != 0 && (r[0] >> 6) != 3) {
                const double t2 = ntp_ts(r + 32), t3 = ntp_ts(r + 40);
                *offset = ((t2 - t1) + (t3 - t4)) / 2;
                ok = true;
            } else if (n == (ssize_t)sizeof(r)) {
                snprintf(err, len, "Server not synchronised");
            }
        }
        close(fd);
    }
    freeaddrinfo(res);
    return ok;
}

/* One sync; true when the clock is now from a time server. */
static bool ntp_sync(void)
{
    char server[NET_SERVER_MAX + 1], err[48];
    pthread_mutex_lock(&s_lock);
    const bool on = s_st.ntp_on && s_st.state == NET_WIFI_CONNECTED;
    snprintf(server, sizeof(server), "%s", s_st.ntp_server);
    pthread_mutex_unlock(&s_lock);
    if (!on) {
        return false;
    }
    double ofs = 0;
    if (!sntp_offset(server, &ofs, err, sizeof(err))) {
        ntp_result(false, err, server);
        return false;
    }
    if (!system_ntpd_running() || fabs(ofs) > NTP_STEP_S) {
        const double t = now_s() + ofs;
        const struct timespec ts = {.tv_sec = (time_t)t, .tv_nsec = (long)((t - floor(t)) * 1e9)};
        if (clock_settime(CLOCK_REALTIME, &ts) != 0) {
            ntp_result(false, "Clock not settable", server);
            return false;
        }
    }
    ESP_LOGI(TAG, "%s: offset %.3f s", server, ofs);
    ntp_result(true, "", server);
    return true;
}

static void net_task(void *arg)
{
    (void)arg;
    TickType_t next = xTaskGetTickCount(); /* first sync as soon as the LAN has an address */
    for (;;) {
        refresh_lan();
        const bool asked = xSemaphoreTake(s_sync_now, pdMS_TO_TICKS(5000)) == pdTRUE;
        refresh_lan();
        if (asked || (int32_t)(xTaskGetTickCount() - next) >= 0) {
            pthread_mutex_lock(&s_lock);
            const bool up = s_st.state == NET_WIFI_CONNECTED && s_st.ntp_on;
            pthread_mutex_unlock(&s_lock);
            if (up) {
                next = xTaskGetTickCount() + pdMS_TO_TICKS(ntp_sync() ? NTP_PERIOD_MS : NTP_RETRY_MS);
            }
        }
    }
}

esp_err_t net_start(void)
{
    cfg_t c;
    memset(&s_st, 0, sizeof(s_st));
    s_st.wifi_on = true;
    s_lan_if = lume_env("EHMI_LAN_IF", LAN_IF_DEFAULT);
    snprintf(s_st.ssid, sizeof(s_st.ssid), "LAN (%s)", s_lan_if);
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

static void ip4(uint32_t host_order, uint8_t out[4])
{
    out[0] = (uint8_t)(host_order >> 24);
    out[1] = (uint8_t)(host_order >> 16);
    out[2] = (uint8_t)(host_order >> 8);
    out[3] = (uint8_t)host_order;
}

void net_lan_info(net_lan_t *out)
{
    char t[64];
    memset(out, 0, sizeof(*out));
    char path[64];
    snprintf(out->ifname, sizeof(out->ifname), "%s", s_lan_if);
#define SYSFS(attr) (snprintf(path, sizeof(path), "/sys/class/net/%s/" attr, s_lan_if), path)
    out->carrier = lume_read_text(SYSFS("carrier"), t, sizeof(t)) && atoi(t) == 1;
    if (out->carrier) { /* speed and duplex read "-1"/"unknown" or fail while the link is down */
        if (lume_read_text(SYSFS("speed"), t, sizeof(t)) && atoi(t) > 0) {
            out->speed_mbps = atoi(t);
        }
        out->full_duplex = lume_read_text(SYSFS("duplex"), t, sizeof(t)) &&
                           strncmp(t, "full", 4) == 0;
    }
    unsigned m[6];
    if (lume_read_text(SYSFS("address"), t, sizeof(t)) &&
        sscanf(t, "%x:%x:%x:%x:%x:%x", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) == 6) {
        for (int i = 0; i < 6; i++) {
            out->mac[i] = (uint8_t)m[i];
        }
    }

    struct ifaddrs *list = NULL;
    if (getifaddrs(&list) == 0) {
        for (struct ifaddrs *a = list; a; a = a->ifa_next) {
            if (a->ifa_addr && a->ifa_addr->sa_family == AF_INET && strcmp(a->ifa_name, s_lan_if) == 0) {
                ip4(ntohl(((struct sockaddr_in *)a->ifa_addr)->sin_addr.s_addr), out->ip);
                if (a->ifa_netmask) {
                    out->prefix = (uint8_t)__builtin_popcount(((struct sockaddr_in *)a->ifa_netmask)->sin_addr.s_addr);
                }
                break;
            }
        }
        freeifaddrs(list);
    }

    /* Default route of the LAN: "eth0 00000000 0101A8C0 0003 ..." (destination, gateway in network order). */
    FILE *f = fopen("/proc/net/route", "r");
    if (f) {
        char line[160], ifn[16];
        unsigned dest, gw, flags;
        while (fgets(line, sizeof(line), f)) {
            if (sscanf(line, "%15s %x %x %x", ifn, &dest, &gw, &flags) == 4 && strcmp(ifn, s_lan_if) == 0 &&
                dest == 0 && (flags & 0x2) /* RTF_GATEWAY */) {
                ip4(ntohl(gw), out->gateway);
                break;
            }
        }
        fclose(f);
    }

    f = fopen("/etc/resolv.conf", "r");
    if (f) {
        char line[128], addr[64];
        while (fgets(line, sizeof(line), f)) {
            struct in_addr ia;
            if (sscanf(line, "nameserver %63s", addr) == 1 && inet_pton(AF_INET, addr, &ia) == 1) {
                ip4(ntohl(ia.s_addr), out->dns);
                break;
            }
        }
        fclose(f);
    }
#undef SYSFS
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
