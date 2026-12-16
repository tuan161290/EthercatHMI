idf_component_register(
    SRCS "main.c" "field.c" "seq.c" "app_hmi.c" "results.c"
    PRIV_REQUIRES app_core usb_serial usb_disk serial_proto ecat machine hmi console esp_timer
    EMBED_FILES "images/jig.bin"
)
