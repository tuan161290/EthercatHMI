# Rotary app: one EtherCAT stepper (Leadshine CL3B-EC) as a rotary axis, a Keyence DL-RS1A height
# gauge and a Modbus RTU PLC on two USB-RS232 cables (PL2303) behind a hub on the HS USB port.
cmake_minimum_required(VERSION 3.16)

# Components shared by every app; this folder adds only main/.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components")
# Settings shared by every app (firmware/sdkconfig.defaults), then this app's own, which win.
# A -D SDKCONFIG_DEFAULTS=... on the command line replaces both (e.g. a test build).
if(NOT DEFINED SDKCONFIG_DEFAULTS)
    set(SDKCONFIG_DEFAULTS
        "${CMAKE_CURRENT_LIST_DIR}/../../sdkconfig.defaults;${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults")
    # -D BOARD=<name> adds firmware/boards/<name>.defaults last (no BOARD: the Guition board).
    # Give each board its own build folder: the sdkconfig lives there.
    if(DEFINED BOARD AND NOT BOARD STREQUAL "")
        set(_board_defaults "${CMAKE_CURRENT_LIST_DIR}/../../boards/${BOARD}.defaults")
        if(NOT EXISTS "${_board_defaults}")
            message(FATAL_ERROR "BOARD=${BOARD}: ${_board_defaults} does not exist")
        endif()
        list(APPEND SDKCONFIG_DEFAULTS "${_board_defaults}")
    endif()
endif()
# The configuration lives in the build folder, so builds with other IDF versions or settings do
# not share one sdkconfig.
if(NOT DEFINED SDKCONFIG)
    set(SDKCONFIG "${CMAKE_BINARY_DIR}/sdkconfig")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Only build what main actually depends on.
idf_build_set_property(MINIMAL_BUILD ON)
project(ehmi_rotary)
