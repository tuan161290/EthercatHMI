# USB flash disk for result files (include/usb_disk.h): MSC on the P4's USB host, FAT at /usb,
# lines queued in PSRAM and appended by a task of its own.
idf_component_register(
    SRCS "usb_disk.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES fatfs vfs esp_timer
)
