# App Rotary: trục xoay step EtherCAT, đầu đo độ cao và PLC Modbus

App `firmware/apps/rotary` (project `ehmi_rotary`, build ở `<ổ>:\esp\build\ehmi_rotary`) dựa trên General App. Nó thêm:

- **Một trục xoay:** driver step closed-loop Leadshine CL3B-EC (đã có ESI và catalog). Phần trục dùng nguyên `app_core`: topology Scan → Accept, Manual › Jog, Settings › Servo. Đặt Unit = deg và Distance/Rev = 360 / tỉ số truyền trong Settings › Servo.
- **Đầu đo độ cao:** bộ giao tiếp Keyence DL-RS1A (RS-232C), nối qua một cáp USB-RS232.
- **PLC:** Modbus RTU, board là master, nối qua cáp USB-RS232 thứ hai.
- Hai cáp (chip Prolific PL2303) cắm vào một hub USB, hub cắm vào cổng **USB3 "High Speed" Type-C** (HS OTG). Cổng USB2 "Full Speed" vẫn để nạp firmware và mở console như cũ.

Chu trình máy, IO list PLC XBM-DN32S và bảng địa chỉ Modbus ở `docs/ROTARY_CYCLE_IO.md`. Chưa có trang HMI riêng: kết quả xem bằng console `seq` và đèn của PLC.

## 1. Hub USB và Full Speed

- PL2303 là thiết bị Full Speed (12 Mbit/s).
- Lõi USB DWC của P4 **không có split transaction** (`OTG_SINGLE_POINT = 1`). Vì vậy một thiết bị FS nằm sau hub High Speed sẽ không chạy. Tài liệu IDF 5.5.4 `usb_host.rst:54` ghi: "No Transaction Translator layer (No FS/LS Devices support when a Hub is attached to HS Host)".
- Cách xử lý: cho cổng gốc chạy **chỉ Full Speed** (bit HCFG.FSLSSupp). Khi đó hub USB 2.0 cũng chạy ở FS và không cần Transaction Translator.
  - esp-usb 1.6.0 có sẵn tùy chọn này (`usb_host_config_t.fsls_only`). Nhưng nó cần HAL của IDF master (commit e8032f6, 2026-09-11, `USB_DWC_HAL_INIT_HAS_CONFIG`), mà IDF 6.1 chưa có. Trên 6.1, `fsls_only = true` trả về `ESP_ERR_NOT_SUPPORTED` (`espressif__usb/src/hcd_dwc.c:1637`).
  - Vì vậy `components/usb_serial` tự đặt bit này. Task `usb_fs` (ưu tiên 7, trên `usb_lib`) kiểm tra mỗi 2 ms: lõi đang ở host mode, port chưa enable và không đang reset mà FSLSSupp là 0 thì ghi lại. Phải là task riêng, vì driver hub chờ debounce 250 ms rồi reset port ngay bên trong `usb_host_lib_handle_events()`. Lên một IDF có `USB_DWC_HAL_INIT_HAS_CONFIG` thì code tự chuyển sang `fsls_only`.
  - Hai cách làm trước không ăn (đo trên board, 2026-11-28): ghi một lần ngay sau `usb_dwc_hal_init` hoặc soft reset (dùng `-Wl,--wrap`) thì HCFG sau đó đọc lại là 0, vì lõi khởi tạo lại các thanh ghi host khi thật sự vào host mode; còn kiểm tra giữa hai lần gọi `handle_events` thì lại không kịp trước reset.
  - **Đã chạy trên board (2026-11-28, board e8:f6:0a:e7:23:1e):** hub USB-C và một cáp PL2303 067b:23a3 cắm vào cổng High Speed. FSLSSupp được ghi một lần rồi giữ nguyên, hub và cáp đều ở "full speed", cáp mở ở slot 0. Lệnh `usb` in "Root port: Full Speed only". `usb regs` in các thanh ghi HPRT/HCFG; `usb trace on` (hoặc `CONFIG_USB_SERIAL_TRACE=y`) log mọi thay đổi của cổng gốc.
- Hub nhận 5 V từ USB5V_IN của board (VBUS của cả hai cổng Type-C nối thẳng vào đó, `docs/BOARD.md` 3.9). Nguồn 5 V phải đủ cho hub và hai cáp.

## 2. Driver PL2303

- esp-usb không có driver PL2303 (chỉ có CH34x, CP210x, FTDI). `components/usb_serial/pl2303.c` mở cáp qua `usb_host_cdc_acm` 2.4.1 như một thiết bị vendor-specific (interface 0: bulk IN/OUT, interrupt IN).
- Driver phân biệt ba loại chip:
  - **H:** class 0x02, hoặc EP0 khác 64;
  - **HX:** trả lời được lệnh đọc trạng thái 0x8080;
  - **HXN** (dòng G): stall lệnh đó.
- Lệnh khởi tạo vendor, reset pipe, tắt flow control, SET_LINE_CODING (0x20), DTR và RTS lấy theo driver mã nguồn mở (Linux `drivers/usb/serial/pl2303.c`). Trong repo không có datasheet của Prolific.
- Hai cáp đã thử ngày 2026-11-28, cả hai bcdDevice 0305, dòng G, được nhận là HXN: 067b:23a3 (PL2303GC) và 067b:23c3 (PL2303GT). Khởi tạo, SET_LINE_CODING và đọc lại (`usb info <slot>`) đều đúng; thanh ghi flow control đọc được 0xFF (không dùng flow control).
  - Khi mở, log có `USBH: Dev N EP 0 STALL` và `cdc_acm_host_send_custom_request ... Control transfer error`. Đó là lệnh dò loại chip bị stall, đúng như dự kiến.
  - Cáp HX đời cũ chưa thử. Cáp PL2303 "nhái" (HXA giả) có thể không chạy.
- **Lỗi transfer của cáp 23c3:** cứ khoảng 15–40 s, có khi dày hơn, cáp này lại báo lỗi bulk IN (`status 1`), ở cổng hub nào cũng vậy. Cáp 23a3 trên cùng hub không lỗi lần nào. Thay bằng hai cáp 23a3 mới thì soak 90 s ở 115200 không có lỗi nào, và cả phiên chạy khoảng 5 phút cũng vậy. Vậy lỗi nằm ở cáp 23c3 đó (hoặc ở dòng GT), không phải ở board hay hub. **Nên dùng cáp PL2303GC (067b:23a3).**
  - Driver CDC-ACM ngừng nhận sau một lỗi như vậy (`in_xfer_cb()` không gửi lại yêu cầu nhận). Vì vậy `usb_ser` đóng cáp rồi mở pipe mới sau khoảng 22 ms, không gửi lệnh nào vào chip: chip vẫn giữ line coding, và slot cùng `gen` vẫn giữ nguyên.
  - Mỗi lỗi làm mất phần dữ liệu đang truyền lúc đó. Với đầu đo hay PLC thì một lần đọc thất bại, rồi lần đọc sau chạy bình thường.
  - `usb_serial_set_line()` chỉ gửi SET_LINE_CODING khi giá trị đổi, như driver Linux làm. Riêng việc này không hết lỗi.

## 3. Nhận vai trò từng cáp

Cáp nào là đầu đo, cáp nào là PLC được xác định bằng cách hỏi thử (`apps/rotary/main/field.c`), nên cắm cổng nào của hub cũng được:

1. Task `gauge` đặt line coding của đầu đo rồi gửi `M0`. Cáp nào trả lời (kể cả `ER,M0,..`) là đầu đo.
2. Task `plc` chỉ hỏi những cáp mà đầu đo đã hỏi mà không có trả lời. Nó đặt line coding của PLC rồi đọc một thanh ghi tại `ROTARY_PLC_READ_ADDR`. Có trả lời (kể cả exception) thì đó là PLC.
3. Một vai trò bị bỏ khi rút cáp, hoặc sau 20 lần trao đổi lỗi liên tiếp. Khi đó cáp được hỏi lại từ đầu, mỗi giây một lần.

Alarm (mức Warning, không tính 15 s đầu sau khi khởi động và các lần gián đoạn ngắn hơn 5 s):

| Mã | Ý nghĩa |
|----|---------|
| G01 | Đầu đo không trả lời / không tìm thấy |
| P01 | PLC không trả lời / không tìm thấy |
| U01 | Kết quả không ghi được vào USB: đang bật lưu nhưng không có USB, USB không đọc được (cần FAT32), đã Eject hoặc ghi lỗi (chỉ sau 10 s kể từ khi khởi động) |
| U02 | Mất kết quả: số dòng chờ USB vượt 500, các dòng cũ nhất bị bỏ (còn đến lần khởi động sau) |

## 4. Keyence DL-RS1A

Nguồn: "RS-232C Communication Unit DL-RS1A User's Manual (GT2 Edition)", 96078E.

- **Cổng nối tiếp:** chỉnh bằng DIP switch 1–6 (p.2): 2400–38400 bit/s (mặc định 9600), 7 hoặc 8 bit (mặc định 8), parity none/even/odd (mặc định none), 1 stop bit. Đổi xong phải **tắt bật nguồn**. Các giá trị trong Kconfig `ROTARY_GAUGE_*` phải khớp với DIP switch.
  - **Máy này dùng 38400-N-8-1** (người dùng, 2026-11-30): Kconfig mặc định `ROTARY_GAUGE_BAUD` = 38400, 8 bit, parity N. Trên DL-RS1A, gạt switch 1–3 về tổ hợp 38400 theo hình ở p.2 (tôi chỉ đọc được phần chữ của sổ tay, không đọc được vị trí ON/OFF trong hình). Gạt switch 4 về 8 bit, switch 5–6 về None, rồi tắt bật nguồn.
  - Thời gian trả lời theo bảng p.16–17: 21 byte mất 26 ms ở 9600, còn 6 ms ở 38400.
- **Dây nối:** cáp tùy chọn OP-81283 ra D-sub 9 chân (p.6), cắm thẳng vào cáp USB-RS232. Dài tối đa 15 m.
- **Lệnh:** `M0` đọc giá trị của mọi amplifier, ví dụ `M0,+012.3456,-000.0010`. `SR`/`SW` đọc và ghi một data number. Preset là data 050, ghi 0 rồi 1 (p.12). Mỗi lệnh phải đợi trả lời xong mới gửi lệnh tiếp (p.14).
- **Giá trị đặc biệt (p.12):** `+EEE.EEEE` là lỗi amplifier; `+999.9999` / `-999.9999` là vượt dải trên / dưới; `-999.9998` là đang hiện "------".
- **Đơn vị:** giá trị được lưu với đơn vị 0,0001 (0,1 µm với GT2 tính bằng mm). Bản sổ tay dòng IL (laser) chưa đọc, nên định dạng của IL chưa kiểm tra.
- Muốn ghi (`SW`, preset) thì công tắc R/W trên DL-RS1A phải ở **RW**. Nếu không, đầu đo trả lỗi 67.

## 5. Modbus RTU

- `components/serial_proto/modbus_rtu.c` hỗ trợ FC01, 02, 03, 04, 05, 06 và 16.
- Request gửi đi trong một lần ghi. Câu trả lời được đọc đến đúng độ dài mà function code cho biết, không đo khoảng lặng 3,5 ký tự (USB chỉ chia thời gian theo frame 1 ms). Giữa hai giao dịch có nghỉ 5 ms.
- Địa chỉ đánh số từ 0: holding register 40001 là địa chỉ 0.
- Kconfig `Rotary app › PLC`: baud (mặc định 115200, theo PLC của máy), data bits, parity, stop bits, địa chỉ slave, time-out, chu kỳ trao đổi (mặc định 50 ms), khối đọc (`READ_ADDR`/`READ_COUNT`, mặc định D0000–D0002), coil đầu ra (`COIL_ADDR`, mặc định M0000) và khối ghi tùy chọn (`WRITE_ADDR`/`WRITE_COUNT`, mặc định không ghi).
- Bảng địa chỉ và chương trình PLC: `docs/ROTARY_CYCLE_IO.md` mục 4–5.

## 5b. Màn hình (HMI)

App đăng ký máy với HMI dùng chung qua `hmi_machine_register()` (`components/hmi/include/hmi_machine.h`, phần của app ở `apps/rotary/main/app_hmi.c`). Các trang thay đổi như sau:

| Trang | Nội dung |
|---|---|
| Thanh tiêu đề (mọi trang, từ 2026-12-04) | Công tắc **Auto / Manual** và giá trị đầu đo hiện tại ("Gauge 00", mm hoặc "------" / "Over range" / "No gauge"), cập nhật mỗi 50 ms. Mọi phần của thanh là viên thuốc trắng cao 44 px như chip EtherCAT; chế độ đang dùng được tô đặc (Auto xanh, Manual vàng sẫm). Hai phần này trước đó nằm trên trang Main. Để đủ chỗ, thanh tiêu đề bỏ tên máy (đã có ở đầu trang Main), chip Auto/Manual, chip Running/Stopped và chữ "Engineer". Hộp thoại đang mở vẫn che mờ thanh tiêu đề |
| Main | Trạng thái (Not ready / Ready / Running / Stopping / Alarm), bước đang chạy và vị trí Pxx, lý do chưa sẵn sàng hoặc alarm, thời gian chu trình, thanh tiến độ; kết quả cuối (OK/NG lớn, ΔH so với dung sai); H1–H4 (max/min được đánh dấu), cột ΔH riêng (ΔH, dung sai); Total/OK/NG/thời gian chu trình; Stop, ORG (về gốc, có hỏi lại; `docs/ROTARY_CYCLE_IO.md` mục 2), Reset, "Counters 0" (có hỏi lại). Không còn card Alarm: alarm mới nhất hiện chữ đỏ ở dòng cảnh báo của card trạng thái (chạm vào để mở trang Alarms), lúc đó lý do chưa sẵn sàng được chuyển lên dòng bước. **START / STOP** (2026-11-30) nằm cạnh nhau thay cho dòng nhắc. Nút đang đúng trạng thái được tô đặc, kèm chữ "Running" hoặc "Stopped". ORG và RESET cùng kiểu (2026-12-04): ORG tô SteelBlue "At origin" khi trục đã về gốc và đang đứng ở vị trí chờ (±1°), RESET tô cam "Alarm" khi có alarm; ngoài ra nền trắng, viền và chữ theo màu của nút. **Kiểu Windows 11** (người dùng, 2026-12-15): chữ viết thường đầu câu ("Start", "Stop", "ORG", "Reset"); nút chưa đúng trạng thái là nút chuẩn của Windows 11 (gần trắng `#FDFDFD`, viền mảnh, mép dưới đậm hơn 1 px), biểu tượng mang màu của nút, chữ đen; nút đang đúng trạng thái tô đặc màu của nút (như accent button), chữ trắng. Master và Counters 0 cũng là nút chuẩn trắng. START chỉ chạy khi máy ở Auto và đã sẵn sàng, nếu không thì hiện lý do; hai nút start trên máy vẫn dùng được. Kết quả, H1–H4, ΔH và từng bộ đếm là các card riêng, trên lưới 4 cột đều nhau nên mép thẳng hàng (2026-12-04; đã thử gộp một card nhưng không dùng). Ô "Last result" và các ô H1–H4 chỉ còn nền màu nhạt theo kết quả (xanh OK, đỏ NG, vàng Error) và viền mảnh như card, không còn quầng sáng (người dùng, 2026-12-15). **Hình jig** (người dùng, 2026-12-15: hình to nhất có thể, thứ tự ô 1 4 / 2 3): giữa card H1–H4 là hình jig nhìn từ trên, đã bỏ nền trắng (`main/images/jig.png` → `jig.bin` ARGB8888 344×330, gần hết chiều cao card, nhúng bằng `EMBED_FILES`, tạo bằng `tools/img2argb.ps1 -Src apps/rotary/main/images/jig.png -Width 344`: cắt lề trắng, thu nhỏ, đổi trắng thành trong suốt nên lòng jig cũng thấy nền card). Bên trái H1 (trên) và H2 (dưới), bên phải H4 (trên) và H3 (dưới, chữ canh phải). Mỗi ô có tên, giá trị lớn và hai dòng nhỏ: điểm (P03) rồi max/min và độ lệch so với master. **Điểm đo và đường chỉ thị** (người dùng, 2026-12-15, theo hình phác): trên vòng cam của jig có một chấm tròn tô đặc, viền trắng, cho mỗi điểm H1–H4, và một đường đi ngang từ cạnh ô rồi gấp 45° tới chấm. Bốn điểm chia vòng cam thành 4 cung bằng nhau (135°, 225°, 315°, 45°: H1 trên trái, H2 dưới trái, H3 dưới phải, H4 trên phải) trên đường giữa của vòng: tâm và bán kính lấy từ hai đường tròn khớp với mép trong và mép ngoài vòng cam trong `jig.bin` (lệch tối đa 0,8 px): tâm (165,49; 164,20), bán kính 138,30 và 150,07, giữa 144,19, nên điểm là (64, 62), (64, 266), (267, 266), (267, 62). Chấm và đường mang màu kết quả của ô: xanh lá OK, đỏ NG, xanh accent khi đang đo; chưa có kết quả thì xanh thép `#4682B4` (màu đối của cam). Toạ độ điểm nằm trong `.values_mark` của `main/app_hmi.c` (pixel của `jig.bin`); muốn dời điểm theo vị trí đo thật thì sửa ở đó. Lưới 4 cột thành 9 : 20 : 20 : 9 (card Heights rộng hơn, Last result và Spread hẹp lại, mép vẫn thẳng với hàng bộ đếm). Chỉ khi HMI rộng 1280 px (board Waveshare); màn nhỏ hơn giữ 2 × 2 ô, không có hình. Đổi hình: thay `jig.png`, chạy lại công cụ, sửa `JIG_W`/`JIG_H` trong `main/app_hmi.c` (và `tools/hmi_sim/sim_rotary.c`). Từ 2026-12-15 chữ chỉ xuống dòng ở dấu cách và `, ; : _ ) ] }` (`CONFIG_LV_TXT_BREAK_CHARS` trong `firmware/sdkconfig.defaults`), không còn cắt số như "±0.\n05". Chạy trên board Waveshare từ 2026-12-15 (bản 0c39d87, ảnh chụp màn hình): hình jig, chấm và đường chỉ thị đúng như simulator; `bench 3` Main vẽ lại 214 ms, Alarms 157 ms, EtherCAT RTT tối đa 131 µs, 0 overrun; PLC và đầu đo nhận đủ; RAM trong khi chạy còn 108 KB. "Counters 0" ngang với hàng bộ đếm. Giá trị đo và kết quả hiển thị 2 số lẻ, làm tròn; chu trình vẫn đo và so sánh ở 0,0001 mm, nên ΔH vừa vượt dung sai có thể hiện bằng dung sai (0,0204 > 0,0200 hiện "0.02 > 0.02"). Cycle time có 1 số lẻ, cập nhật mỗi 50 ms. Đầu đo được đọc khoảng 40 lần/giây (`ROTARY_GAUGE_POLL_MS` = 20). Nhấn đủ hai nút start thì màn hình sáng lên (`hmi_screen_wake()`), kể cả khi máy chưa sẵn sàng |
| Manual › Jog | Như cũ. Chỉ cho servo on, jog, home, move khi máy ở **Manual** và không có chu trình đang chạy. Servo off và Stop luôn dùng được. Ẩn pill Actuators và Homing |
| Manual › Teaching | Nhóm chỉ có AX1, cố định 5 điểm: P01–P04 "CHECK 1–4" và P05 "WORK / LOAD" (vị trí làm việc, từ 2026-11-30). Không có Add/Delete. Teach, Go to và jog chỉ dùng được khi ở Manual |
| IO monitor | 16 vào / 16 ra của PLC (đọc D0000, và D0002 cho đầu ra thật), có tên và địa chỉ P. Force mode chỉ bật được ở Manual khi máy đứng yên; tắt khi rời trang hoặc khi chuyển sang Auto |

**Dòng báo lỗi tự mất khi hết lỗi** (từ 2026-12-04, `machine_alarm_auto_clear()`):
- Nguyên nhân hết thì alarm rời danh sách, không cần bấm Reset hay Acknowledge. Vẫn xem lại được ở Alarms › History (mất khi tắt máy).
- Driver giữ lỗi truyền thông (0x81xx / 0x82xx, ví dụ 0x821B sau khi board khởi động lại): khi máy đứng yên và EtherCAT đã ở OP, board tự xóa lỗi, thử lại mỗi 2 s. Servo vẫn tắt.
- R07 (PLC không trả lời) tự hết khi PLC trả lời lại liên tục 1 s và EMG đã nhả. Máy chỉ về trạng thái chờ, không tự chạy.
- Vẫn phải bấm Reset: R01 (EMG), R02–R05, R08, lỗi driver khác (quá dòng, quá tải…) và A2xx (trục bị dừng).

**Màn hình khởi động** (từ 2026-12-04, `components/hmi/hmi_splash.c`, có ở mọi app):
- Logo và tên công ty bên trái, nhật ký khởi động bên phải: firmware, chip, bộ nhớ, cài đặt đã lưu, đồng hồ, mạng, EtherCAT, máy, alarm. Các dòng hiện lần lượt và tiếp tục cập nhật theo trạng thái thật.
- Sau 5 s (`CONFIG_HMI_SPLASH_MS`, 0 = tắt) thì vào trang Main. EtherCAT và máy vẫn khởi động bình thường phía sau. Nếu chu trình bắt đầu trong lúc đó (hai nút start) thì vào Main ngay để có nút STOP.
- Đổi logo: thay `components/hmi/images/hoyeon_logo.png` rồi chạy `tools/logo2bin.ps1`.

**Auto / Manual** (mặc định là Auto khi bật máy):
- Ở Auto màn hình chỉ có trang Main và Alarms (từ 2026-12-04): rail ẩn Manual, IO monitor và Settings. Đang ở trang bị ẩn mà chuyển sang Auto thì màn hình tự về Main; thay đổi chưa bấm Save ở trang đó bị bỏ. Nếu có hộp thoại đang mở thì về Main sau khi đóng hộp thoại. Lệnh console `page` và `bench` cũng không mở được các trang bị ẩn khi ở Auto.
- Nút Reset trên trang Alarms cũng xóa alarm của máy (R01–R08), như Reset trên Main.
- Ở Manual: hai nút start không chạy chu trình (báo "Manual mode"), còn màn hình được phép di chuyển trục và force đầu ra.
- Không chuyển sang Manual được khi đang có chu trình chạy.
- Console: `seq mode auto|manual`.

Simulator: `FW_APP=rotary SIM_BUILD=D:/esp/build/hmi_sim_rotary python firmware/tools/hmi_sim/sim_build.py run main jog teach io` render các trang với máy giả (`tools/hmi_sim/sim_rotary.c`). Ngày 2026-11-28 đã chụp thêm màn hình Main (Auto và Manual) và IO monitor trên board, chưa có trục, PLC hay đầu đo.

## 5c. Lưu kết quả vào USB flash (2026-12-16)

Người dùng yêu cầu làm theo cơ chế của WatchButtonInspect (`D:\Projects\Mobase\WatchButtonInspect`, `components/result`).

- **Phần chung** `components/usb_disk` (dùng được cho app khác): driver MSC (`espressif/usb_host_msc` 1.3.1) gắn vào USB host đang chạy, FAT ở `/usb`. Ở app rotary, `usb_serial` đã cài USB host (cổng gốc giữ Full Speed vì hub CH334F, `docs/APP_ROTARY.md` mục 1), nên `usb_disk_start()` chỉ thêm driver MSC làm thêm một client, phải gọi sau `field_start()`. Nếu chưa ai cài host thì nó tự cài và tự chạy USB Host Library.
  - Mỗi dòng: mở file, ghi, `fsync`, đóng. Rút USB giữa hai chu trình không mất gì.
  - Không có USB, hoặc USB chưa ghi được: dòng chờ trong PSRAM, tối đa 500 dòng (khoảng 280 KB), cắm USB vào là ghi bù. Quá 500 thì bỏ dòng cũ nhất và đếm "lost". Dòng chờ mất khi tắt nguồn.
  - Dòng tiêu đề được ghi khi file mới, hoặc khi tiêu đề trong file khác tiêu đề hiện tại. File có dòng cuối bị cắt dở (rút USB lúc đang ghi) thì xuống dòng trước khi ghi tiếp.
  - USB không đọc được (không phải FAT): báo "Not FAT32", có nút Format (hỏi lại trước, xoá hết; cluster 32 KB).
  - Tên file dài hơn 8.3 cần `CONFIG_FATFS_LFN_HEAP=y` (`apps/rotary/sdkconfig.defaults`).
- **Phần của app** `main/results.c`: mỗi chu trình xong có kết quả (OK, NG, và chu trình Master) ghi một dòng vào `<YYYYMMDD>_Rotary.csv` ở thư mục gốc của USB, mỗi ngày một file. Chu trình Error hoặc bị dừng thì không ghi.
  - Cột: `Date,Time,Result,H1 (mm),H2 (mm),H3 (mm),H4 (mm),Max-min (mm),Tolerance (mm),H1-M1 (mm),H2-M2 (mm),H3-M3 (mm),H4-M4 (mm),Cycle (s),Total,OK,NG`. Chiều cao 4 số lẻ (chu trình đo ở 0,0001 mm), dấu phẩy ngăn cột, CR LF. Cột H−M chỉ có khi chu trình được so với master. Chu trình Master ghi Result `MASTER` với chiều cao của master, không có Max-min.
  - **Board Waveshare không có RTC**: khi đồng hồ chưa đặt (W001), file là `NODATE_Rotary.csv` và cột Date, Time để trống. Đặt giờ ở Settings › Time, bằng NTP (Wi-Fi) hoặc `flash.ps1` menu 7.
  - Bật/tắt "Save to USB" lưu ở machine store, key `rot_usb`, mặc định **bật**.
  - Alarm U01, U02 (bảng ở mục 3).
- **HMI:** ô **USB disk** trong Settings (ô thứ 12, cấp Operator; `hmi_page_usb.c`, qua các hook `disk_*` của `hmi_machine_t`, nên component `hmi` không phụ thuộc `usb_disk`). Trái: công tắc Save to USB, file ghi gần nhất, số dòng đã ghi từ lúc khởi động, đang chờ, bị mất. Phải: trạng thái USB (Ready, No disk, Not FAT32, Formatting, Ejected, Write error), dung lượng trống, Eject, Format. Ở Auto chỉ có Main và Alarms, nên muốn vào trang này phải chuyển Manual; rút USB giữa hai chu trình không cần Eject.
- **Console** `res`: trạng thái; `res save on|off`; `res test` (ghi một dòng giả vào `TEST_Rotary.csv`); `res ls` (các file trên USB); `res cat [file] [n]` (n dòng cuối của file, mặc định file ghi gần nhất, 20 dòng: đọc kết quả mà không phải rút USB); `res eject`; `res format yes`.
- **Chạy trên board Waveshare (2026-12-16):**
  - USB SanDisk 64 GB (0781:5583, FAT32) ở cổng thứ 3 của hub CH334F, cạnh hai cáp PL2303: nhận ở Full Speed, mount khi khởi động (58,6 GB trống); PLC và đầu đo vẫn chạy bình thường. Cắm vào cổng USB-A nối thẳng P4 thì không thấy gì: với jumper "USB OTG" ở phía hub, cổng đó bị ngắt.
  - `res test` ghi đúng; Eject nhả USB, U01 hiện, dòng sau đó nằm chờ; nạp lại firmware (khởi động lại) làm mất dòng đang chờ, đúng thiết kế.
  - Ba chu trình thật (NG, lệch master) ghi đúng vào `20261216_Rotary.csv`, khớp `seq`. Ví dụ: `2026-12-16,16:46:05,NG,13.4800,13.4688,13.5420,13.4800,0.0732,0.1500,0.0253,0.1389,0.1220,-0.0420,6.5,30,9,21`.
  - RAM trong khi chạy: 92 KB trống, khối lớn nhất 44 KB (trước khi có USB flash: 108 KB và 61 KB).
  - **Chưa giải thích:** một lần board khởi động lại ngay lúc gửi `seq start` qua console. Đồng hồ còn giữ, nên là reset mềm (panic, watchdog, reset từ host hoặc sụt áp), không phải mất điện; log của lần đó bị lọc mất. Chạy lại `seq start` không lặp lại.
  - Người dùng (2026-12-16/17): board tắt khi cắm USB flash lúc đang chạy (nghi dòng khởi động của USB flash kéo sụt 5 V; chưa xác nhận), và hay tự reset trong lúc chạy chu trình.
  - **Nguyên nhân reset trong chu trình (2026-12-17): lỗi phần cứng của ESP32-P4, không phải USB flash hay nguồn.** Firmware mới ghi lý do khởi động (`components/app_core/app_restart.c`, alarm W002) cho thấy task `ecat` trên core 1 panic "Load/Store access fault" ở các địa chỉ RAM hợp lệ (TCB của task, driver EMAC, semaphore của `osal_monotonic_sleep`), 3 lần trong 2 phút chạy máy, và tái hiện được bằng `bench 6` ở Manual mà không cần trục chạy. Đúng với esp-idf#19369: bộ phân xử của L1 D-cache bị kẹt (livelock) khi IDF 6.1 đặt nó ở chế độ ngẫu nhiên. Sửa bằng `components/app_core/app_cache.c` (đưa về round robin như Espressif hướng dẫn). Sau khi sửa: 12 vòng `bench 6` qua mọi trang và các chu trình thật không crash, EtherCAT 0 overrun.
  - Mỗi lần reset như vậy làm mất các chu trình chưa lưu của bộ đếm (bộ đếm lưu mỗi 100 chu trình hoặc mỗi giờ), nên Total giảm sau mỗi lần crash.
  - Cũng thêm ngày 2026-12-17: stack task `usb_disk` 8 KB, lệnh `mem` liệt kê cả các task USB và của app.
  - Chưa thử: rút cắm USB khi đang chạy, Format, mở file trên PC.

## 6. Console

| Lệnh | Việc |
|------|------|
| `usb` | Trạng thái cổng gốc. Mỗi cáp: slot, chip, cổng hub, địa chỉ, line coding, vai trò, byte nhận/gửi |
| `usb info <slot>` | Bộ đếm, lỗi transfer, số lần mở lại; line coding và flow control đọc lại từ chip |
| `usb xtest [baud]` | Hai cáp nối chéo TX–RX: gửi 256 byte mỗi chiều ở 9600/19200/38400/115200 và so từng byte |
| `usb soak [s] [baud]` | Hai cáp nối chéo: khối 64 byte qua lại trong s giây (mặc định 60 s, 115200), đếm khối đúng/thiếu/sai |
| `usb regs`, `usb trace on\|off` | Thanh ghi cổng gốc; log mỗi thay đổi của cổng gốc |
| `gauge` | Giá trị và trạng thái đầu đo |
| `gauge preset [id] [reset]` | Preset (hoặc preset reset) amplifier `id` (mặc định 00) |
| `gauge raw SR 00 000` | Gửi một dòng lệnh thô (các tham số nối bằng dấu phẩy) |
| `plc` | Trạng thái PLC và các thanh ghi đọc được mỗi chu kỳ |
| `plc r <addr> [n]` | Đọc n holding register (FC03) |
| `plc w <addr> <val>` | Ghi một holding register (FC06) |
| `seq` | Trạng thái chu trình, H1–H4, ΔH, kết quả, bộ đếm, word IO |
| `seq start\|stop\|reset` | Như các nút (start bỏ qua kiểm tra hai nút) |
| `seq work [here\|<đơn vị>]` | Xem các điểm teach, hoặc teach P05 (vị trí làm việc) ở vị trí trục hiện tại / giá trị cho trước; sau đó bấm ORG để chỗ đó thành vị trí 0 |
| `seq cfg homemethod <n>` | Phương pháp homing của cảm biến gốc, ghi vào 0x6098 trước mỗi lần homing (0 = giá trị của driver) |
| `seq cfg preset on\|off` | Đặt lại ActualPos = 0 (method 35) ở vị trí chờ cuối mỗi chu trình; mặc định bật |
| `seq master` | Đo chi tiết master, như nút Master trên trang Main (`docs/ROTARY_CYCLE_IO.md` mục 2) |
| `seq cfg [...]` | Cài đặt và timer của chu trình (`docs/ROTARY_CYCLE_IO.md` mục 2) |
| `seq out <hex>\|off` | Thử đầu ra khi máy đứng yên |
| `seq count reset` | Xóa bộ đếm OK/NG |
| `res` | USB flash: trạng thái, số dòng đã ghi/đang chờ/bị mất (mục 5c) |
| `res save on\|off`, `res test`, `res ls`, `res cat [file] [n]`, `res eject`, `res format yes` | Bật/tắt lưu, ghi một dòng thử, liệt kê file, xem các dòng cuối, nhả USB, format USB không đọc được |

## 7. Kiểm thử

- `python firmware/tools/serial_proto_test.py` build `serial_proto` bằng MSVC và chạy với một cổng giả có kịch bản trả lời. Các trường hợp được kiểm: parse giá trị và giá trị đặc biệt, M0/ER/SR/preset, time-out, CRC, exception, sai slave, FC01/06/16. Kết quả ngày 2026-11-28: đạt hết.
- `ehmi_rotary` build sạch trên IDF 6.1 (2026-11-28).
- Trên board (2026-11-28, board e8:f6:0a:e7:23:1e, hub USB-C ở cổng High Speed, hai cáp PL2303 nối chéo TX–RX):
  - `usb xtest`: 256/256 byte, không sai byte nào, cả hai chiều, ở 9600, 19200, 38400 và 115200. Thời gian khớp với baud (266 ms ở 9600).
  - `usb soak 90 115200`: 15281 khối 64 byte đúng, 3 thiếu, 0 sai. Ba khối thiếu ứng với ba lỗi transfer của cáp 23c3, mỗi lỗi một khối.
  - Hai cáp 23a3 mới: `usb xtest` đạt ở cả bốn tốc độ; `usb soak 90 115200` cho 15401 khối đúng, 0 thiếu, 0 sai, 0 lỗi transfer. Mỗi cáp nhận khoảng 493 KB.
- **Chưa thử:** rút cắm cáp khi đang chạy, DL-RS1A thật, PLC thật.

## 8. Còn mở

- Chạy chu trình với trục, đầu đo và PLC thật (chưa chạy lần nào).
- Dung sai thật của chi tiết (mặc định tạm 0,0200 mm). IO đã chốt ngày 2026-11-30 (không có xi lanh, cảm biến phôi, cửa che); còn phải xác nhận EMG là tiếp điểm NC.
- Trang cài đặt của chu trình trên HMI: dung sai ΔH, dung sai master từng điểm, master M1–M4 và số lần đọc đã có ở Settings › Measuring; giới hạn tuyệt đối, ID amplifier và các tùy chọn khác vẫn chỉ đặt được bằng `seq cfg`.
- Đo master với chi tiết master thật (mới thử trên bàn, không có chi tiết).
- Cài đặt nối tiếp đang nằm trong Kconfig. Nếu cần đổi tại máy thì chuyển sang Settings, lưu trong machine store.
