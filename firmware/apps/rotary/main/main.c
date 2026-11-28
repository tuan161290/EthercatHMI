/*
 * Rotary app: one Leadshine CL3B-EC EtherCAT stepper as a rotary axis (the shared app_core: axis
 * pages, topology, alarms), plus a Keyence DL-RS1A height gauge and a Modbus RTU PLC on two
 * PL2303 USB-RS232 cables behind a hub on the HS USB port (field.c).
 *
 * The machine sequence is not written yet.
 */

#include "app_core.h"
#include "field.h"

void app_main(void)
{
    app_core_start(); /* first: the HMI takes its internal RAM before anything else */
    field_start();
}
