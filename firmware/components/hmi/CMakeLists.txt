idf_component_register(
    SRCS "hmi.c" "hmi_axis.c" "hmi_background.c" "hmi_cpu.c" "hmi_display.c" "hmi_icon.c" "hmi_lv_mem.c" "hmi_machine.c"
         "hmi_page_main_mc.c" "hmi_page_io_mc.c"
         "hmi_page_alarms.c" "hmi_page_ethercat.c" "hmi_page_info.c" "hmi_page_interp.c" "hmi_page_io.c" "hmi_page_main.c" "hmi_page_manual.c" "hmi_page_measure.c" "hmi_page_network.c"
         "hmi_page_servo.c" "hmi_page_settings.c" "hmi_page_teach.c" "hmi_present.c" "hmi_page_time.c" "hmi_page_todo.c" "hmi_page_usb.c"
         "hmi_screenshot.c" "hmi_shell.c" "hmi_splash.c" "hmi_theme.c" "hmi_touchlog.c" "hmi_widgets.c"
    INCLUDE_DIRS "include"
    REQUIRES board
    PRIV_REQUIRES esp_timer esp_driver_ppa nvs_flash ecat machine net esp_lcd esp_mm esp_app_format esp_psram spi_flash
    EMBED_FILES "fonts/OpenSans-Regular.ttf" "fonts/OpenSans-SemiBold.ttf" "images/hoyeon_logo.bin"
)

# LVGL calls these allocator hooks (CONFIG_LV_USE_CUSTOM_MALLOC); nothing else references the
# object file, so make the linker take it from this library.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u lv_malloc_core")
