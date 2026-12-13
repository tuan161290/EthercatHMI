/*
 * The few sdkconfig values the shared SOEM port reads (firmware/components/soem/port:
 * include/soem/ec_options.h), for the E907 build. Same sizes as the ESP and Linux builds
 * (firmware/sdkconfig.defaults: 19 slaves on the target bus).
 */
#pragma once

#define CONFIG_SOEM_MAXSLAVE      20
#define CONFIG_SOEM_MAXGROUP      2
#define CONFIG_SOEM_MAXBUF        8
#define CONFIG_SOEM_MBXPOOLSIZE   6
#define CONFIG_SOEM_TIMEOUTRET_US 2000
