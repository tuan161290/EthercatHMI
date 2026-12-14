# Board Waveshare ESP32-P4-Module-DEV-KIT + màn 10.1-DSI-TOUCH-A

Board thứ hai của firmware (người dùng chọn ngày 2026-12-12), chạy song song với board Guition JC1060 (`docs/BOARD.md`). Cùng một mã nguồn; board được chọn lúc build.

**Đã chạy trên board của người dùng ngày 2026-12-12** (MAC e8:f6:0a:eb:38:f1). Kết quả ở mục 6. Những mục còn ghi "chưa xác minh" vẫn cần kiểm tra.

## 1. Nguồn

| Ký hiệu | Tài liệu |
|---|---|
| WS-DOC | https://docs.waveshare.com/ESP32-P4-Module-DEV-KIT (bảng chân, đọc 2026-12-12) |
| WS-SCH | https://files.waveshare.com/wiki/ESP32-P4-Module-DEV-KIT/ESP32-P4-Module-DEV-KIT.pdf (chỉ trích được chữ bằng `pdftotext`, không xem được hình) |
| WS-PANEL | https://www.waveshare.com/10.1-dsi-touch-a.htm và https://www.waveshare.com/wiki/10.1-DSI-TOUCH-A |
| WS-JD | waveshareteam/Waveshare-ESP32-components, `display/lcd/esp_lcd_jd9365` v2.0.0 (Apache-2.0) |
| WS-BSP | cùng repo, `bsp/esp32_p4_nano` (`esp32_p4_nano.c`, `Kconfig`, `include/bsp/esp32_p4_nano.h`) |

SKU 30560 = ESP32-P4-Module-DEV-KIT (trang sản phẩm). Màn hình mua riêng.

## 2. So với board Guition

| Phần | Guition JC1060 | Waveshare DEV-KIT | Nguồn |
|---|---|---|---|
| Ethernet (RMII) | MDC 31, MDIO 52, RST 51, REF_CLK 50, TXD 34/35, TX_EN 49, RXD 29/30, CRS_DV 28 | **giống hệt** | WS-DOC |
| PHY | IP101GR | tên chân trong sơ đồ (LEDMOD/CRS, INTR_32/RXER) giống IP101; mã chip, địa chỉ và chiều REF_CLK **chưa xác minh** | WS-SCH |
| ESP32-C6 (Wi-Fi) | SDIO 14–19, reset 54 | **giống hệt** | WS-DOC |
| I2C | SDA 7, SCL 8 | **giống hệt** | WS-DOC, WS-BSP |
| Flash / PSRAM | 16 MB / 32 MB | 16 MB / 32 MB | WS-DOC |
| Màn hình | 7" 1024×600 ngang, JD9165 | 10.1" **800×1280 dọc**, JD9365, MIPI 2 lane | WS-PANEL |
| Cảm ứng | GT911, RST 22, INT 21 | GT9271, **không có chân RST/INT** | WS-PANEL, WS-BSP |
| Reset màn / đèn nền | GPIO0 / PWM GPIO23 | bộ điều khiển trong màn ở **I2C 0x45**: thanh ghi 0x95 bật nguồn, 0x96 độ sáng 0–255 | WS-JD dòng 133–142, WS-BSP |
| USB host | cổng OTG HS, hub USB-C mua ngoài | 4 cổng Type-A: cổng 1 nối thẳng P4, cổng 2–4 qua hub **CH334F**; **jumper** "USB OTG" chọn bên nào: "jumper cap on the HOST side, USB port 1 is enabled", "on the DEVICE side, USB ports 2-4 are enabled" (FAQ của WS-DOC, đọc 2026-12-13; sơ đồ có chip chuyển mạch FSUSB42UMX). Hai cáp RS232 cần hub, tức jumper bên DEVICE | WS-DOC FAQ, WS-SCH |
| Nạp / console | USB-Serial-JTAG | **USB-Serial-JTAG** của P4: cổng Type-C người dùng cắm hiện ra là 303A:1001 (2026-12-12). Sơ đồ có chip CH343P, chưa rõ nối vào cổng nào | đo trên board, WS-SCH |
| RTC | RX8025T ở 0x32 | không có chip ở 0x32 (log 2026-12-12: "no RTC at 0x32"), chỉ có chỗ cắm pin "RTC BAT" (**chưa xác minh** pin này nuôi gì) | WS-SCH, đo trên board |
| Revision chip | v1.3 | **v3.2**, 400 MHz, flash GigaDevice 16 MB (esptool 2026-12-12) | đo trên board |

## 3. Trong firmware

- **Chọn board:** Kconfig `Board` (`components/board/Kconfig`). Thường không chọn trong menuconfig, mà build với `-D BOARD=waveshare_p4_devkit_101`: file `firmware/boards/waveshare_p4_devkit_101.defaults` được thêm vào sau cùng (`apps/<app>/CMakeLists.txt`). Mỗi board phải có thư mục build riêng, vì sdkconfig nằm trong thư mục build.
- **Chân:** `board_pins.h`, chia theo `CONFIG_BOARD_*`.
- **Kích thước màn:** `board_lcd_res.h`. `BOARD_LCD_*` là màn theo cách đấu (800×1280), `BOARD_UI_*` là giao diện sau khi xoay (1280×800).
- **Màn hình:** `board_display_ws101.c`.
  - Bật nguồn qua I2C 0x45 rồi chờ 1,1 s, như driver của Waveshare.
  - DSI 2 lane, 1500 Mbps (mặc định của WS-BSP; driver dùng 1200; đổi ở `CONFIG_BOARD_LCD_DSI_LANE_MBPS`).
  - DPI 80 MHz với thông số thời gian của `JD9365_800_1280_PANEL_60HZ_DPI_CONFIG`.
  - Bảng lệnh khởi tạo chép từ nhánh `#else` của WS-JD (dòng 1231–1454), tức bảng driver dùng cho màn 10.1-A.
  - Không dùng component của Waveshare: driver đó tự mở I2C_NUM_1 bằng API I2C cũ, sẽ đụng với bus I2C mình dùng cho cảm ứng.
- **Xoay ngang và chống xé hình** (`components/hmi/hmi_present.c`, 2026-12-12): LVGL xoay 270° (Kconfig `BOARD_LCD_ROTATION`: 90 hoặc 270; mặc định 270 từ 2026-12-13, vì 90 bị ngược trên máy), toạ độ cảm ứng được LVGL xoay theo. Màn có **hai khung hình** (DPI `num_fbs = 2`).
  - PPA (phần cứng) xoay từng dải vẽ và ghi thẳng vào khung đang ẩn.
  - Vẽ xong một lượt thì đổi khung lúc màn quét lại, rồi PPA chép các vùng vừa đổi sang khung kia.
  - CPU không đụng vào khung hình.
  - Lý do: với một khung, lớp tối của hộp thoại hiện dần từ trên xuống (người dùng báo 2026-12-12), vì vẽ lại toàn màn mất 110–170 ms (`bench`).
  - Đo trên board sau khi đổi: mỗi lần vẽ chậm hơn 15–30 ms (chờ đổi khung); RAM trong trống lúc "HMI up" 391 KB, trước là 268 KB (bỏ bộ đệm xoay của `esp_lvgl_port`); thêm 2 MB PSRAM cho khung thứ hai.
  - Lệnh chép vùng vừa vẽ sang khung kia được xếp hàng cho PPA (`PPA_TRANS_MODE_NON_BLOCKING`), LVGL không chờ (2026-12-13). PPA chạy các lệnh theo thứ tự, nên lần xoay đầu của khung sau luôn đến sau lệnh chép.
  - Đo vẽ lại cả màn (`bench 2`, gắn tạm bộ đo vào `flush_cb`, máy ở Auto nên chỉ Main và Alarms vẽ lại cả màn), 2026-12-13:

    | | Main | Alarms | Chép khung (LVGL chờ) |
    |---|---|---|---|
    | Chép chặn (trước) | 173 ms | 143–156 ms | 29 ms |
    | LVGL vẽ bằng 2 luồng (`LV_OS_FREERTOS`, 2 draw unit, ưu tiên 2) | 196 ms | 194 ms | 29 ms |
    | **Chép xếp hàng (đang dùng)** | **151 ms** | **121 ms** | 0,4 ms |

    Một lần vẽ lại cả màn còn lại: khoảng 30–50 ms bố cục trước dải đầu, 70–78 ms vẽ 17 dải (CPU), 12 ms PPA xoay, 0–12 ms chờ đổi khung. Vẽ bằng 2 luồng chậm hơn nên không dùng. Cả ba lần đo, chu kỳ EtherCAT (CL3B, OP) đều giữ RTT tối đa 101–124 µs, trễ đánh thức ≤ 6 µs, 0 overrun.
- **Đèn nền:** ghi thanh ghi 0x96, tắt cho đến khi có khung hình đầu tiên.
- **Cảm ứng:** driver GT911, thử địa chỉ 0x5D rồi 0x14.
- **Chip v3.x:** file defaults của board tắt `CONFIG_ESP32P4_SELECTS_REV_LESS_V3` và chọn 400 MHz. Bootloader v3 với log INFO dài 0x61C0 byte, không vừa 0x6000 trước bảng phân vùng ở 0x8000, nên board này để log bootloader ở mức WARN.
- **Nguồn xung PHY của DSI:** `phy_clk_src = 0` để IDF tự chọn theo revision (XTAL trên v3). `MIPI_DSI_PHY_CLK_SRC_DEFAULT` là nguồn của v1.x và làm chip v3.2 bị `abort()` trong `mipi_dsi_ll.h`.
- **Console:** USB-Serial-JTAG như board Guition. Lệnh `screenshot` gửi khung hình gốc 800×1280 kèm `rot 270`, `tools/screenshot.py` xoay lại (1,4 s).
- **Simulator:** `FW_APP=rotary FW_BUILD=D:/esp/build/ehmi_rotary_ws101 SIM_BUILD=D:/esp/build/hmi_sim_ws101 python firmware/tools/hmi_sim/sim_build.py run main ...` render ở 1280×800. Mọi trang hiển thị được (2026-12-12). Bố cục chỉ co giãn từ bản 1024×600, chưa chỉnh riêng cho màn lớn.

## 4. Build

```powershell
New-Item -ItemType Directory -Force D:\esp\build\ehmi_rotary_ws101
cd D:\esp\build\ehmi_rotary_ws101
cmake -G Ninja -DPYTHON_DEPS_CHECKED=1 -DPYTHON=D:\esp\tools61\python_env\idf6.1_py3.12_env\Scripts\python.exe -DESP_PLATFORM=1 -DCCACHE_ENABLE=0 -DBOARD=waveshare_p4_devkit_101 D:\Projects\EthercatHMI\firmware\apps\rotary
ninja
```

Hoặc `idf.py -B D:\esp\build\ehmi_rotary_ws101 -DBOARD=waveshare_p4_devkit_101 build` từ `firmware\apps\rotary`. Build được ngày 2026-12-12. `flash.bat` / `flash.ps1` chưa biết chọn board. Nạp:

```powershell
cd D:\esp\build\ehmi_rotary_ws101
python -m esptool --chip esp32p4 -p COM15 -b 921600 --before default-reset --after hard-reset write-flash "@flash_args"
```

## 5. Khi có board: kiểm tra theo thứ tự

1. Cắm cổng Type-C nạp; Windows nhận là USB-Serial-JTAG (303A:1001).
2. `python -m esptool --chip esp32p4 -p COMx flash-id`: xem **revision chip**. File defaults hiện build cho v3.x (board của người dùng là v3.2); board v1.x cần build lại với `CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y`.
3. Sao lưu 16 MB flash gốc (`read-flash 0 0x1000000`) trước khi ghi.
4. Nạp, rồi đọc log:
   - bộ điều khiển màn ở 0x45 có trả lời không;
   - `LCD ID` đọc được gì;
   - cảm ứng ở địa chỉ nào;
   - EMAC/PHY lên chưa.
5. Màn có hình không. Nếu ngược hướng thì đổi `BOARD_LCD_ROTATION`. Nếu đen hoặc nhiễu thì thử `CONFIG_BOARD_LCD_DSI_LANE_MBPS` 1200.
6. Chạm có đúng chỗ không.
7. Cắm 2 cáp PL2303 vào 2 cổng Type-A: `usb info`, rồi PLC và đầu đo.
8. Cáp EtherCAT: `topo`, OP, WKC.
9. `clock`: đồng hồ có còn sau khi tắt nguồn không (pin RTC).

## 6. Kết quả trên board (2026-12-12)

- Chip v3.2, PSRAM 32 MB 200 MHz, flash GigaDevice 16 MB. Bản sao lưu 16 MB trước lần nạp đầu: `D:\esp\backup\e8f60aeb38f1\factory_full_16MB.bin`. Board đã có một firmware khác dùng cùng định dạng kho cài đặt: các khoá `insp_m`, `insp_r0`, `lc_cal`, `res_cnt`, `panel_cfg`, `wifi` và `display` (độ sáng 25 %, B 89 %) có sẵn trước khi nạp, nên bản sao lưu đó không phải firmware gốc của Waveshare.
- Lần nạp đầu bị `abort()` trong `esp_lcd_new_dsi_bus` (nguồn xung PHY của v1.x). Đã sửa.
- Bộ điều khiển màn ở 0x45 trả lời; `LCD ID 93 65 04` (JD9365); PPA xoay; cảm ứng GT9271 (`TouchPad_ID 0x39 0x32 0x37`, tức "927") ở **0x5D**.
- HMI lên ở 1280×800 sau 2,6 s, RAM trong còn trống 268 KB lúc "HMI up"; `mem` sau khởi động: 150 KB trống, khối lớn nhất 104 KB.
- Chưa kiểm tra: hình trên màn có đúng hướng và đúng màu không, chạm có đúng chỗ không, hub USB với cáp PL2303, EtherCAT, Wi-Fi, pin RTC.

## 7. Kết quả trên máy (2026-12-13)

Người dùng thay board Guition trên máy rotary bằng board này; hai cáp PL2303 cắm vào cổng Type-A của board.

- App rotary bản `main` mới (bus EtherCAT đã chuyển sang `ecat_master.c`) chạy: CL3B-EC507 khớp topology đã lưu, **OP với WKC 3/3**, RTT 62–72 µs, trễ đánh thức tối đa 1 µs, 0 overrun.
- Màn đổi sang xoay 270°.
- Lúc đầu PLC và đầu đo không được nhận: `usb regs` cho thấy cổng HS của P4 không có thiết bị nào (`HPRT conn 0`, D+ và D- đều 0).
- Người dùng đổi jumper "USB OTG" rồi bật lại: hub CH334F lên ở Full Speed (`HPRT conn 1 ena 1 speed full`), hai cáp PL2303 (067b:23a3) ở cổng 1 và 2 **của hub** (số cổng trong `usb info` là cổng của CH334F, không phải số in trên board). PLC trả lời ở 115200 (222 lần, 0 lỗi; D0000 = 0x0001: EMG nhả), DL-RS1A ở 38400 (870 lần đọc, 0 lỗi, +13.5860). Vị trí jumper cuối cùng do người dùng đặt; theo FAQ đó là bên DEVICE (chưa xác nhận bằng mắt).
- Kho cài đặt của board này không có dữ liệu của máy rotary (điểm dạy P01–P05, `rot_cfg`, `rot_wrk`, `rot_mst`, bộ đếm): chúng nằm trên board Guition. Bản sao gần nhất trên PC là `D:\esp\backup\e8f60aeb3931\mstore_20261205.bin` (2026-12-05).
- Không có RTC: alarm W001 "Clock not set" cho đến khi Wi-Fi + NTP đặt giờ hoặc `tools/set_clock.py`.

## 8. Màu 24 bit và nền mesh gradient (2026-12-14)

Người dùng muốn nền gradient như trên Luckfox Lume và chọn cách "B": cả màn chạy 24 bit, không dùng RGB565 có dithering.

- **Bật bằng** `CONFIG_BOARD_LCD_RGB888=y` và `CONFIG_LV_COLOR_FORMAT_XRGB8888=y` trong `firmware/boards/waveshare_p4_devkit_101.defaults`. Board Guition vẫn RGB565, nền xám đặc.
  - Màn nhận RGB888: COLMOD 0x77 (driver `esp_lcd_jd9365.c` của Waveshare, dòng 99–108), DPI `LCD_COLOR_FMT_RGB888`. Ở 80 MHz cần 80 × 24 = 1920 Mbit/s, vừa với 2 lane × 1500 Mbps.
  - LVGL vẽ XRGB8888. PPA vừa xoay dải vẽ vừa bỏ byte X, ghi thẳng RGB888 vào khung (`hmi_present.c`), nên không tốn thêm một lượt chép.
  - Dải vẽ 24 dòng (vẫn khoảng 123 KB RAM trong như 48 dòng RGB565).
  - Hai khung hình 3 MB mỗi cái (trước 2 MB). PSRAM trống lúc "HMI up" khoảng 20 MB.
  - `screenshot` gửi `rgb888`, `tools/screenshot.py` đọc được.
- **Nền:** `CONFIG_HMI_BG_GRADIENT` (Kconfig của `hmi`, tự bật khi LVGL vẽ 32 bit). Cùng mesh gradient của Lume (`hmi_background.c`); thẻ trắng 50 %.
  - Từ 2026-12-14 không còn ảnh nền: lúc khởi động lưới 17×13 được nội suy (Catmull-Rom) thành lưới mịn, 16 px một điểm (81×51 điểm, 25 KB RAM trong, 15 ms). Mỗi dải vẽ, bottom layer của LVGL tô phần nền cần vẽ từ lưới đó (song tuyến, cộng dồn từng điểm ảnh) trước khi vẽ gì khác. Màn hình và bottom layer trong suốt. Hai điểm ảnh kề nhau trên ảnh chụp lệch nhau nhiều nhất 1 mức, không thấy vệt ở mép lưới.
  - Trước đó là ảnh XRGB8888 1280×800 (4 MB PSRAM, dựng 493 ms lúc khởi động) vẽ làm `bg_image` của màn hình.
- **Màu đúng** (logo xanh dương, không bị đảo đỏ và xanh), kiểm bằng ảnh chụp.
- **Đo khi máy ở Auto** (`bench 3`, chỉ Main và Alarms vẽ lại cả màn; CL3B-EC507 ở OP):

  | | Main | Alarms | RTT tối đa | Trễ đánh thức tối đa | Overrun |
  |---|---|---|---|---|---|
  | RGB565, nền xám (trước) | 148 ms | 118 ms | 121 µs | 4 µs | 0 |
  | 24 bit, nền xám | 184–194 ms | 154–164 ms | 158 µs | 3 µs | 0 |
  | 24 bit + ảnh nền mesh 4 MB (8664b52) | 274–277 ms | 220–230 ms | 1179 µs | 530 µs | 2 |
  | 24 bit + nền tô từ lưới mịn | 240 ms | 192–195 ms | 140 µs | 6 µs | 0 |
  | **+ 2 buffer vẽ, xoay và đổi khung không chờ (đang dùng)** | 200–201 ms | 157–158 ms | 139–332 µs | 3–13 µs | 0 |

  - Với ảnh nền 4 MB, chu kỳ EtherCAT bị trễ là do **ảnh nền**, không phải do 24 bit. Mỗi lần vẽ lại cả màn, CPU đọc 4 MB ảnh từ PSRAM qua cache L2 (128 KB), đẩy mã và dữ liệu của vòng EtherCAT ra khỏi cache. Đây là suy luận, chưa đo trực tiếp, nhưng khi bỏ ảnh (GDMA chép thay CPU, rồi tô từ lưới mịn) thì overrun hết.
  - **Tăng tốc vẽ (2026-12-14, người dùng: "tăng tốc độ vẽ hình").** Đo bằng probe tạm trong `hmi_present.c` một lần vẽ lại cả Main:
    - trước khi sửa: CPU 151–169 ms, trong đó chép ảnh nền 51–53 ms (kể cả bằng GDMA: PSRAM còn bận cấp khung cho DPI); PPA xoay 22 ms và chờ cuối khung 1–14 ms, LVGL đứng chờ cả hai;
    - sau khi sửa: 50 ms trước dải đầu (layout), 150 ms vẽ 32 dải (khoảng 4,7 ms một dải), LVGL không còn phải chờ PPA (flush wait 0 ms). Alarms: 30 + 127 ms.
  - Đã làm:
    - nền tô từ lưới mịn trong RAM trong (ở trên): tiết kiệm khoảng 23 ms, 4 MB PSRAM và 0,48 s lúc khởi động;
    - hai buffer vẽ (thêm 123 KB RAM trong): PPA xoay dải trước trong khi LVGL vẽ dải sau, ngắt "xong" của PPA gọi `lv_display_flush_ready()`;
    - đổi khung không chờ: dải cuối chọn khung mới rồi trả về ngay; lần vẽ sau mới chờ cuối khung (thường đã qua từ lâu) và chép các vùng sang khung kia trước dải đầu tiên.
  - Đã thử, không giữ:
    - L2 cache 256 KB + `CONFIG_LV_ATTRIBUTE_FAST_MEM_USE_IRAM`: Main 238 ms, nhưng RAM trong lúc "HMI up" chỉ còn 140 KB và khi chạy còn 16 KB. **USB host không cấp được bộ nhớ** (`HCD Pipe alloc error: ESP_ERR_NO_MEM`, `HUB: Failed to add new downstream device`): mất PLC và đầu đo (G01, P01). Với GCC 15 tuỳ chọn IRAM của LVGL còn báo lỗi `-Werror=attributes` (section `.iram1.N` xung đột), phải thêm `-Wno-attributes` cho thư viện lvgl;
    - PPA rồi GDMA (`esp_async_memcpy`) chép ảnh nền 4 MB: bớt việc cho CPU, không nhanh hơn (khoảng 52 ms một màn);
    - SIMD của esp_lvgl_port: chỉ có cho ESP32/ESP32-S3 với LVGL 9.1, không dùng được trên P4. Hàm trộn 50 % của LVGL 9.6 đã nhanh (hai kênh một phép nhân, nhớ điểm ảnh trước).
  - RAM trong: "HMI up" 241 KB (trước 388 KB với một buffer vẽ). Khi chạy (USB, Wi-Fi tắt) `mem` còn 108 KB, khối lớn nhất 61 KB; PLC và DL-RS1A nhận đủ. Wi-Fi bật tốn thêm khoảng 10 KB (đo trước đây).
  - Muốn nhanh nữa: dải lớn hơn (ít lượt duyệt cây đối tượng hơn) cần thêm RAM trong, mà USB đang cần; hoặc quay về RGB565 (148 ms, không có gradient).
- **Ô kết quả trên Main của máy** (`hmi_page_main_mc.c`, người dùng 2026-12-14): bỏ nền xám `#F3F3F3`. Chưa có kết quả thì ô trong suốt, chỉ có viền mảnh. OK, NG hoặc Error thì nền nhạt cùng màu, viền màu và **quầng sáng** (shadow không lệch, `GLOW_W` 20 px, màu tươi hơn chữ: `#22C55E`, `#EF4444`, `#F59E0B`). Áp dụng cho ô "Last result" và các ô H1–H4. Đây là ngoại lệ duy nhất cho quy tắc "không đổ bóng" của theme. Lưới chứa các ô có `overflow_visible` và ext draw size để quầng sáng không bị cắt.
