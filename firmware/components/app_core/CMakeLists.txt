# What every app does (firmware/apps/*): machine data, the HMI, the EtherCAT master tasks
# (topology Scan -> Accept -> Save, OP, cyclic process data, slave recovery), alarms, Wi-Fi and
# the console. An app's main calls app_core_start() (include/app_core.h).

idf_component_register(
    SRCS "app_core.c" "app_console.c" "app_alarms.c" "app_restart.c" "app_cache.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    PRIV_REQUIRES board hmi soem ecat machine net esp_timer esp_eth nvs_flash console
)

# app_restart.c records a software error in the panic handler before the reset, so the next start
# can tell what it was (as IDF's own esp_system panic test app wraps the handler).
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_panic_handler")
