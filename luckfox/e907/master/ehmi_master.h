/*
 * The EtherCAT master on the E907 (components/ecat/ecat_master.c) and what it needs from the
 * firmware around it (ehmi_e907.c).
 */
#pragma once

#include <stdbool.h>
#include "ecat_topology.h"

/** Start the master once: PHY, GMAC1, link, then scan -> compare -> OP. */
void ehmi_master_start(void);
bool ehmi_master_started(void);

/** Text commands of the endpoint: topo, scan, accept, recheck, forget yes, stop, selftest, status.
 *  Returns false if `text` is none of them. */
bool ehmi_master_command(const char *text);

/** Topology from Linux, before ehmi_master_start(); NULL = none saved. */
void ehmi_topology_set(const ecat_topology_t *topo, const ecat_topo_meta_t *meta);
/** The master saved (or, with NULL, erased) the topology: Linux stores it. */
void ehmi_topology_changed(const ecat_topology_t *topo, const ecat_topo_meta_t *meta);

/** ehmi_e907.c: send bytes to Linux on the endpoint (dropped while it is closed). */
void ehmi_send(const char *buf, int len);
void e907_log_start(void);
