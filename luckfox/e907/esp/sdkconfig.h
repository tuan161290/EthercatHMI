/*
 * The few sdkconfig values the shared code reads on the E907 (firmware/components/soem/port
 * include/soem/ec_options.h, firmware/components/ecat). Same sizes as the ESP and Linux builds
 * (firmware/sdkconfig.defaults: 19 slaves on the target bus). CONFIG_ECAT_PATH stays undefined:
 * the CSP path test is off, as in every app.
 */
#pragma once

#define CONFIG_SOEM_MAXSLAVE      20
#define CONFIG_SOEM_MAXGROUP      2
#define CONFIG_SOEM_MAXBUF        8
#define CONFIG_SOEM_MBXPOOLSIZE   6
#define CONFIG_SOEM_TIMEOUTRET_US 2000
