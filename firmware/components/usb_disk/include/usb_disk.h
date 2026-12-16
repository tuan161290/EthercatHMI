/*
 * USB flash disk for result files (after WatchButtonInspect's components/result, 2026-12-04..16).
 *
 * A FAT flash disk on the P4's USB host is mounted at /usb. Callers queue text lines for a file;
 * a task of its own appends each one (open, write, fsync, close), so a disk pulled out between two
 * lines loses nothing. Without a disk, or while it cannot be written, the lines wait in PSRAM (at
 * most USB_DISK_WAIT_MAX; then the oldest are dropped and counted as lost) and are written as soon
 * as a disk is mounted.
 *
 * USB host: if nobody installed it yet, usb_disk_start() installs it and runs the USB Host Library.
 * Otherwise (the rotary app: components/usb_serial owns it, Full Speed only behind the board's hub)
 * the MSC driver joins it as one more client; then call usb_disk_start() after usb_serial_start().
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define USB_DISK_MOUNT    "/usb"
#define USB_DISK_WAIT_MAX 500 /* lines waiting for a disk, in PSRAM */
#define USB_DISK_FILE_LEN 48  /* file name, in the disk's root folder */
#define USB_DISK_LINE_LEN 320 /* a line or a header, without its line end */

typedef enum {
    USB_DISK_NONE,       /*!< Nothing plugged in */
    USB_DISK_OK,         /*!< Mounted: lines are written */
    USB_DISK_BAD,        /*!< Plugged in, but no FAT on it: usb_disk_format() */
    USB_DISK_EJECTED,    /*!< Released by usb_disk_eject(): it can be pulled out */
    USB_DISK_FORMATTING,
} usb_disk_state_t;

typedef struct {
    uint8_t state;               /*!< usb_disk_state_t */
    bool write_error;            /*!< The last write failed (disk full, write protected, ...) */
    bool format_failed;          /*!< The last usb_disk_format() failed */
    uint32_t total_mb, free_mb;  /*!< Of the mounted disk */
    uint32_t waiting;            /*!< Lines in memory, not on the disk yet */
    uint32_t written;            /*!< Lines written since start-up */
    uint32_t lost;               /*!< Lines dropped since start-up: more waited than fit in memory */
    char file[USB_DISK_FILE_LEN]; /*!< The file written last */
} usb_disk_status_t;

/** Start the disk task and the MSC driver (and the USB host if nobody installed it). Once. */
esp_err_t usb_disk_start(void);

/**
 * Queue one line for `file` (a name in the root folder, e.g. "20261216_Rotary.csv"). `header` (may be
 * NULL) is written before it when the file is new, or when the file's header differs from it (once
 * per mount). Neither has a line end: CR LF is added. Copies everything; any task.
 * @return false if the oldest waiting line had to be dropped to make room (it is counted as lost)
 */
bool usb_disk_append(const char *file, const char *header, const char *line);

void usb_disk_status(usb_disk_status_t *out);

/** Write what waits, then release the disk so it can be pulled out. Asynchronous. */
void usb_disk_eject(void);

/** Format a disk that did not mount (USB_DISK_BAD) as FAT, then mount it. Erases it. Asynchronous. */
void usb_disk_format(void);

#ifdef __cplusplus
}
#endif
