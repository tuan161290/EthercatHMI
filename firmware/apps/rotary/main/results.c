/*
 * Results of the rotary app on a USB flash disk (results.h).
 *
 * File: <YYYYMMDD>_Rotary.csv in the disk's root folder ("NODATE_Rotary.csv" while the clock is not
 * set: this board has no RTC, Settings > Time or NTP sets it). Comma-separated, CR LF:
 *   Date,Time,Result,H1 (mm),...,H4 (mm),Max-min (mm),Tolerance (mm),H1-M1 (mm),...,H4-M4 (mm),Cycle (s),Total,OK,NG
 * Heights in mm with 4 decimals (the cycle measures in 0.0001 mm); the H-M columns only when the
 * cycle was compared with the master part; a master cycle writes its heights with Result "MASTER".
 * Lines wait in memory without a disk (components/usb_disk). Setting "Save to USB" in the machine
 * store, key "rot_usb" (on by default).
 *
 * Alarms (warnings, leave the list when their cause is gone):
 *   U01 results are not saved to USB: saving on, but no disk, not readable, ejected or a write error
 *       (only 10 s after start-up, so that a disk plugged in has been mounted);
 *   U02 results were lost: more waited for a disk than fit in memory (until the next start-up).
 */

#include "results.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <dirent.h>
#include <sys/stat.h>
#include "esp_attr.h"
#include "esp_console.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "machine_alarm.h"
#include "machine_clock.h"
#include "machine_store.h"
#include "rotary_io.h"
#include "seq.h"
#include "usb_disk.h"

static const char *TAG = "results";

#define KEY_CFG      "rot_usb"
#define CFG_VERSION  1
#define SETTLE_US    10000000 /* a disk plugged in at start-up is mounted well before */
#define ALARM_MS     1000

typedef struct {
    uint16_t version;
    uint8_t save;
    uint8_t reserved;
} cfg_blob_t;

static const char HEADER[] =
    "Date,Time,Result,H1 (mm),H2 (mm),H3 (mm),H4 (mm),Max-min (mm),Tolerance (mm),"
    "H1-M1 (mm),H2-M2 (mm),H3-M3 (mm),H4-M4 (mm),Cycle (s),Total,OK,NG";

static volatile bool s_save = true;
static bool s_started;

/* 0.0001 mm -> "12.3456" / "-0.0500" */
static int mm4(char *out, size_t len, int32_t v)
{
    const uint32_t a = (uint32_t)(v < 0 ? -(int64_t)v : v);
    return snprintf(out, len, "%s%" PRIu32 ".%04" PRIu32, v < 0 ? "-" : "", a / 10000, a % 10000);
}

/* Called by the sequence task only: its buffers are static (PSRAM), off that task's stack. */
void results_cycle(void)
{
    if (!s_save || !s_started) {
        return;
    }
    static EXT_RAM_BSS_ATTR seq_status_t s;
    static EXT_RAM_BSS_ATTR char line[USB_DISK_LINE_LEN];
    seq_cfg_t cfg;
    seq_read(&s);
    seq_cfg_get(&cfg);
    const bool master = s.result == RIO_RESULT_MASTER;
    if (!master && s.result != RIO_RESULT_OK && s.result != RIO_RESULT_NG) {
        return;
    }
    char file[USB_DISK_FILE_LEN] = "NODATE_Rotary.csv", day[16] = "", hms[16] = "";
    if (machine_clock_valid()) {
        const time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        strftime(file, sizeof(file), "%Y%m%d_Rotary.csv", &tm);
        strftime(day, sizeof(day), "%Y-%m-%d", &tm);
        strftime(hms, sizeof(hms), "%H:%M:%S", &tm);
    }
    size_t n = (size_t)snprintf(line, sizeof(line), "%s,%s,%s", day, hms,
                                master ? "MASTER" : s.result == RIO_RESULT_OK ? "OK" : "NG");
    for (int i = 0; i < SEQ_POINTS && n < sizeof(line); i++) {
        line[n++] = ',';
        if (s.h_valid[i]) {
            n += (size_t)mm4(line + n, sizeof(line) - n, s.h[i]);
        }
    }
    if (n < sizeof(line)) {
        line[n++] = ',';
        if (!master) {
            n += (size_t)mm4(line + n, sizeof(line) - n, s.diff);
        }
    }
    if (n < sizeof(line)) {
        line[n++] = ',';
        n += (size_t)mm4(line + n, sizeof(line) - n, cfg.tol);
    }
    for (int i = 0; i < SEQ_POINTS && n < sizeof(line); i++) {
        line[n++] = ',';
        if (!master && s.m_used) {
            n += (size_t)mm4(line + n, sizeof(line) - n, s.m_dev[i]);
        }
    }
    if (n < sizeof(line)) {
        n += (size_t)snprintf(line + n, sizeof(line) - n, ",%" PRIu32 ".%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32,
                              s.cycle_ms / 1000, (s.cycle_ms % 1000) / 100, s.total, s.ok, s.ng);
    }
    line[sizeof(line) - 1] = '\0';
    if (!usb_disk_append(file, HEADER, line)) {
        ESP_LOGW(TAG, "too many results waiting for a USB disk: the oldest was dropped");
    }
}

/* ---- Setting, HMI ---- */

bool results_save_set(bool on)
{
    s_save = on;
    const cfg_blob_t b = {.version = CFG_VERSION, .save = on};
    return machine_store_save(KEY_CFG, &b, sizeof(b)) == ESP_OK;
}

void results_disk_status(hmi_disk_status_t *out)
{
    usb_disk_status_t st;
    usb_disk_status(&st);
    memset(out, 0, sizeof(*out));
    /* usb_disk_state_t and hmi_disk_state_t name the same states in the same order */
    out->state = st.state;
    out->save = s_save;
    out->write_error = st.write_error;
    out->format_failed = st.format_failed;
    out->total_mb = st.total_mb;
    out->free_mb = st.free_mb;
    out->waiting = st.waiting;
    out->written = st.written;
    out->lost = st.lost;
    snprintf(out->file, sizeof(out->file), "%s", st.file);
}

void results_eject(void)
{
    usb_disk_eject();
}

void results_format(void)
{
    usb_disk_format();
}

/* ---- Alarms ---- */

static void alarm_cb(void *arg)
{
    (void)arg;
    usb_disk_status_t st;
    usb_disk_status(&st);
    const bool missing = s_save && (st.state != USB_DISK_OK || st.write_error);
    char cause[MACHINE_ALARM_CAUSE_LEN];
    snprintf(cause, sizeof(cause), "%s. %" PRIu32 " result(s) wait in memory and are lost at power off.",
             st.state == USB_DISK_BAD          ? "The flash disk is not readable (FAT32 needed)"
             : st.state == USB_DISK_FORMATTING ? "The flash disk is being formatted"
             : st.state == USB_DISK_EJECTED    ? "The flash disk was ejected"
             : st.write_error                  ? "Writing to the flash disk failed (full or write protected?)"
                                               : "No flash disk in a USB port",
             st.waiting);
    const machine_alarm_spec_t disk = {
        .code = "U01", .sev = MACHINE_ALARM_WARNING, .title = "Results are not saved to USB", .source = "USB flash disk",
        .cause = cause,
        .remedy = "Plug a FAT32 flash disk into a USB port of the board: the waiting results are written at once. A "
                  "disk that is not FAT32 can be formatted in Settings > USB disk (it erases the disk). Or switch "
                  "saving off there.",
    };
    machine_alarm_update(&disk, esp_timer_get_time() > SETTLE_US && missing);
    const machine_alarm_spec_t lost = {
        .code = "U02", .sev = MACHINE_ALARM_WARNING, .title = "Results were lost", .source = "USB flash disk",
        .cause = "More results waited for a flash disk than fit in memory (500); the oldest were dropped.",
        .remedy = "Plug in a flash disk. The lost results cannot be recovered; this warning stays until the next "
                  "start-up.",
    };
    machine_alarm_update(&lost, st.lost > 0);
}

/* ---- Console ---- */

/* "res ls": the files in the disk's root folder */
static void disk_ls(void)
{
    DIR *d = opendir(USB_DISK_MOUNT);
    if (d == NULL) {
        printf("cannot list " USB_DISK_MOUNT "\n");
        return;
    }
    struct dirent *e;
    int n = 0;
    while ((e = readdir(d)) != NULL) {
        char path[300];
        struct stat st;
        snprintf(path, sizeof(path), USB_DISK_MOUNT "/%s", e->d_name);
        if (stat(path, &st) == 0) {
            printf("%10ld  %s%s\n", (long)st.st_size, e->d_name, S_ISDIR(st.st_mode) ? "/" : "");
            n++;
        }
    }
    closedir(d);
    printf("%d file(s)\n", n);
}

/* "res cat [file] [n]": the last n lines of a file (default: the one written last, 20 lines) */
static void disk_cat(const char *name, int lines)
{
    char path[USB_DISK_FILE_LEN + 8];
    snprintf(path, sizeof(path), USB_DISK_MOUNT "/%s", name);
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        printf("cannot open %s\n", path);
        return;
    }
    static EXT_RAM_BSS_ATTR char buf[8192];
    long start = 0;
    if (fseek(f, 0, SEEK_END) == 0) {
        const long size = ftell(f);
        start = size > (long)sizeof(buf) - 1 ? size - ((long)sizeof(buf) - 1) : 0;
        printf("%s: %ld bytes\n", path, size);
    }
    fseek(f, start, SEEK_SET);
    const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    /* back from the end over `lines` line ends (a last line end does not count) */
    size_t at = n;
    int seen = 0;
    while (at > 0) {
        if (buf[at - 1] == '\n' && at != n && ++seen > lines) {
            break;
        }
        at--;
    }
    fputs(buf + at, stdout);
    if (n && buf[n - 1] != '\n') {
        printf("\n(no line end at the end of the file)\n");
    }
}

static int cmd_res(int argc, char **argv)
{
    const char *op = argc > 1 ? argv[1] : "";
    if (strcmp(op, "save") == 0 && argc == 3 && (strcmp(argv[2], "on") == 0 || strcmp(argv[2], "off") == 0)) {
        if (!results_save_set(argv[2][1] == 'n')) {
            printf("setting not stored\n");
        }
    } else if (strcmp(op, "eject") == 0) {
        usb_disk_eject();
        vTaskDelay(pdMS_TO_TICKS(1000));
    } else if (strcmp(op, "format") == 0 && argc == 3 && strcmp(argv[2], "yes") == 0) {
        usb_disk_format();
        vTaskDelay(pdMS_TO_TICKS(1000));
    } else if (strcmp(op, "ls") == 0 || strcmp(op, "cat") == 0) {
        usb_disk_status_t st;
        usb_disk_status(&st);
        if (st.state != USB_DISK_OK) {
            printf("no USB disk mounted\n");
            return 1;
        }
        if (op[0] == 'l') {
            disk_ls();
        } else {
            const char *name = argc > 2 && atoi(argv[2]) == 0 ? argv[2] : st.file;
            const char *num = argc > 3 ? argv[3] : argc > 2 && atoi(argv[2]) > 0 ? argv[2] : "20";
            if (!name[0]) {
                printf("nothing written yet: res cat <file> [lines]\n");
                return 1;
            }
            disk_cat(name, atoi(num) > 0 ? atoi(num) : 20);
        }
        return 0;
    } else if (strcmp(op, "test") == 0) { /* a made-up line, to check the disk without the machine */
        char line[96], day[32] = "";
        if (machine_clock_valid()) {
            const time_t now = time(NULL);
            struct tm tm;
            localtime_r(&now, &tm);
            strftime(day, sizeof(day), "%Y-%m-%d,%H:%M:%S", &tm);
        } else {
            snprintf(day, sizeof(day), ",");
        }
        snprintf(line, sizeof(line), "%s,TEST,1.0000,1.0001,1.0002,1.0003,0.0003,0.0150,,,,,0.0,0,0,0", day);
        (void)usb_disk_append("TEST_Rotary.csv", HEADER, line);
        vTaskDelay(pdMS_TO_TICKS(1500));
    } else if (argc > 1) {
        printf("res                    status of the USB disk and the result lines\n"
               "res save on|off        write each cycle's result to the disk (stored)\n"
               "res test               write a made-up line to TEST_Rotary.csv\n"
               "res ls                 the files on the disk\n"
               "res cat [file] [n]     the last n lines (20) of a file (the one written last)\n"
               "res eject              write what waits, then release the disk\n"
               "res format yes         format a disk that is not readable (FAT32); erases it\n");
        return 1;
    }
    usb_disk_status_t st;
    usb_disk_status(&st);
    static const char *const state[] = {"none", "ready", "NOT READABLE (FAT32 needed)", "ejected", "formatting"};
    printf("Save %s | USB disk %s%s, %" PRIu32 " of %" PRIu32 " MB free\n", s_save ? "on" : "off",
           st.state < 5 ? state[st.state] : "?", st.write_error ? ", WRITE ERROR" : "", st.free_mb, st.total_mb);
    printf("File \"%s\" | %" PRIu32 " written, %" PRIu32 " waiting, %" PRIu32 " lost | clock %s\n", st.file, st.written,
           st.waiting, st.lost, machine_clock_valid() ? "set" : "NOT SET (no date in the lines)");
    return 0;
}

void results_start(void)
{
    cfg_blob_t b;
    if (machine_store_load(KEY_CFG, &b, sizeof(b)) == ESP_OK && b.version == CFG_VERSION) {
        s_save = b.save != 0;
    }
    const esp_err_t err = usb_disk_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "USB disk not started: %s", esp_err_to_name(err));
        return;
    }
    s_started = true;
    static esp_timer_handle_t t;
    const esp_timer_create_args_t ta = {.callback = alarm_cb, .name = "res_alarm"};
    if (esp_timer_create(&ta, &t) == ESP_OK) {
        (void)esp_timer_start_periodic(t, ALARM_MS * 1000ULL);
    }
    const esp_console_cmd_t cmd = {
        .command = "res", .help = "Results on the USB flash disk: status | save on|off | test | ls | cat [file] [n] | eject | format yes",
        .func = cmd_res,
    };
    if (esp_console_cmd_register(&cmd) != ESP_OK) {
        ESP_LOGW(TAG, "console command res not registered");
    }
    ESP_LOGI(TAG, "results to USB: %s", s_save ? "on" : "off");
}
