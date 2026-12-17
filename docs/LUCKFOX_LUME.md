# Luckfox Lume (Allwinner T153) + 9-DSI-TOUCH-B: General App trên Linux

Thư mục `luckfox/` (2026-12-12) chạy **General App** của EthercatHMI trên Luckfox Lume như một chương trình Linux (`ehmi`). Mã nguồn vẫn là `firmware/components` (hmi, ecat, machine, app_core, SOEM) dùng chung với ESP32-P4. `luckfox/` chỉ thêm lớp thay thế cho ESP-IDF/FreeRTOS và phần board.

**Trạng thái (2026-12-13):** build sạch trong container (0 cảnh báo) và chạy trên board của người dùng. Từ 2026-12-13 ehmi là chương trình duy nhất trên màn hình: demo LVGL của Luckfox đã bị xoá, `S90ehmi` chạy ehmi lúc boot:
- HMI lên sau 0,8 s.
- Hướng xoay 270° và cảm ứng đúng: người dùng tự bấm qua Settings, Display, Network, System info; kéo thanh trượt màu được.
- CPU core0 1–8 %, LVGL 1–5 khung/s khi chạm.
- RAM: 36 MB trống trên 79 MB, `ehmi` chiếm khoảng 6,4 MB (đỉnh 8 MB), 10 thread.
- EtherCAT với một slave thật (CL3B-EC507 trên `eth1`, 2026-12-13): Scan → Accept trên HMI, remap PDO, OP với WKC 3/3. Số đo ở mục 5, "SOEM trong Linux và trên E907 với cùng một slave". Servo chưa bật, chưa chạy trục.

Chưa kiểm: đèn nền, chạy trục, SDO từ Settings › Servo. Các mục ghi "chưa kiểm" bên dưới vẫn là việc cần làm.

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
| Wi-Fi qua ESP32-C6 | không có Wi-Fi: Settings › Network hiện thẻ LAN (cổng, cáp và tốc độ, IPv4/prefix, gateway, DNS, MAC; chỉ đọc, do Linux cấu hình; `net_lan_info()`), cổng `eth0` hoặc `EHMI_LAN_IF`. Giờ Internet: xem dưới | `net/net_lume.c` |
| Console USB-Serial-JTAG | stdin nếu chạy tay qua SSH; khi chạy nền thì FIFO `/run/ehmi.cmd` (`ehmi-cmd <lệnh>`) | `port/esp_console_lume.c` |
| CPU load từ FreeRTOS | `/proc/stat` (core 0 = trung bình CPU 0-2, core 1 = CPU 3) | `hmi/hmi_lume.c` |

- HMI bố trí ảnh ngang **1280x720** (`BOARD_UI_*`, nhánh `CONFIG_BOARD_LUCKFOX_LUME` trong `firmware/components/board/include/board_lcd_res.h`). Tấm màn 720x1280 dọc được xoay ở bước hiển thị, không phải trong LVGL, nên `hmi_display.c` (cân màu) và lệnh `screenshot` chạy nguyên như trên ESP.
- Giờ Internet: `ehmi` tự gửi một gói SNTP (UDP, cổng nguồn ngẫu nhiên) tới server nhập trên HMI. Đồng bộ được thì ghi giờ vào RTC; hỏng thì thử lại sau 1 phút, được thì sau 1 giờ.
  - Lý do: image gốc chạy sẵn `ntpd` của ntp.org (`/etc/init.d/S49ntp`, server trong `/etc/ntp.conf`). Daemon này giữ UDP 123 nên không chạy được `ntpd` thứ hai (lỗi "ntpd failed (1)" của bản đầu). Kernel cũng giữ cờ `STA_UNSYNC` hơn 10 phút dù server vẫn trả lời, nên không dựa vào cờ đó được.
  - Khi daemon đang chạy, `ehmi` chỉ chỉnh đồng hồ nếu lệch quá 1 s; phần lệch nhỏ hơn để daemon tự điều chỉnh dần.
  - Trên board (2026-12-13): lệch -16 ms, RTC từ 1970 thành đúng giờ (`hwclock -r`).
- Vẽ 32 bit (2026-12-13, người dùng): LVGL vẽ XRGB8888, đúng định dạng của `/dev/fb0` (R16 G8 B0), nên bản sao ảnh chép thẳng vào fb, không đổi màu. Nhờ đó nền là gradient mà không cần dithering (`CONFIG_HMI_BG_GRADIENT` trong `lume_config.h`). Bản đầu là gradient chéo 3 màu của LVGL; cùng ngày người dùng gửi một ảnh mesh gradient (trắng góc trên trái, hồng, tím nhạt, xanh da trời phía dưới) và muốn nền giống thế: `hmi_background.c` giữ lưới 17x13 màu lấy mẫu từ ảnh đó (mỗi điểm là trung bình 5x5 mẫu; ảnh 3:2 kéo giãn thành 16:9, không cắt) và lúc khởi động nội suy Catmull-Rom thành ảnh 1280x720 XRGB8888 (3,7 MB) làm `bg_image` của màn hình. Thẻ trắng 50 % để nền lộ qua (80 % trên nền sáng này vẫn trông như đặc); hộp thoại và danh sách thả xuống vẫn đặc. Cân màu dùng bảng 256 mức mỗi kênh; `screenshot` gửi `xrgb8888` (`tools/screenshot.py` đọc được); simulator Lume cũng vẽ 32 bit. `bench` trên board: vẽ lại cả trang 110–137 ms với thẻ đặc, 127–177 ms với gradient LVGL và thẻ 80 % (lượt đầu, gồm cả lần vẽ chữ đầu tiên), 77–110 ms với ảnh nền mesh và thẻ 50 % (lượt 2; vẽ ảnh chỉ là chép, rẻ hơn gradient tính từng điểm); màn hình đứng yên vẫn 0 khung/s. Nếu cần nhanh hơn nữa: G2D. Từ 2026-12-14 không còn ảnh 3,7 MB: `hmi_background.c` nội suy lưới thành lưới mịn 16 px một điểm (25 KB) và bottom layer của LVGL tô từng dải từ đó (`docs/BOARD_WAVESHARE.md` 8). Trên Lume mới kiểm bằng simulator; chưa chạy `bench` trên board (lúc đó board không trả lời ping).
- Thanh tiêu đề (2026-12-13): mục "CPU 0 1 2 %" (tải các nhân A7 của Linux và HMI, đọc từ `/proc/stat` mỗi 250 ms), mục riêng "EtherCAT CPU 3 n %" cho nhân giữ cho EtherCAT, và mục "E907 running / crashed" (chỉ hiện khi E907 chạy hoặc crash). Từ 2026-12-13 các mục trạng thái là chữ thường với chấm màu, không còn nền viên thuốc; mỗi số % nằm trong ô rộng 3 chữ số, căn phải, nên số đổi từ 9 lên 100 không làm xê dịch thanh tiêu đề (người dùng). Trước đó: chip "CPU 0 · 1 · 2 · 3 %" và chip "E907 running / off / crashed" (đọc `/sys/class/remoteproc/remoteprocN/state` của `e907_rproc`). Console `cpu` cũng in đủ 4 nhân và trạng thái E907. Đã thử trên board: bật E907 thì chip hiện running, tắt thì off.
- Hướng xoay mặc định 270° (2026-12-13): 90° (giống `luckfox_lvgl_demo 0 1`) cho ảnh ngược 180° trên board của người dùng; 270° khớp với `fbcon=rotate:3` của kernel. Cảm ứng xoay theo cùng giá trị. Đổi không cần build lại bằng `EHMI_ROTATION` trong `/opt/ehmi/ehmi.env`.
- Đo bằng khung ảnh (dự án PhotoFrame, 2026-12-17, `docs/PHOTOFRAME.md` 4.1 bên đó):
  - fbdev của sunxi DRM **không có `FBIO_WAITFORVSYNC`** (lệnh gọi trong `lume_present_frame()` trả lỗi). `FBIOPAN_DISPLAY` tự chờ kỳ làm tươi: 15 ms trung bình, tối đa 22 ms.
  - CMA: tổng 24 MB, trống 16 KB (`/proc/meminfo`, lúc khung ảnh chạy). Dùng G2D thì phải có chỗ trong CMA trước.
  - RAM Linux thấy: 79 MB.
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

- **Từ 2026-12-17, NAS không nhận khoá `id_ed25519_truenas` cho `root` nữa** (có lẽ mất khi NAS khởi động lại: khoá thêm tay vào `/root/.ssh/authorized_keys` thì TrueNAS dựng lại; muốn giữ phải thêm qua Credentials › Users › root). User `tuan` đăng nhập được bằng mật khẩu nhưng không có quyền Docker hay sudo, nên `lume.ps1 build` (cần `docker exec`) chưa chạy được. Dự án PhotoFrame build ngay trên máy NAS bằng trình biên dịch của SDK, không cần Docker (`PhotoFrame\tools\build_lume.sh`).
- `-Nas root@192.168.31.254` và `-Board root@<IP board>` đổi được. `ssh`/`scp` là OpenSSH của Windows: dùng khoá trong `~\.ssh`, nếu không có thì hỏi mật khẩu.
- Trong container, tay: `bash /work/ehmi-src/luckfox/tools/build_in_container.sh /work/ehmi-src /work/ehmi-build`.
- Sau khi đổi một tuỳ chọn chung trong `firmware/sdkconfig.defaults`: build lại General App bằng ESP-IDF, rồi `python luckfox/tools/gen_sdkconfig.py` để tạo lại `luckfox/config/sdkconfig.h` (commit file này). Tuỳ chọn riêng của Lume nằm trong `luckfox/config/lume_config.h`.

## 4. Trên board

- Chương trình: `/opt/ehmi/ehmi`; dữ liệu: `/opt/ehmi/data/`; log: `/var/log/ehmi.log` (bản trước: `.1`).
- `/etc/init.d/S90ehmi` khởi động lúc boot: bỏ địa chỉ IP và DHCP trên cổng EtherCAT (`EHMI_ECAT_IF`), nhả fbcon, chạy `ehmi` nền. Ehmi thoát hay crash thì sau 2 s được chạy lại (vòng lặp shell; `S90ehmi stop` dừng vòng lặp trước rồi mới dừng ehmi). Đã thử trên board: `kill -9` → chạy lại; reboot → chỉ có ehmi, HMI lên sau khoảng 1 s kể từ khi ehmi chạy.
- Khung ảnh (dự án riêng `D:\Projects\PhotoFrame`, 2026-12-17) có thể dùng màn hình thay cho ehmi, mỗi lúc một chương trình.
  - `/etc/lume-app` chứa `ehmi` hoặc `pframe`; không có file thì là `ehmi`. `S90ehmi` chỉ chạy ehmi khi file chọn `ehmi`.
  - `lume-app pframe` / `lume-app ehmi` (cài bởi `PhotoFrame\tools\pframe.ps1 deploy`) chuyển qua lại ngay. Chuyển sang khung ảnh là dừng ehmi, tức dừng luôn bus EtherCAT.
  - Đã chạy trên board ngày 2026-12-17: `lume-app pframe` dừng ehmi và chạy khung ảnh; `S90ehmi` mới (có đoạn kiểm `/etc/lume-app`) đã chép lên board. **Board của người dùng đang ở chế độ khung ảnh**; `lume-app ehmi` để quay lại HMI.
- Chỉ ehmi vẽ lên `/dev/fb0`: `deploy` **xoá** demo LVGL của Luckfox (`/usr/bin/luckfox_lvgl_demo`, `/etc/init.d/S71lvgl_launcher`). Trên board của người dùng đã xoá ngày 2026-12-13 theo yêu cầu. Bản sao ở `D:\esp\backup\lume\luckfox_lvgl_demo_2026-12-13.tgz` (tar có đường dẫn, md5 của chương trình 563a1b2e…); muốn lấy lại thì `tar xzf ... -C /` rồi reboot. `S70launcher` (Qt `Launcher`) không làm gì vì board không có `/usr/bin/Launcher`. `lume.ps1 deploy -Restore` chỉ gỡ `S90ehmi`.
- Biến môi trường (đặt trong `/opt/ehmi/ehmi.env`, mỗi dòng `VAR=giá trị`): `EHMI_ECAT_IF` (eth1), `EHMI_LAN_IF` (eth0), `EHMI_RT_CPU` (3), `EHMI_ROTATION` (270), `EHMI_FBDEV` (/dev/fb0), `EHMI_TOUCH_DEV`, `EHMI_BACKLIGHT`, `EHMI_DATA` (/opt/ehmi/data), `EHMI_RTC` (/dev/rtc0).
- Console: `ehmi-cmd <lệnh>` (cùng lệnh như `ecat>` trên ESP: `topo`, `scan`, `axis 1 on`, `sdo 1 6041`, `cpu`, `mem`, `screenshot` ...). Hoặc dừng dịch vụ (`/etc/init.d/S90ehmi stop`) và chạy `/opt/ehmi/ehmi` trong SSH để gõ trực tiếp.
- Nối dây: `eth0` vào mạng LAN (SSH, deploy, NTP), `eth1` vào cổng IN của slave EtherCAT đầu tiên. **Chưa kiểm** cổng RJ45 nào trên board là `eth0`/`eth1`.
- Dây trên board của người dùng: đã đổi đúng ngày 2026-12-13. LAN/SSH ở `eth0` (DHCP từ PC, 192.168.249.79), `eth1` để cho EtherCAT. `ehmi.env` không còn dòng đổi cổng nào (trước đó cáp PC cắm ở `eth1`, nên đã tạm đặt `EHMI_ECAT_IF=eth0`, `EHMI_LAN_IF=eth1`). **Đừng** đặt `EHMI_ECAT_IF` là cổng SSH: lúc khởi động `S90ehmi` sẽ xoá IP của cổng EtherCAT.
- Thay chương trình: chép vào `/opt/ehmi/ehmi`, rồi `/etc/init.d/S90ehmi restart`.
- Chụp màn hình: `echo screenshot > /run/ehmi.cmd`, lấy phần log mới của `/var/log/ehmi.log` về PC thành file, rồi `python firmware/tools/screenshot.py <file> out.png`.

### Simulator

`FW_BUILD=<repo>/luckfox SIM_BUILD=<ổ>:/esp/build/hmi_sim_lume python firmware/tools/hmi_sim/sim_build.py run [trang ...]` dịch HMI với `luckfox/config/sdkconfig.h`, nên ra khung 1280x720 với các nhánh `CONFIG_BOARD_LUCKFOX_LUME` (thẻ LAN, System info của Linux). Dùng thư mục build riêng để không lẫn với bản ESP.

## 5. EtherCAT trên nhân thời gian thực E907 (AMP)

Người dùng muốn vòng EtherCAT chạy trên nhân RISC-V E907 (FreeRTOS) của T153, còn Linux trên A7 giữ HMI (2026-12-12). Bước 1, thử xem có làm được không, **đã chạy được trên board ngày 2026-12-12**: `luckfox/e907/`.

### SDK có sẵn gì (đọc trong container `lume-build`)

- Driver GMAC cho E907: `rtos/lichee/hal_v2/hal/source/ethernet/dwmac` (`hal_dwmac_send()` / `hal_dwmac_recv()`, polling, không cần lwIP). Cấu hình `t153_e907_demo` đã bật `DRIVERS_V2_ETH_DWMAC`.
- Ví dụ `hal_v2/hal/examples/ethernet/platform_config/sun8iw22_board_init.c` viết cho board EVB của Allwinner (PHY RTL8211F ở địa chỉ 1, reset PK7), không đúng với Lume.
- Lume (`device/config/chips/t153/configs/luckfox_lume/linux-5.10-origin/board.dts`):
  - GMAC1 = `eth1` = 4510000.ethernet: RGMII, chân PG0–13, tx-delay 10, rx-delay 8, PHY Maxio 7b74.4412 ở địa chỉ 2, reset PC8.
  - GMAC0 = `eth0`: PHY địa chỉ 1, reset PC11.
  - **Cả hai PHY nằm trên `mdio0`, bus MDIO của GMAC0.** Vì vậy MDIO thuộc về Linux. Từ Linux đọc/ghi PHY 2 bằng `phytool read eth0/2/<reg>`.
- Kernel có AW remoteproc, `rpmsg_ctrl` và PREEMPT. Kernel **không có** `/dev/mem`, RPBUF, rpmsg char hay UIO, nên Linux và E907 nói chuyện qua RPMsg: `echo <tên> > /sys/class/rpmsg/rpmsg_ctrl-e907_rproc@1a00000/open` tạo `/dev/rpmsgN`.
- **E907 không có RAM hay flash riêng.** Nó nằm trong cùng chip T153 và dùng chung DDR 128 MB với các nhân A7:
  - Device tree của Lume giữ cho nó khoảng 6,3 MB DDR: `e907_dram@421c5000` 3 MB, `e907_mem_fw@46000000` 2 MB, `e907_rpbuf` 0,5 MB, vdev/vring khoảng 0,8 MB. Đọc trong `/proc/device-tree/reserved-memory` trên board, 2026-12-13.
  - Ngoài DDR chỉ có SRAM trong chip: device tree có `riscvsram0@40000` (0x2C000 byte, khoảng 176 KB). Datasheet T153 v0.91 mục 3.2.2 chỉ ghi "160 KB SRAMC, mainly used for boot0, hibernation and wakeup". **Chưa kiểm** hai con số này có nói về cùng một vùng không.
  - Firmware nằm trên SPI NAND chung: volume UBI `riscv0` của image gốc, hoặc file trong `/lib/firmware`. Remoteproc của Linux (hay U-Boot) nạp nó vào DDR rồi mới chạy E907.
  - Hệ quả: Linux không chen được vào chương trình của E907. Nhưng E907 vẫn tranh bus DDR với các nhân A7; đo khi A7 đầy tải vẫn chỉ lệch ±3 µs. Linux reboot hay dừng remoteproc thì E907 cũng dừng.
- Vùng nhớ không cache của E907 chỉ có 100 KB, và các ví dụ ethernet của SDK đã chiếm khoảng 98 KB. Project của mình tắt `HAL_TEST_ETHERNET` và dùng 38 KB.

### Firmware thử (`luckfox/e907/src/ehmi_e907.c`)

- Project `t153_e907_ehmi` là bản chép của `t153_e907/demo`, cộng file của mình. `install_sdk.sh` chép vào SDK; project demo không bị sửa. Ngoài ra có thêm một mục trong `projects/Kconfig` và một dòng trong `projects/t153_e907/Makefile`.
- Build trong container:
  - `bash install_sdk.sh <luckfox/e907> <firmware/components/soem> build`, chạy với user `build`;
  - kết quả ở `rtos/lichee/rtos/build/t153_e907_ehmi/img/rt_system.elf`, chép lên board thành `/lib/firmware/ehmi_e907.elf`.
- Endpoint RPMsg `ehmi` nhận các lệnh: `info`, `scan`, `brd`, `stats` (SOEM, bước 2), `regs`, `phy on|off`, `init`, `speed 100|1000`, `mlb on|off`, `txclk 0|1|2`, `run [chu kỳ]`, `stop`, `down`.
- `run N`: mỗi 1 ms (`vTaskDelayUntil`, tick 1000 Hz) gửi một khung BRD 0x0130, chờ khung về, rồi đo RTT và chu kỳ bằng bộ đếm 24 MHz.
- Linux vẫn giữ clock, chân và PHY của GMAC1. E907 chỉ dùng thanh ghi MAC/MTL/DMA.
  - `echo on > /sys/bus/platform/devices/4510000.ethernet/power/control` giữ clock bus khi `ip link set eth1 down`; nếu không, runtime PM của stmmac tắt nó.
  - Khi ifdown, `phy_detach()` của Linux giữ PHY 2 trong reset (PC8). Lệnh `phy on` của E907 nhả reset ra.
- **Ở 100 Mbit/s phải dùng clock TX nội** (`HAL_DWMAC_TX_CLK_RGMII_INT`). Clock ngoài, như Linux dùng ở 1 Gbit/s, không cho khung nào quay về.

### Kết quả 2026-12-12 (`test_loopback.sh`, PHY 2 loopback 100 full, không có slave)

| | Không tải | 4 nhân A7 chạy `dd` (load 3) |
|---|---|---|
| Khung về | 2000/2000 | 40000/40000 (sau giai đoạn ổn định) |
| RTT min / tb / max | 10,9 / 11,6 / 14,0 µs | 12,4 / 16,1 / 19,5 µs |
| Chu kỳ 1 ms | 998,8–1001,5 µs | 998,1–1003,0 µs |

- Khoảng 0,9 s đầu sau khi khởi tạo GMAC thì mất khung (chu kỳ 0–894). Bộ đếm RX của chính MAC cũng thiếu đúng số đó, nên khung mất trên đường RGMII/PHY, không phải do phần mềm. Firmware thật phải chờ link ổn định trước khi quét bus.
- Tải trên Linux chỉ làm RTT tăng khoảng 4 µs (tranh DRAM) và chu kỳ lệch thêm khoảng 1,5 µs.

### Bước 2: SOEM trên E907 (2026-12-13)

- `luckfox/e907/soem/`:
  - `oshw_e907.c`: GMAC1 qua `hal_dwmac`, chuyển từ firmware bước 1 sang. Cài đặt `oshw.h` của port dùng chung, nên `nicdrv.c`, `ec_config.c` (bản vá) và `pdo_layout.c` của `firmware/components/soem/port` chạy nguyên, cùng lõi SOEM gốc không sửa.
  - `osal_e907.c`: thời gian lấy từ bộ đếm 24 MHz (đổi sang µs không tràn); ngủ dưới 2 tick thì quay vòng chờ.
  - `sdkconfig.h`, `esp_err.h`, `esp_eth_driver.h`: thay thế tối thiểu cho các header ESP mà port dùng chung cần tới.
  - `Makefile`: Kbuild của SDK; `install_sdk.sh` chép tất cả vào `src/soem/` của project.
- Bẫy:
  - `hal_dwmac_recv()` với timeout 0 là **chờ mãi** (`hal_dwmac.c:889`), nên đọc không chặn phải truyền 1 µs.
  - SDK có `osal_timer_start()` riêng (`drivers/hal_v2/include/osal/hal_timer.h`), khác kiểu với hàm của SOEM. `osal_defs.h` của E907 đổi tên hàm của SOEM thành `soem_osal_timer_start`. File nào include cả SOEM lẫn OpenAMP/OSAL của SDK sẽ không biên dịch được, nên lệnh SOEM nằm riêng ở `src/ehmi_soem.c`.
- Kết quả trên board, không có slave (`test_loopback.sh "bmcr 0x6100" ... "brd" "scan" "stats"`):
  - không cáp: `brd` không có khung về; `scan` = -1 sau 39 ms;
  - PHY loopback 100 full: `brd` wkc 0 ("frame back, no slave") khứ hồi 37–40 µs tính cả phần xử lý của SOEM; `scan` = 0 slave; gửi 8 nhận 8;
  - bài `run 2000` của bước 1 vẫn đạt: 2000/2000, RTT 10,8–14,2 µs, chu kỳ 999,6–1001,3 µs.
- Bộ nhớ: `.text` 213 KB, `.bss` 68 KB (context SOEM 54 KB), nằm trong `e907_dram`.

### SOEM trong Linux và trên E907 với cùng một slave (2026-12-13)

Một CL3B-EC507 trên `eth1`, servo tắt. "Tải" = 4 × `dd` cộng một vòng `ls -R /usr` (load 3–4) trong 60 s (Linux) hoặc 10 s (E907).

| | `ehmi` trong Linux (`ecat` `SCHED_FIFO` trên CPU 3) | E907 (`run 10000`) |
|---|---|---|
| Lên bus | Accept → OP 50 ms, WKC 3/3 | `scan` 6 ms, slave ở PRE-OP |
| RTT không tải | min 136, tb 140, max 170–320 µs | (loopback) 10,9–14,0 µs |
| RTT có tải | tb 200, max 1087 µs | 12,9 / 15,4 / 19,6 µs |
| Thức dậy trễ / chu kỳ | không tải ≤ 54 µs; có tải ≤ 210 µs | chu kỳ 998,96–1001,83 µs |
| WKC sai / trễ chu kỳ | 0 / 2 trong 60000 chu kỳ | 0 / 0, 10000/10000 khung |

- Với Profile Position, giới hạn cứng là watchdog SM của driver (khoảng 100 ms) và 3 chu kỳ WKC sai liên tiếp; Linux vẫn cách xa cả hai. E907 chỉ cần khi cần jitter µs (CSP/DC) hoặc muốn bus giữ OP khi `ehmi` khởi động lại.
- Ngắt `eth1` mặc định ở CPU 0. Chuyển sang CPU 3 (`echo 8 > /proc/irq/58/smp_affinity`) chỉ giảm RTT max có tải từ 1087 xuống 722 µs; RTT không tải vẫn khoảng 140 µs (đường đi của stmmac và raw socket). Từ 2026-12-13 `S90ehmi` giữ hẳn CPU 3 cho EtherCAT (mục "Nhân A7 riêng" bên dưới).
- Trên E907: `scan` chạy ngay sau `phy on` thì trả -1, vì link với slave cần khoảng 3 s sau khi PHY ra khỏi reset (`test_loopback.sh "wait 4" "scan" ...`). Firmware thật phải chờ link trước khi quét.
- **Lỗi đã sửa (2026-12-13):** trong Linux, vòng `ecat` chạy khoảng 6400 chu kỳ/s thay vì 1000 và "wake late" in ra số âm. `app_core.c` tính hạn theo `esp_timer_get_time()` (tính từ lúc `ehmi` chạy), còn `osal_monotonic_sleep()` của SOEM Linux ngủ tới hạn tuyệt đối của `CLOCK_MONOTONIC` (tính từ lúc boot), nên hạn luôn ở quá khứ. `luckfox/soem/osal.c` giờ dùng mốc của `esp_timer` như port ESP (`esp_timer_epoch_us()`, LUME-PORT PATCH).
- Mỗi lần master dừng khi bus ở OP, driver báo 0x821B; `ehmi` tự xoá khi đứng yên (khoảng 10 s), như trên ESP.

### Bước 3: master EtherCAT trên E907 (2026-12-13)

Người dùng chốt (2026-12-13): 4 nhân A7 chạy Linux và HMI, E907 lo toàn bộ EtherCAT, dù SOEM trong Linux đã đủ cho PP. Khi `ehmi` hay Linux chết hoặc khởi động lại (mất nhịp tim), E907 **giữ bus ở OP và quick stop mọi trục** (cách A của người dùng), không thả bus.

- Logic bus tách khỏi `app_core.c` thành `firmware/components/ecat/ecat_master.c` (scan → so topology → OP, vòng chu kỳ, giám sát slave, thống kê, xem topology). Phần riêng của mỗi nền tảng đi qua `ecat_master_port_t`: bật mạng, trạng thái link, căn hạn chu kỳ, nhận trạng thái. ESP và Lume (Linux) dùng `app_core.c` như trước; đã build cả hai, Lume vẫn lên OP với CL3B.
- E907 build nguyên `components/ecat` (trừ kho topology NVS), cộng:
  - `luckfox/e907/esp/`: header thay thế ESP-IDF (`esp_log.h`, `esp_err.h`, `esp_timer.h`, `freertos/*.h`, `sdkconfig.h` …);
  - `luckfox/e907/master/`: `ehmi_master.c` (port: nhả reset PHY, bật GMAC1, chờ link), `e907_esp.c` (log vào vòng đệm, một task ưu tiên thấp nhất gửi lên Linux, nên task chu kỳ không bao giờ chờ RPMsg), `ecat_topology_store_e907.c` (topology trong RAM; bước 4 do Linux giữ).
- Link: E907 không có MDIO, nên đọc trạng thái RGMII in-band của MAC (`GMAC_PHYIF_CONTROL_STATUS` 0xF8): 0 khi chưa có link, `0x000b0000` khi link 100 full với slave. Thanh ghi giữ giá trị cũ khi PHY bị giữ reset; rút cáp **chưa thử**.
- Ngủ trong chu kỳ: E907 có tick 1 ms; timer RISC-V ở 0x01a08000 thì timer 0 đang được Linux dùng làm clocksource, nên không dùng timer phần cứng. Hạn của mỗi chu kỳ được đặt ngay sau một tick (`e907_align_deadline()`): task chu kỳ ngủ bằng `vTaskDelay` tới tick đó rồi chỉ quay vòng khoảng 50 µs. Pha của tick học từ lần thức dậy nhanh nhất trong 256 lần. **Tick chạy lệch bộ đếm khoảng 30 ppm** (hạn tính theo bộ đếm trôi qua tick 30 µs mỗi giây), nên hạn được căn lại mỗi chu kỳ và chu kỳ đi theo tick.
- Lệnh trên endpoint: `master`, rồi `topo`, `scan`, `accept`, `recheck`, `forget yes`, `stop`, `selftest`, `status`.
- Kết quả với CL3B-EC507, 4 nhân A7 chạy tải nặng (`LOAD=1 test_loopback.sh "master" "wait 8" "accept" "wait 30" "status" "stop"`): scan, Accept, remap PDO, OP; 30 s với WKC 3/3, 0 lỗi WKC, 0 trễ chu kỳ, RTT 36–63 µs, đúng 1000 chu kỳ/s; `selftest` đạt (23 mục); `stop` rời OP. "Wake late max" là 225 µs mỗi giây, đều đặn: nghi do gửi dòng log qua RPMsg (**chưa kiểm**).

### Nhân A7 riêng cho EtherCAT thay cho E907 (2026-12-13)

Người dùng đổi ý (2026-12-13): EtherCAT chạy trên một nhân A7 riêng (CPU 3) thay vì E907; mã E907 (bước 3) vẫn ở trong repo để dự phòng.

- `S90ehmi` (hàm `isolate()`) làm lúc khởi động, không cần reboot hay sửa bootargs: mọi IRQ, mặc định IRQ mới và workqueue unbound về CPU 0-2 (mask 7); IRQ của cổng EtherCAT (`eth1`, IRQ 58) về CPU 3; mọi task đang chạy `taskset` về CPU 0-2 (task mở sau đó kế thừa từ init); `ethtool -C eth1 rx-usecs 180`. ehmi tự gắn thread `ecat` vào CPU 3 (`EHMI_RT_CPU`, mặc định 3), các thread khác vào CPU 0-2. `EHMI_ISOLATE=0` trong `ehmi.env` thì bỏ qua. Đã thử sau reboot: mask 7, IRQ 58 ở CPU 3, rx-usecs 170, trên CPU 3 chỉ còn `ecat` và các kthread riêng của nhân đó.
- `rx-usecs`: stmmac giữ khung nhận tới `rx-usecs` rồi mới ngắt (mặc định khoảng 1,7 ms, nên RTT không dưới khoảng 141 µs). Dưới khoảng 170 thì driver từ chối (EINVAL); 180 được đặt thành 170. Với 170–200 RTT min khoảng 62 µs.
- Đo với CL3B-EC507, 1 ms, tải như bảng trên, 60 s:

| | CPU 3 gắn, không cô lập | cô lập | cô lập + rx-usecs 170 |
|---|---|---|---|
| RTT max | 1087 µs | 644 µs | 510 µs |
| Thức dậy trễ max | 210 µs | 187 µs | 170 µs |
| WKC sai / trễ chu kỳ | 0 / 2 | 0 / 0 | 0 / 0 |

- Sau reboot với `S90ehmi` mới, không tải: RTT 61–180 µs, thức dậy trễ ≤ 62 µs, 0 lỗi.
- **Lỗi tìm thấy (2026-12-13, chưa sửa):** ehmi crash (SIGSEGV, thread `ecat_chk`) khi slave mất rồi trở lại. Tái hiện được: `ip link set eth1 down; ip link set eth1 up` lúc đang OP → "slave 1 lost" → "found" → crash vài giây sau. Core dump: `ecx_FPRD()` chép mailbox vào con trỏ NULL, gọi từ `ecx_mbxreceive()`. Đó là lỗi của SOEM upstream: khi slave trả mailbox error hay CoE Emergency (driver báo lỗi 0x821B sau khi mất link) giữa lúc `ecx_reconfig_slave()` gửi SDO của hook PO2SO, vòng thử lại đọc mailbox tiếp vào `mbxin` đã trả về pool (NULL). Upstream đã sửa ở commit 3ef94cf2 "fix(mbx): prevent NULL pointer dereference in retry loop" (2026-10-14), cùng 30 sửa lỗi khác (mailbox, CoE, SII, config, nicdrv; có 2 CVE). Cần cập nhật `components/soem/SOEM/` lên upstream mới (đang chờ người dùng đồng ý, vì thư mục đó không được sửa tay). Lần boot đầu tiên sau khi cài `S90ehmi` mới cũng mất slave khoảng 1 s sau OP rồi crash như vậy; nguyên nhân mất slave lúc boot chưa rõ (`eth1` không báo mất link). Vòng lặp của `S90ehmi` chạy lại ehmi sau 2 s và bus lên OP lại.

### Bước tiếp theo

1. ~~Thử với slave thật~~, ~~vòng PDO 1 ms trên E907 tới OP~~ (2026-12-13, xem trên).
2. Giao thức RPMsg nhị phân: E907 gửi trạng thái trục, ảnh IO, xem topology và trạng thái bus; Linux gửi lệnh trục, force IO, việc SDO, Scan/Accept/Re-check, nhịp tim và topology đã lưu. Mất nhịp tim thì quick stop, giữ OP.
3. Phía Linux: thay các lệnh gọi ecat bằng proxy qua RPMsg (snapshot trạng thái khoảng 50 Hz, lệnh từ HMI).
4. Giao GMAC1 hẳn cho E907: tắt `gmac1` trong device tree của Linux. Khi đó E907 tự bật clock, chân và reset PHY. PHY tự đàm phán 100 full với slave nên không cần MDIO.

## 6. Việc còn lại (theo thứ tự)

1. ~~Build lần đầu~~, ~~ảnh, hướng xoay, cảm ứng, RAM~~ (2026-12-13). Còn: đèn nền (`/sys/class/backlight`, Settings › Display), FPS khi cuộn (`ehmi-cmd cpu 10`). ~~Cài `S90ehmi`, xoá demo~~ (2026-12-13).
2. EtherCAT: ~~bus thật (topology, OP, WKC), đo `ecat_mon` trên kernel thường~~ (2026-12-13, mục 5). Còn: servo on, jog, PP, homing, SDO từ Settings › Servo; `selftest`.
3. G2D nếu xoay bằng CPU tốn nhiều.
4. Machine store trên UBIFS: thời gian `store test`, mất điện khi đang lưu.
5. Màn khác (4,3/5/7"): một bộ thông số panel trong device tree cho mỗi màn, và `LUME_UI_*`.
