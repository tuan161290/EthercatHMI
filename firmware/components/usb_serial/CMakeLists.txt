# USB-RS232 cables (PL2303) on the HS USB port, behind a hub (include/usb_serial.h).
idf_component_register(
    SRCS "usb_serial.c" "pl2303.c"
    INCLUDE_DIRS "include"
    REQUIRES serial_proto
    PRIV_REQUIRES esp_hal_usb soc
)

# Full Speed only root port on IDF 6.1 (usb_serial.c, "Full Speed only root port"): the HCD's calls
# into these two HAL functions go through usb_serial.c's __wrap_ functions.
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=usb_dwc_hal_init" "-Wl,--wrap=usb_dwc_hal_core_soft_reset")
