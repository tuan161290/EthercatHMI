/*
 * Rotary app: one Leadshine CL3B-EC EtherCAT stepper as a rotary axis (the shared app_core: axis
 * pages, topology, alarms), plus a Keyence DL-RS1A height gauge and a Modbus RTU PLC on two
 * PL2303 USB-RS232 cables behind a hub on the HS USB port (field.c).
 *
 * The machine sequence (seq.c): two-hand start, four check positions, OK/NG on max - min height.
 * Each result as a CSV line on a USB flash disk (results.c, components/usb_disk).
 */

#include "app_core.h"
#include "field.h"
#include "results.h"
#include "seq.h"
#include "app_hmi.h"
#include "sdkconfig.h"

void app_main(void)
{
    app_core_start(); /* first: the HMI takes its internal RAM before anything else */
    field_start();   /* starts the USB host (usb_serial) */
    results_start(); /* the USB flash disk joins that host */
    seq_start();
#if CONFIG_APP_HMI
    app_hmi_start(); /* the shared HMI pages show this machine */
#endif
}
