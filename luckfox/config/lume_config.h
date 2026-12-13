/*
 * Options of the Luckfox Lume port (the ESP builds set these through Kconfig). Most can also be
 * changed at run time with an environment variable, named after each option; the init script
 * (luckfox/rootfs/S90ehmi) sets them.
 */
#pragma once

/* Board facts (docs/LUCKFOX_LUME.md): Allwinner T153, 4x Cortex-A7, 2x GbE (eth0, eth1). */

/* EtherCAT port. eth0 stays the LAN port (SSH, deploy); eth1 goes to the first slave's IN port.
 * Give eth1 no IP address and no DHCP client. Env EHMI_ECAT_IF. */
#define LUME_ECAT_IFNAME "eth1"

/* CPU for the EtherCAT cycle task ("core 1" of the ESP code); the other tasks run on the
 * other CPUs ("core 0"). Env EHMI_RT_CPU. */
#define LUME_RT_CPU 3

/* SCHED_FIFO priority of a task with the ESP priority CONFIG_SOEM_RT_TASK_PRIO; tasks below
 * CONFIG_SOEM_WORKER_TASK_PRIO run as normal (SCHED_OTHER) threads. */
#define LUME_RT_FIFO_PRIO 80

/* Display: sunxi DRM's fbdev emulation, 32 bpp, two pages (yres_virtual = 2 x yres). */
#define LUME_FBDEV "/dev/fb0"
/* Clockwise turn from the HMI's landscape picture to the panel as wired. The 9-DSI-TOUCH-B is
 * 720x1280 portrait. 90 (as 'luckfox_lvgl_demo 0 1') showed the HMI upside down on the user's board
 * (2026-12-13); 270 is right side up and matches the kernel's 'fbcon=rotate:3'. Touch follows the
 * same value. Env EHMI_ROTATION (0, 90, 180, 270). */
#define LUME_PANEL_ROTATION 270
/* The HMI's size (BOARD_UI_*) after the turn above: 1280x720 for the 9-DSI-TOUCH-B. */
#define LUME_UI_H_RES 1280
#define LUME_UI_V_RES 720
#define LUME_PANEL_NAME "9-DSI-TOUCH-B"
/* Background: a soft diagonal gradient instead of the solid grey (user, 2026-12-13). Needs the
 * 32-bit rendering of this build (no banding, no dithering); the ESP boards keep the solid grey.
 * Colours in components/hmi/hmi_shell.c (HMI_BG_GRAD_*). */
#define CONFIG_HMI_BG_GRADIENT 1

/* Touch: the evdev node whose name contains this ("gt9xx" vendor driver), or env EHMI_TOUCH_DEV
 * with a /dev/input/eventN path. */
#define LUME_TOUCH_NAME "gt9"

/* Backlight: first entry of /sys/class/backlight unless env EHMI_BACKLIGHT names one. */

/* Settings (NVS keys, machine store) live here. Env EHMI_DATA. */
#define LUME_DATA_DIR "/opt/ehmi/data"

/* Size of the machine store file (the ESP 'mstore' partition, firmware/partitions.csv). */
#define LUME_MSTORE_SIZE (512 * 1024)
