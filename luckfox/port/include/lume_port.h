/* Helpers shared by the Lume port's files (not part of any ESP-IDF API). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Environment variable `name`, or `def` when unset or empty. */
const char *lume_env(const char *name, const char *def);
/** CPU of the EtherCAT cycle (EHMI_RT_CPU, default LUME_RT_CPU). */
int lume_rt_cpu(void);
/** Settings folder (EHMI_DATA, default LUME_DATA_DIR), created on first use. */
const char *lume_data_dir(void);
/** mkdir -p */
bool lume_mkdirs(const char *path);
/** Read a short text file (sysfs) into buf, trailing newline removed; false if unreadable. */
bool lume_read_text(const char *path, char *buf, size_t len);
/** Write a short text file (sysfs). */
bool lume_write_text(const char *path, const char *text);

#ifdef __cplusplus
}
#endif
