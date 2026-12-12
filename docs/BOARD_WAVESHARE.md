# Board Waveshare ESP32-P4-Module-DEV-KIT + màn 10.1-DSI-TOUCH-A

Board thứ hai của firmware (người dùng chọn ngày 2026-12-12), chạy song song với board Guition JC1060 (`docs/BOARD.md`). Cùng một mã nguồn; board được chọn lúc build.

**Chưa chạy trên phần cứng.** Mọi thông tin dưới đây lấy từ tài liệu và mã nguồn của Waveshare. Những mục ghi "chưa xác minh" cần kiểm tra khi có board.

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
| USB host | cổng OTG HS, hub USB-C mua ngoài | hub **CH334F** trên board, 4 cổng Type-A; đường lên tên `USBHSD1` (có lẽ là OTG HS, **chưa xác minh**) | WS-SCH |
| Nạp / console | USB-Serial-JTAG | Type-C qua chip **CH343P** vào UART0 (GPIO37/38) | WS-SCH, WS-DOC |
| RTC | RX8025T ở 0x32 | không thấy chip RTC trong sơ đồ, chỉ có chỗ cắm pin "RTC BAT" (**chưa xác minh** pin này nuôi gì) | WS-SCH |
| Revision chip | v1.3 | **chưa biết** (ESP32-P4NRW32X) | — |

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
- **Xoay ngang:** LVGL xoay 90° (Kconfig `BOARD_LCD_ROTATION`: 90 hoặc 270). `esp_lvgl_port` xoay từng vùng vẽ bằng PPA (`CONFIG_LVGL_PORT_ENABLE_PPA`). Toạ độ cảm ứng được LVGL xoay theo.
- **Đèn nền:** ghi thanh ghi 0x96, tắt cho đến khi có khung hình đầu tiên.
- **Cảm ứng:** driver GT911, thử địa chỉ 0x5D rồi 0x14.
- **Console:** UART0 115200. Lệnh `screenshot` gửi khung hình gốc 800×1280 kèm `rot 90`, `tools/screenshot.py` xoay lại. Qua UART 115200 nên chậm (ước tính vài chục giây).
- **Simulator:** `FW_APP=rotary FW_BUILD=D:/esp/build/ehmi_rotary_ws101 SIM_BUILD=D:/esp/build/hmi_sim_ws101 python firmware/tools/hmi_sim/sim_build.py run main ...` render ở 1280×800. Mọi trang hiển thị được (2026-12-12). Bố cục chỉ co giãn từ bản 1024×600, chưa chỉnh riêng cho màn lớn.

## 4. Build

```powershell
New-Item -ItemType Directory -Force D:\esp\build\ehmi_rotary_ws101
cd D:\esp\build\ehmi_rotary_ws101
cmake -G Ninja -DPYTHON_DEPS_CHECKED=1 -DPYTHON=D:\esp\tools61\python_env\idf6.1_py3.12_env\Scripts\python.exe -DESP_PLATFORM=1 -DCCACHE_ENABLE=0 -DBOARD=waveshare_p4_devkit_101 D:\Projects\EthercatHMI\firmware\apps\rotary
ninja
```

Hoặc `idf.py -B D:\esp\build\ehmi_rotary_ws101 -DBOARD=waveshare_p4_devkit_101 build` từ `firmware\apps\rotary`. Build được ngày 2026-12-12. `flash.bat` / `flash.ps1` chưa biết chọn board.

## 5. Khi có board: kiểm tra theo thứ tự

1. Cài driver CH343 nếu Windows chưa nhận cổng COM.
2. `python -m esptool --chip esp32p4 -p COMx flash-id`: xem **revision chip**. Nếu là v3.x, cần thêm `CONFIG_ESP32P4_SELECTS_REV_LESS_V3=n` vào file defaults của board, vì ảnh build cho v1.x không chạy trên v3.x.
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
