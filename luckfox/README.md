# luckfox/: General App trên Luckfox Lume (Allwinner T153, Linux)

Tài liệu: [docs/LUCKFOX_LUME.md](../docs/LUCKFOX_LUME.md).

| Thư mục | Nội dung |
|---|---|
| `apps/general/` | `main()`: gọi `app_core_start()` như `firmware/apps/general` |
| `port/` | ESP-IDF và FreeRTOS trên Linux (pthread, file, /proc): header trong `port/include` |
| `board/` | framebuffer + xoay + cảm ứng evdev, Ethernet (`eth1`), RTC |
| `soem/` | SOEM `osal/linux` và `oshw/linux` của upstream (vá 4 dòng `LUME-PORT PATCH`) |
| `net/` | `net.h` cho Lume: LAN `eth0` + NTP |
| `hmi/` | `hmi_cpu`/`hmi_present_front` cho Linux |
| `config/` | `sdkconfig.h` (sinh bởi `tools/gen_sdkconfig.py`), `lume_config.h` |
| `rootfs/` | `S90ehmi` (init script), `ehmi-cmd` |
| `tools/` | `lume.ps1` (build trên NAS, deploy), `build_in_container.sh`, `gen_sdkconfig.py` |
