# USB-RS232 cables (PL2303) on the HS USB port, behind a hub (include/usb_serial.h).
idf_component_register(
    SRCS "usb_serial.c" "pl2303.c"
    INCLUDE_DIRS "include"
    REQUIRES serial_proto
    PRIV_REQUIRES esp_hal_usb soc
)
