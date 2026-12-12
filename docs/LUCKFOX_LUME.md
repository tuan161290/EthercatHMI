# Luckfox Lume (Allwinner T153) + 9-DSI-TOUCH-B: General App trên Linux

Thư mục `luckfox/` (2026-12-12) chạy **General App** của EthercatHMI trên Luckfox Lume như một chương trình Linux (`ehmi`). Mã nguồn vẫn là `firmware/components` (hmi, ecat, machine, app_core, SOEM) dùng chung với ESP32-P4. `luckfox/` chỉ thêm lớp thay thế cho ESP-IDF/FreeRTOS và phần board.

**Trạng thái (2026-12-12):** mã đã viết xong nhưng **chưa biên dịch lần nào** (chưa chạy trong container SDK) và chưa chạy trên board. Mọi mục ghi "chưa kiểm" bên dưới là việc cần làm.

## 1. Phần cứng

| | | Nguồn |
|---|---|---|
| SoC | Allwinner T153: 4x Cortex-A7 (đến 1,6 GHz) + RISC-V E907 | wiki.luckfox.com/Luckfox-Lume/Introduction; CNX Software 2026-03-27 |
| RAM / flash | 128 MB DDR3 trong chip, SPI NAND 256 MB, khe microSD | như trên |
| Ethernet | 2 cổng GbE (`eth0` có PoE tuỳ chọn, PHY Maxio MAE0621A) | Spotpear "Luckfox Lume LCD Kit A"; CNX |
| Màn hình | **Waveshare 9-DSI-TOUCH-B**: 720x1280 dọc, JD9365, cảm ứng GT9271 (gt9xx), 5 V ≥ 0,94 A | wiki.luckfox.com/Display/9inch-DSI-TOUCH-B; session 2026-12-12 |
| HĐH | Buildroot, kernel 5.10.198 (SDK có `linux-5.10-origin`, `linux-5.10-rt`, `linux-5.10-xenomai`) | image trên board 2026-12-12; SDK `Luckfox_Lume_SDK_260427` |

- Người dùng gọi màn là "9-DSI-TOUCH-A", nhưng Luckfox/Waveshare không có sản phẩm 9" loại A (danh mục wiki.luckfox.com/Display chỉ có 9-DSI-TOUCH-B). Màn đang gắn trên board ngày 2026-12-12 là **9-DSI-TOUCH-B**. Cần xác nhận nhãn trên màn.
- Ảnh hệ thống trên board (bản build ngày 2026-12-12 trên TrueNAS, lưu ở `D:\esp\lume\current\`): logo HOYEON trong U-Boot, fbcon xoay `rotate:3`, rồi `luckfox_lvgl_demo 0 1` (LVGL 8, xoay 90°, G2D) do `/etc/init.d/S71lvgl_launcher` khởi động. `/dev/fb0` là fbdev giả lập của sunxi DRM.
- Đăng nhập: SSH `root` (mặc định `luckfox`, wiki Luckfox-Lume/Login), địa chỉ DHCP trên `eth0` (192.168.249.78 ngày 2026-12-12). UART0 ở chân 8/10 của header, 115200.

## 2. Kiến trúc của bản port

Mọi thứ chạy trong một tiến trình Linux, giống cách chia việc trên ESP32-P4:

| ESP32-P4 | Lume (Linux) | File |
|---|---|---|
| Task FreeRTOS | pthread. "Core 1" (EtherCAT) = CPU `LUME_RT_CPU` (3), "core 0" = các CPU còn lại. Ưu tiên ≥ `CONFIG_SOEM_WORKER_TASK_PRIO` → `SCHED_FIFO` (task `ecat` = 80), thấp hơn → `SCHED_OTHER` | `luckfox/port/freertos_posix.c` |
| Queue, semaphore, mutex | ring buffer + condvar; mutex là pthread mutex có kế thừa ưu tiên | như trên |
| esp_timer | một thread điều phối các callback | `port/esp_timer_posix.c` |
| NVS | mỗi khoá một file `/opt/ehmi/data/nvs/<namespace>/<key>` (ghi file tạm, fsync, rename) | `port/nvs_file.c` |
| Phân vùng `mstore` | file `/opt/ehmi/data/mstore.bin` 512 KB, ghi như NOR flash (chỉ 1→0), fdatasync sau mỗi lần ghi | `port/esp_partition_file.c` |
| EMAC + IP101, esp_eth | SOEM gốc cho Linux (raw socket, EtherType 0x88A4) trên `eth1` | `luckfox/soem/`, `board/board_eth_lume.c` |
| DSI + PPA xoay (`hmi_present.c`) | `/dev/fb0` 32 bpp, 2 trang, CPU xoay và đổi RGB565→XRGB8888, pan khi xong khung hình | `board/board_display_lume.c` |
| esp_lvgl_port | thread LVGL + khoá đệ quy, display và touch cho LVGL | `port/esp_lvgl_port_lume.c` |
| GT911/GT9271 qua I2C | evdev (`/dev/input/eventN`, tên chứa "gt9") | `board/board_display_lume.c` |
| RX8025T | `/dev/rtc0` (RTC của T153, chưa kiểm pin backup) | `board/board_rtc_lume.c` |
| Wi-Fi qua ESP32-C6 | không có Wi-Fi: trang Network hiện cổng LAN `eth0`; NTP bằng `ntpd` của busybox | `net/net_lume.c` |
| Console USB-Serial-JTAG | stdin nếu chạy tay qua SSH; khi chạy nền thì FIFO `/run/ehmi.cmd` (`ehmi-cmd <lệnh>`) | `port/esp_console_lume.c` |
| CPU load từ FreeRTOS | `/proc/stat` (core 0 = trung bình CPU 0-2, core 1 = CPU 3) | `hmi/hmi_lume.c` |

- HMI bố trí ảnh ngang **1280x720** (`BOARD_UI_*`, nhánh `CONFIG_BOARD_LUCKFOX_LUME` trong `firmware/components/board/include/board_lcd_res.h`). Tấm màn 720x1280 dọc được xoay ở bước hiển thị, không phải trong LVGL, nên `hmi_display.c` (cân màu) và lệnh `screenshot` chạy nguyên như trên ESP.
- Hướng xoay mặc định 90° (giống `luckfox_lvgl_demo 0 1`). **Chưa kiểm** chiều nào là đúng và trục cảm ứng: nếu ảnh ngược thì đặt `EHMI_ROTATION=270` trong `/opt/ehmi/ehmi.env`, không cần build lại.
- Xoay bằng CPU: mỗi khung hình chỉ vẽ lại vùng thay đổi (và vùng của khung trước, trang ẩn còn thiếu). Session 2026-12-12 thấy LVGL 8 xoay bằng CPU và chép cả khung 3,6 MB thì giật, còn G2D thì mượt. Nếu CPU không đủ thì bước sau là G2D (`/dev/g2d`, `G2D_ROTATE`, như bản demo dựng ngày 2026-12-12, ghi chú build ở `/mnt/LEXAR/lume-build/backup/lvdemo_g2d_BUILD.txt` trên NAS).
- SOEM: `luckfox/soem/` là `osal/linux` và `oshw/linux` của SOEM upstream, đúng commit trong `firmware/components/soem/SOEM_UPSTREAM.md`. `nicdrv.c` có 4 dòng `LUME-PORT PATCH`: lấy tên cổng từ `soem_esp_attach()` (app_core gọi `ecx_init(&ctx, "eth0")`) và đếm khung. `port/ec_config.c` (bản vá R1EC) và `pdo_layout.c` dùng chung, CMake chép sang thư mục build để không lẫn `oshw.h`/`nicdrv.h` của ESP.

### Thời gian thực

- Máy chỉ chạy **Profile Position** (CLAUDE.md), nên chu kỳ 1 ms trễ một chút vẫn được. Giới hạn cứng là watchdog SM của driver (khoảng 100 ms) và luật 3 lần WKC sai.
- Kernel mặc định (`linux-5.10-origin`) không phải RT. SDK có `linux-5.10-rt`, **chưa build, chưa đo**. Cần đo bằng `ecat_mon` (wake late, RTT, overrun) ở OP với driver thật trước khi quyết định.
- SOEM trên Linux chờ khung bằng vòng lặp `recv(MSG_DONTWAIT)` (bận CPU trong lúc chờ). Với kernel RT, IRQ của `eth1` chạy trong thread ưu tiên 50, thấp hơn task `ecat` (80): nếu IRQ đó nằm trên CPU 3 thì task `ecat` chặn nó. Khi đó phải chuyển IRQ sang CPU khác (`/proc/irq/<n>/smp_affinity`) hoặc nâng ưu tiên thread IRQ. Chưa kiểm.
- `main()` gọi `mlockall()` để chu kỳ không gặp page fault.

## 3. Build (container SDK trên TrueNAS)

Môi trường build có sẵn từ session 2026-12-12 (project WatchButtonInspect):

- TrueNAS SCALE ở 192.168.31.254, dataset `LEXAR/lume-build`, container Docker `lume-build` (ubuntu:22.04, `/work`), SDK ở `/work/Lume-sdk`, ghi chép mọi thay đổi SDK ở `/mnt/LEXAR/lume-build/README.txt`.
- Toolchain: Buildroot của SDK (`arm*-linux-gnueabihf-gcc`). `luckfox/tools/build_in_container.sh` tự tìm, hoặc đặt `LUME_CROSS`.
- LVGL 9.6 lấy từ `firmware/apps/general/managed_components/lvgl__lvgl` (tải về khi build General App bằng ESP-IDF).

Từ PC (PowerShell, ở thư mục repo):

```
luckfox\tools\lume.ps1 build      # đóng gói nguồn -> NAS -> container -> D:\esp\build\ehmi_lume\ehmi
luckfox\tools\lume.ps1 deploy     # chép lên board, cài init script, khởi động lại ehmi
luckfox\tools\lume.ps1 log        # 60 dòng log cuối
luckfox\tools\lume.ps1 cmd topo   # một lệnh console
```

- `-Nas root@192.168.31.254` và `-Board root@<IP board>` đổi được. `ssh`/`scp` là OpenSSH của Windows: dùng khoá trong `~\.ssh`, nếu không có thì hỏi mật khẩu.
- Trong container, tay: `bash /work/ehmi-src/luckfox/tools/build_in_container.sh /work/ehmi-src /work/ehmi-build`.
- Sau khi đổi một tuỳ chọn chung trong `firmware/sdkconfig.defaults`: build lại General App bằng ESP-IDF, rồi `python luckfox/tools/gen_sdkconfig.py` để tạo lại `luckfox/config/sdkconfig.h` (commit file này). Tuỳ chọn riêng của Lume nằm trong `luckfox/config/lume_config.h`.

## 4. Trên board

- Chương trình: `/opt/ehmi/ehmi`; dữ liệu: `/opt/ehmi/data/`; log: `/var/log/ehmi.log` (bản trước: `.1`).
- `/etc/init.d/S90ehmi` khởi động lúc boot: bỏ địa chỉ IP và DHCP trên `eth1`, nhả fbcon, chạy `ehmi` nền. `deploy` tắt `S71lvgl_launcher` (chmod -x) vì demo LVGL cũng vẽ lên `/dev/fb0`. `lume.ps1 deploy -Restore` trả lại như cũ.
- Biến môi trường (đặt trong `/opt/ehmi/ehmi.env`, mỗi dòng `VAR=giá trị`): `EHMI_ECAT_IF` (eth1), `EHMI_RT_CPU` (3), `EHMI_ROTATION` (90), `EHMI_FBDEV` (/dev/fb0), `EHMI_TOUCH_DEV`, `EHMI_BACKLIGHT`, `EHMI_DATA` (/opt/ehmi/data), `EHMI_RTC` (/dev/rtc0).
- Console: `ehmi-cmd <lệnh>` (cùng lệnh như `ecat>` trên ESP: `topo`, `scan`, `axis 1 on`, `sdo 1 6041`, `cpu`, `mem`, `screenshot` ...). Hoặc dừng dịch vụ (`/etc/init.d/S90ehmi stop`) và chạy `/opt/ehmi/ehmi` trong SSH để gõ trực tiếp.
- Nối dây: `eth0` vào mạng LAN (SSH, deploy, NTP), `eth1` vào cổng IN của slave EtherCAT đầu tiên. **Chưa kiểm** cổng RJ45 nào trên board là `eth0`/`eth1`.

## 5. Việc còn lại (theo thứ tự)

1. Build lần đầu trong container, sửa lỗi biên dịch.
2. Chạy trên board không có slave: ảnh, hướng xoay, cảm ứng, đèn nền (`/sys/class/backlight`), FPS (`ehmi-cmd cpu 10`), RAM (`mem`).
3. EtherCAT: `selftest`, rồi bus thật (topology, OP, WKC), đo `ecat_mon` trên kernel thường; nếu jitter lớn thì thử `linux-5.10-rt`.
4. G2D nếu xoay bằng CPU tốn nhiều.
5. Machine store trên UBIFS: thời gian `store test`, mất điện khi đang lưu.
6. Màn khác (4,3/5/7"): một bộ thông số panel trong device tree cho mỗi màn, và `LUME_UI_*`.
