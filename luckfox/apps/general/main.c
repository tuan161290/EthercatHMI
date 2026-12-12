/*
 * General App on the Luckfox Lume: the same app_core_start() as firmware/apps/general, as a Linux
 * process (luckfox/rootfs/S90ehmi starts it at boot).
 *
 * Before it: memory locked (no page faults in the EtherCAT cycle), SIGPIPE ignored (the console
 * FIFO), stdout line-buffered for the log file. After it the main thread only waits.
 */

#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "app_core.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "main";

int main(void)
{
    (void)esp_timer_get_time(); /* time zero of the log and esp_timer_get_time() */
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0) {
        ESP_LOGW(TAG, "mlockall failed (not root?): the EtherCAT cycle may stall on page faults");
    }
    ESP_LOGI(TAG, "EtherCAT HMI, General App, Luckfox Lume");
    app_core_start();
    for (;;) {
        pause();
    }
}
