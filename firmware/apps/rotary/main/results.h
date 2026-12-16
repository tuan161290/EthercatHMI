/*
 * Results of the rotary app on a USB flash disk (results.c; user, 2026-12-16, after
 * WatchButtonInspect): one CSV line per finished cycle (OK, NG, and master cycles) in
 * <YYYYMMDD>_Rotary.csv on the disk (components/usb_disk).
 */
#pragma once

#include <stdbool.h>
#include "hmi_machine.h"

/** Load the setting, start the disk (after field_start(): usb_serial owns the USB host), alarms U01/U02, console "res". */
void results_start(void);

/** A cycle ended with a result (seq.c, after OK/NG or a master stored): queue its line. Sequence task only. */
void results_cycle(void);

/* For the HMI (hmi_machine_t.disk_*) */
void results_disk_status(hmi_disk_status_t *out);
bool results_save_set(bool on);
void results_eject(void);
void results_format(void);
