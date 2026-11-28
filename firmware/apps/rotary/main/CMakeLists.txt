idf_component_register(
    SRCS "main.c" "field.c"
    PRIV_REQUIRES app_core usb_serial serial_proto ecat machine console esp_timer
)
