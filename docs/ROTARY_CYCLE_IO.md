# Máy kiểm tra độ cao xoay: chu trình, IO list PLC XBM-DN32S, bảng thanh ghi Modbus

Áp dụng cho app `firmware/apps/rotary` (xem thêm `docs/APP_ROTARY.md`). Code liên quan:
- `apps/rotary/main/seq.c`: chu trình;
- `apps/rotary/main/rotary_io.h`: số bit IO và địa chỉ thanh ghi, nguồn chuẩn của bảng dưới đây;
- `apps/rotary/main/field.c`: trao đổi Modbus.

Nguồn về PLC:
- [HW] LS Electric, "XGB Main unit (XBM-S, XBC-H Type)" manual V2.2 (2023-06): mục 4.1, 4.3, 6.8, 7.2.3, 7.3.3.
- [CNET] "XGB Cnet I/F User's Manual": mục 4.3.1, 6.1, 9.4. Bản đọc được là bản sao của bên thứ ba, chưa rõ revision.

Những điểm ghi **(chưa kiểm tra)** phải xác nhận lại trên PLC thật hoặc trong XG5000.

## 1. Phân việc

| Thiết bị | Việc |
|---|---|
| Board HMI (ESP32-P4) | Chạy toàn bộ chu trình: trục CL3B-EC (EtherCAT), đọc đầu đo DL-RS1A, tính OK/NG, điều khiển đèn và còi qua PLC |
| PLC XBM-DN32S | IO từ xa, chương trình chỉ có ba lệnh MOV (mục 5): đầu vào → D0000, coil M0000–M000F → đầu ra P0020–P002F, đầu ra → D0002 |
| Mạch an toàn | E-stop phải cắt nguồn động lực hoặc STO của driver bằng relay an toàn, **không** đi qua board hay PLC. PLC chỉ đọc tiếp điểm EMG (X0) |

Hai nút start được xử lý bằng phần mềm: cả hai phải được nhấn trong vòng T01 (mặc định 0,5 s), và phải nhả cả hai thì mới start được lần sau. Logic này **không phải chức năng an toàn**. Nếu hai nút dùng để giữ tay người vận hành tránh xa vùng nguy hiểm, cần dùng relay an toàn hai tay (ISO 13851, loại IIIA trở lên).

## 2. Chu trình

Bốn vị trí kiểm tra là bốn điểm teach đầu tiên (**P01–P04**) của trục AX1, đặt trong Manual › Teaching (một nhóm trục chỉ có AX1).

**Vị trí làm việc P05 "WORK / LOAD"** (2026-11-30): vị trí nạp/lấy phôi, teach ở Manual › Teaching như các điểm khác (hoặc `seq work here` / `seq work <đơn vị>` trên console).
- Sau khi về gốc (ORG), jig đi tới P05. Mỗi chu trình (cả chu trình master) kết thúc ở P05.
- Chưa teach P05 (machine store chỉ có P01–P04) thì máy dùng P01 như trước.
- P05 là vị trí 0 của trục, và trục chỉ quay một chiều (xem "Di chuyển" bên dưới). Teach P05 ở chỗ khác thì phải bấm ORG để chỗ đó thành 0.
- Thử trên board ngày 2026-11-30 (tạm `home off`): P01 = 1152 đơn vị. Chưa có P05: ORG dừng ở 145152 (≡ 1152, tức P01). P05 = 10152 (P01 + 90°): ORG dừng ở 154152 (≡ 10152), chu trình tiếp theo kết thúc ở 226152 (≡ 10152), quay thuận suốt (lúc đó còn cơ chế quay một chiều).

Máy không có xi lanh đầu đo, cảm biến phôi hay cửa che, cũng không có nút STOP và RESET (IO list của bạn, 2026-11-30). Stop và Reset nằm trên trang Main của HMI.

| Bước | Việc | Điều kiện đi tiếp | Lỗi |
|---|---|---|---|
| 0. Sẵn sàng | Trang Main báo Ready. Thiếu điều kiện thì trang Main và console `seq` cho biết lý do | Hai nút start (T01), nút START trên Main (chỉ ở Auto), hoặc `seq start` | — |
| 1. Servo on | Xóa lỗi cũ của trục, ENABLE, gửi lại mỗi 300 ms | Operation enabled | R02 sau 3 s |
| 2. Lấy gốc | Khi `home on`: lần đầu sau khi bật máy, và sau mỗi 1000 chu trình (hoặc 1000 vòng). Homing bằng cảm biến, tới vị trí chờ, method 35 đặt 0 (xem "Di chuyển") | Vị trí 0 tại vị trí chờ | R04 sau T07, hoặc khi driver không nhận phương pháp homing (0x6098) |
| 3. Quay đến Pn | Lệnh PP theo chiều của chu trình đến điểm teach, tốc độ = % của điểm × tốc độ jog cao, ramp theo Settings › Servo | Hết di chuyển, sai số ≤ 1/360 vòng | R03 sau T03, R02 |
| 4. Chờ ổn định | T02 (mặc định 300 ms) | — | — |
| 5. Đo | Lấy trung bình N lần đọc **mới** (mặc định 3) của amplifier đã chọn → Hn | Đủ N lần | R05 khi giá trị lỗi hoặc vượt dải, hoặc không có giá trị mới trong T08 |
| — | Lặp lại bước 3–5 cho P01, P02, P03, P04 | | |
| 6. Về vị trí làm việc | PP quay tiếp tới P05 (P01 nếu chưa teach P05), rồi method 35 đặt lại 0 (xem "Di chuyển") | | R04 khi method 35 hỏng; R08 khi vị trí gần hết dải 32 bit |
| 7. Đánh giá | `ΔH = max(H1..H4) − min(H1..H4)`. **OK** khi ΔH ≤ dung sai, nếu bật `limits` thì mọi Hn phải nằm trong [dưới, trên], và nếu bật so sánh master thì \|Hn − Mn\| ≤ dung sai master của Pn (điểm nào đặt 0 thì không xét). Ngược lại là **NG** | → bước 0 | — |

Đèn BUSY (Y2) và đèn hai nút start (Y8) sáng liên tục từ bước 1 đến hết bước 7; máy dừng thì cả hai tắt.

**Di chuyển: quay một chiều, vị trí chờ P05 là vị trí 0** (từ tối 2026-11-30, theo yêu cầu của bạn: vị trí chờ phải cố định cho người thao tác, và không quay ngược về).
- Mọi lần di chuyển của chu trình, chu trình master và ORG đi theo chiều của chu trình (chiều ngắn hơn từ P01 sang P02). Đích = vị trí teach + một số nguyên vòng, gần nhất theo chiều đó. Từ P04, trục quay tiếp sang P05 của vòng sau, không quay ngược.
  - Cần biết một vòng jig là bao nhiêu đơn vị: Settings › Servo đặt Unit = deg và Distance/Rev. Trên máy hiện tại một vòng = 36000 đơn vị (0x6092:1 = 36000). Thiếu cài đặt này thì trục dùng lệnh tuyệt đối thường, quay ngược như trước. `seq cfg` cho biết đang dùng chế độ nào.
  - Go to ở Manual › Teaching đi tới vị trí tương đương gần nhất, theo chiều nào ngắn hơn.
- **P05 luôn là 0.** P01–P04 tính từ vị trí chờ. Offset từ gốc cảm biến tới vị trí chờ được lưu riêng (machine store `rot_wrk`, xem trong `seq cfg`).
- **Lấy gốc** (chu trình đầu tiên sau khi bật máy, và mỗi lần ORG, khi `home on`):
  1. Board ghi phương pháp homing của cảm biến vào 0x6098 (mặc định là giá trị driver đang có, hiện là 19; đổi bằng `seq cfg homemethod <n>`), rồi homing bằng cảm biến.
  2. Quay tới vị trí chờ (offset từ gốc cảm biến).
  3. Chờ vị trí thực đứng yên đúng đích, rồi chạy homing **method 35**: vị trí thực thành 0. Sau đó ghi lại phương pháp của cảm biến vào 0x6098.
  - Chỉ ghi vào RAM của driver, không ghi EEPROM. Mỗi lần homing bằng cảm biến, board đều ghi lại phương pháp trước, nên một lần method 35 bị cắt ngang (Stop, EMG, mất điện board) không ảnh hưởng lần homing sau.
- **Đặt lại 0 ở cuối mỗi chu trình** (và cuối ORG), theo yêu cầu của bạn: trục đứng ở vị trí chờ, cách 0 đúng một số nguyên vòng, rồi chạy method 35 để ActualPos về 0. Nhờ vậy vị trí không tăng thêm 36000 sau mỗi chu trình.
  - Driver CL3B-EC là stepper vòng kín: khi đứng yên, vị trí đọc về có thể dao động một bước encoder (9 đơn vị), và có thể tới đích một lúc sau khi driver báo xong. Nếu method 35 chạy đúng lúc đọc lệch 9, gốc bị dịch 0,09°, và các lần dịch như vậy cộng dồn.
  - Vì vậy board chờ đến khi vị trí đọc về **đúng bằng** đích liên tục 100 ms (5 chu kỳ 20 ms) mới đặt 0. Không đạt trong 1 s thì bỏ qua lần đó (gốc không dịch); chu trình sau sẽ thử lại.
  - Để giới hạn sai số nếu vẫn có, cứ 1000 chu trình thì chu trình kế tiếp lấy gốc lại từ cảm biến (khoảng 3 s). Cũng lấy gốc lại khi vị trí vượt 1000 vòng (khi đã tắt đặt 0, hoặc nhiều lần bị bỏ qua).
  - Tắt việc đặt 0 cuối chu trình: `seq cfg preset off` (bật lại: `preset on`). `seq cfg` cho biết đang bật hay tắt, và đã bao nhiêu chu trình kể từ lần homing bằng cảm biến.
  - Khi `home off` (bàn thử) mà việc đặt 0 bị tắt, vị trí tăng đến gần giới hạn 32 bit (khoảng 59000 vòng) thì báo R08.
- **Đổi vị trí chờ:** teach P05 ở chỗ mới (Manual › Teaching hoặc `seq work here`). P05 khác 0 nên máy báo "Work position P05 changed: press ORG". ORG lấy gốc từ cảm biến, quay tới chỗ mới, đặt 0 ở đó, và trừ cùng một lượng vào P01–P05, nên các vị trí kiểm tra vẫn ở đúng chỗ cũ trên jig và master M1–M4 vẫn dùng được. Khi `home off`, ORG quay tới P05 mới rồi đặt 0 tại đó.
  - P05 của firmware trước (ví dụ 12195, tính từ gốc cảm biến) được chuyển như vậy ở lần ORG đầu tiên.
- Vì ORG và chu trình đầu tiên luôn lấy gốc lại, lệnh servo on cũng được sửa: board gửi lại (xóa lỗi nếu driver đang lỗi, ngược lại servo on) mỗi 300 ms đến khi bật được, tối đa 3 s. Trước đây board chỉ gửi trong 40 ms đầu, nên khi driver còn báo lỗi 0x821B sau khi bật máy, chu trình hoặc ORG đầu tiên thường báo R02 "Servo on failed".
- Một yêu cầu start, master hoặc ORG gửi lúc máy không ở Idle (ví dụ `seq start` lúc đang có alarm) bị bỏ. Trước đây nó nằm chờ và chạy ngay sau khi Reset.
- **Thử trên máy ngày 2026-11-30** (có cảm biến gốc, `home on`, có chi tiết dưới đầu đo):
  - P01–P05 cũ: 20061 / 28053 / 39861 / 47925 / 12195 (P05 cách P04 chỉ 2,7°, nên với lệnh tuyệt đối trục phải quay ngược 357° mỗi chu trình).
  - ORG đầu tiên: homing cảm biến, tới 12195, đặt 0: P01–P05 thành 7866 / 15858 / 27666 / 35730 / 0, offset 12195. ORG mất khoảng 2,8–3,4 s.
  - Chu trình quay một chiều: **3,8 s** (trước đó 6,9 s với lệnh tuyệt đối). Độ cao H1–H4 giống trước khi đổi trong khoảng 0,01 mm, nên các vị trí kiểm tra không dịch chuyển.
  - Dời P05 thêm 900 đơn vị (9°) rồi ORG: P01–P04 trừ 900, offset 13095. Dời lại 35100 (−9°) rồi ORG: về đúng 12195 và 7866 / 15858 / 27666 / 35730.
  - Phát hiện khi thử: driver báo đã tới đích khi vị trí đọc về còn thiếu 9 đơn vị, rồi một lúc sau mới đúng; sau method 35, vị trí đọc về có lúc là 9 thay vì 0. Bản thử đầu đặt 0 ở cuối mỗi chu trình và đòi đúng 0 sau method 35, nên báo R04 "Position 9, not 0". Bản cuối chờ vị trí đứng đúng đích trước khi đặt 0, chấp nhận lệch tới 1° sau method 35, và chỉ đặt 0 sau khi homing bằng cảm biến.
  - Một bản trung gian chỉ đặt 0 sau khi homing bằng cảm biến. Theo yêu cầu của bạn, bản cuối đặt 0 ở cuối mỗi chu trình, có chờ vị trí đứng đúng đích 100 ms.
  - Bản cuối, 10 chu trình liên tiếp (chu trình đầu có homing bằng cảm biến, 7,1 s; các chu trình sau khoảng 3,8 s): lần nào `axis` cũng đọc **pos 0** sau chu trình, không lần nào phải bỏ qua việc đặt 0, không có cảnh báo lệch. ΔH ổn định 0,134–0,136 mm.
  - Chưa chạy đủ nhiều chu trình (hàng nghìn) để chắc rằng không có lệch cộng dồn. Có thể kiểm tra: sau nhiều chu trình, đo lại chi tiết master và so với M1–M4, hoặc xem vị trí chờ có còn trùng vạch trên jig không.
- Kết quả thử driver bên dưới vẫn đúng, giữ lại để tham khảo nếu sau này cần quay một chiều lại.
- **Driver không tự quay vòng vị trí được** (thử trên máy ngày 2026-11-30, CL3B-EC507):
  - ESI V1.08 không có 0x607B (Position range limit), 0x60F2 (Positioning option code), hay chế độ quay vòng như P06.54 / P06.63 của servo L5N/L3N.
  - Driver trả lời 0x607B khi đọc: ghi được 0 / 35999, đọc lại đúng. 0x60F2, 0x2654 và 0x2663 thì báo "object does not exist".
  - Đặt 0x607B = 0…35999 rồi quay thêm 1,5 vòng: 0x6064 vẫn tăng (720774 lên 774774), không quay về 0. Tắt rồi bật lại servo cũng vậy.
  - Ra lệnh PP tới 50000, ngoài khoảng đó: driver nhận đích nguyên giá trị và quay lùi khoảng 21 vòng tới 50000, không quay vòng, không kẹp.
  - Kết luận: driver lưu 0x607B nhưng không dùng. Việc đếm vòng phải do board làm, như mô tả ở trên. Đã ghi trả 0x607B về 0/0, chỉ ghi vào RAM, không lưu vào EEPROM.
- **Ghi lại vị trí thực vào driver** (thử ngày 2026-11-30):
  - Ghi thẳng 0x6064 hoặc 0x5011 (ESI ghi là chỉ đọc): driver trả abort 0x08000022 "không ghi được ở trạng thái thiết bị hiện tại", cả khi servo tắt lẫn khi servo bật.
  - **Homing method 35** (lấy vị trí hiện tại làm gốc): chạy được, trục không quay, 0x6064 về **0**. Nhưng driver **bỏ qua Home offset 0x607C**: đặt 0x607C = 13725 thì vị trí vẫn về 0, không về 13725. Vậy chỉ "preset" về 0 được.
  - Muốn preset về 0 mà các điểm teach vẫn đúng, trục phải đứng ở đúng một bội số của một vòng so với gốc cũ. Lần thử này đã khôi phục gốc theo cách đó: đưa trục tới vị trí thỏa điều kiện rồi chạy method 35. Gốc mới lệch gốc cũ 9 đơn vị (0,09°).
  - Thử preset lặp lại (2026-11-30): quay tiếp đúng 1 vòng tới 36000 ở 120 rpm rồi chạy method 35, 4 lần liền. Lần nào trước preset 0x6064 cũng đúng 36000, sau preset là 0. Xong trong dưới 150 ms, trục không xê dịch, không báo lỗi, lệnh PP kế tiếp chạy bình thường. Vì preset ở đúng bội số một vòng và trục dừng không lệch, gốc giữ nguyên. Nhưng trước đó từng có lần trục dừng lệch 1 xung (9 đơn vị). Preset ở lúc lệch như vậy sẽ nhét phần lệch vào gốc, và sai số cộng dồn qua các lần. Nếu dùng, chỉ nên preset khi vị trí thực đúng bằng đích.
- **Bàn thử lúc đầu chưa có cảm biến gốc** (đến tối 2026-11-30 thì homing bằng cảm biến đã chạy được trên máy): homing method 19 quay hơn 22 vòng mà không gặp công tắc, bit Home switch trong 0x60FD không lần nào bật, nên phải dừng tay. Khi `home on`, homing của chu trình đầu sau khi bật máy và của ORG sẽ báo R04 sau T07. Trên máy thật cần cảm biến gốc. Khi driver mất điện, vị trí của encoder tương đối bắt đầu lại từ chỗ trục đang đứng, nên không có gốc thì các điểm teach mất ý nghĩa.
- **Chưa chạy trên trục thật.**

**Kết quả:** đèn OK hoặc NG (Y0/Y1) giữ nguyên đến lần start sau. Sau một chu trình master thì không đèn nào sáng. Còi (Y9) kêu T04 khi NG. Bộ đếm tổng/OK/NG được lưu vào machine store sau mỗi 100 chu trình, hoặc 1 giờ sau lần lưu trước nếu có chu trình mới (người dùng, 2026-12-13: giảm số lần ghi flash). Mất điện có thể mất tối đa 99 chu trình chưa lưu; trước khi nạp firmware hoặc tắt máy có chủ ý, chạy `seq count save`.

**Dừng:**
- Nút Stop trên trang Main hoặc `seq stop` trong lúc chạy: trục dừng theo ramp, kết quả ABORTED, về bước 0.
- Nếu bật `hold on`: nhả một trong hai nút start trong lúc trục đang quay cũng dừng như vậy.

**ORG** (nút ORG trên trang Main, sau khi xác nhận; hoặc `seq org`), để đưa máy về trạng thái ban đầu:
- Lần lượt: servo on → lấy gốc (khi `home on`, kể cả khi trục đã homing: homing bằng cảm biến, tới vị trí chờ, method 35 đặt 0) → ở vị trí chờ P05 (P01 nếu chưa teach P05; không có điểm nào thì chỉ homing). Không đo, không tính OK/NG, không cộng bộ đếm, kết quả cuối giữ nguyên.
- Khi `home off`: nếu P05 vừa được teach lại thì quay tới đó và đặt 0; nếu không thì chỉ về vị trí chờ.
- Dùng được cả ở Auto lẫn Manual, nhưng chỉ khi máy đứng yên. Đang có alarm thì phải Reset trước.
- Cần PLC trả lời, EMG đã nhả, EtherCAT ở OP, có trục. Không cần đầu đo.
- Trong lúc chạy, Main hiện "ORG · Homing", "ORG · Homing: to work position" hoặc "ORG · Setting position 0", đèn BUSY sáng. Stop và EMG dừng ORG như dừng một chu trình. Lỗi trong lúc chạy ORG báo cùng các alarm R02/R04 như chu trình.
- **Chưa chạy trên trục thật.**

**So sánh với master** (2026-11-30):
- Mục đích: ngoài ΔH, mỗi độ cao Hn còn được so với độ cao Mn của **chi tiết master** đo ở cùng vị trí Pn. Lệch quá nhiều so với master thì NG. Cách này cũng bù được độ không phẳng riêng của jig ở từng vị trí.
- **Đo master:** đặt chi tiết master lên jig, bấm **Master** trên trang Main (hàng dưới cùng, cạnh Counters 0) rồi xác nhận, hoặc `seq master`. Máy chạy như một chu trình (P01 → P04 → vị trí làm việc) và lưu H1–H4 thành M1–M4 (machine store, khóa `rot_mst`, giữ qua reset). Không đánh giá OK/NG, không cộng bộ đếm, đèn OK/NG và còi không bật. Trang Main hiện "Master · P0n · …" trong lúc chạy, kết quả cuối là "Master", thẻ độ cao đổi tên thành M1–M4.
- Điều kiện chạy như START: ở Auto, máy Ready. Riêng lý do "No master: measure the master part" thì vẫn cho chạy master.
- Dừng (Stop, EMG) hoặc có alarm giữa chừng thì không lưu gì, master cũ giữ nguyên.
- **Dung sai master, riêng cho từng điểm** (từ 2026-11-30, thay cho một giá trị chung): Settings › Measuring, các dòng "P01 vs master M1 ± (0 = off)" … "P04 vs master M4", hoặc `seq cfg master <P01> <P02> <P03> <P04>` (mm), hay `seq cfg master <mm>` để đặt cùng một giá trị cho cả bốn điểm.
  - Chu trình NG khi một điểm Pn có \|Hn − Mn\| lớn hơn dung sai master của Pn. Điểm đặt 0 thì không so với master. Cả bốn điểm bằng 0 thì tắt so sánh, như trước.
  - Giá trị chung của firmware trước (một số cho mọi điểm) được tự chuyển thành cùng giá trị đó cho cả bốn điểm (machine store `rot_mst` phiên bản 2).
- Khi đã bật dung sai master mà chưa có master, máy báo Not ready "No master: measure the master part" và không cho start.
- Trên trang Main khi so sánh đang bật: tiêu đề thẻ là "Heights, vs master ±0.05 (mm)" (không có số ± khi bốn điểm đặt dung sai khác nhau), mỗi thẻ ghi tên điểm to cạnh giá trị ("H3 -15.36"), dòng chữ nhỏ bên dưới ghi vị trí, max/min và độ lệch so với master ("P03 · max +0.06"). Xong chu trình, nền ô H1–H4 có màu của kết quả: xanh khi điểm đó đạt, đỏ khi điểm đó gây NG (lệch master, ngoài giới hạn, hoặc là max/min khi ΔH vượt dung sai); chưa có kết quả thì xám. ΔH và dung sai ΔH ("Tol.") nằm ở cột riêng "Spread (mm)" bên cạnh (từ 2026-12-04). Dòng dưới kết quả NG cho biết vị trí lệch và dung sai của điểm đó, ví dụ "P03 -0.10 mm vs master ±0.05".
- Console `seq` in thêm "minus master" (Hn − Mn) cho mỗi Hn, có "(over)" khi lệch quá. `seq cfg` in M1–M4 và giờ đo.
- Thử trên board ngày 2026-11-30 (không có chi tiết, đầu đo đọc cố định −15,4000 mm, tạm `home off` vì bàn thử chưa có cảm biến gốc):
  - Bật sai lệch 0,05 mm khi chưa có master: Not ready "No master: measure the master part".
  - `seq master`: lưu M1–M4 = −15,4000, kết quả MASTER, bộ đếm không đổi.
  - Chu trình kế tiếp: OK, các Hn − Mn = 0.
  - Đặt tay M3 = −15,3000 (`seq cfg master set`): chu trình NG "off the master", H3 lệch −0,1000 (over), đèn NG sáng. Trang Main hiện đúng như mô tả ở trên.
  - Master còn nguyên sau khi reset board. `seq stop` giữa chu trình master: kết quả ABORTED, master không đổi.
  - Sau khi thử đã xóa master, tắt so sánh (`seq cfg master clear`, `seq cfg master off`) và bật lại `home on`.
- Thử dung sai riêng từng điểm trên board ngày 2026-11-30 (có chi tiết dưới đầu đo, tạm `home off` và dung sai ΔH 1 mm để chỉ phần master quyết định):
  - Master đặt tay = độ cao vừa đo, riêng M3 cộng thêm 0,08 mm. H3 − M3 đo được khoảng −0,079 mm.
  - Dung sai master 0,05 / 0,05 / 0,05 / 0,05: NG, H3 "(over)".
  - 0,05 / 0,05 / 0,10 / 0,05: OK.
  - 0,05 / 0,05 / 0 / 0,05 (P03 không xét): OK.
  - Ảnh chụp từ board: trang Settings › Measuring hiện đủ hai thẻ; trang Main hiện "per P" khi các điểm khác dung sai.
  - Sau khi thử đã trả lại cài đặt của bạn, đọc từ log của machine store: dung sai ΔH 0,2 mm, master M1–M4 = −15,4000 mm, dung sai master 0,2 mm cho cả bốn điểm, `home on`. Chỉ mất giờ đo của master (13:56), vì giá trị được nhập lại bằng `seq cfg master set`. Bốn chu trình thử được cộng vào bộ đếm (2 OK, 2 NG).

**Alarm:**
- Trục dừng (quick stop với R01 và R07), kết quả ERROR.
- Đèn BUSY nhấp nháy 1 Hz cho đến khi Reset.
- Còi kêu ngắt quãng trong T05 (mặc định 5 s) rồi im.
- Xóa bằng nút Reset trên trang Main hoặc `seq reset`. Với R01, phải nhả EMG trước. Riêng R07 tự hết khi PLC trả lời lại liên tục 1 s và EMG đã nhả (từ 2026-12-04).

| Mã | Nội dung |
|---|---|
| R01 | EMG trong lúc chạy (X0 = 0) |
| R02 | Lỗi trục: không servo on được, drive báo lỗi, không đúng vị trí, hoặc mất trục khỏi OP |
| R03 | Quá thời gian di chuyển (T03) |
| R04 | Homing hỏng hoặc quá T07 |
| R05 | Lỗi đọc độ cao: giá trị lỗi, vượt dải, "------", hoặc không có giá trị mới trong T08 |
| R07 | PLC không trả lời (hoặc, khi PLC có heartbeat D0001, heartbeat đứng yên) quá T06 |
| R08 | Vị trí trục gần hết dải 32 bit (chỉ khi `home off`, sau khoảng 59000 vòng): bấm ORG với `home on` |

R06 không còn dùng (xi lanh, cửa che đã bỏ cùng với các IO đó).

Ngoài ra vẫn có hai alarm từ phần USB: G01 (đầu đo không trả lời) và P01 (PLC không trả lời).

**Timer** (Settings › Time):

| Timer | Ý nghĩa | Mặc định | Khoảng |
|---|---|---|---|
| T01 | Cửa sổ hai nút start | 500 ms | 100–2000 |
| T02 | Dwell: chờ trước khi lấy giá trị đo (tên trên màn hình "Dwell before reading") | 300 ms | 0–10000 |
| T03 | Thời gian tối đa một lần di chuyển | 10000 ms | 500–60000 |
| T04 | Còi khi NG | 2000 ms | 0–10000 |
| T05 | Còi khi có alarm (kêu ngắt quãng rồi im) | 5000 ms | 0–60000 |
| T06 | Thời gian tối đa PLC không trả lời / heartbeat đứng yên | 1000 ms | 200–10000 |
| T07 | Thời gian tối đa homing | 30000 ms | 1000–60000 |
| T08 | Thời gian tối đa chờ một lần đọc mới | 2000 ms | 200–10000 |

**Cài đặt** (console `seq cfg`, lưu trong machine store). Trên HMI, ô **Settings › Measuring** (từ 2026-11-30; trước đó các dòng này nằm dưới timer ở Settings › Time) có hai thẻ:
- **Tolerances:** "Tolerance ΔH (max − min)", dung sai master của P01–P04, "Readings averaged".
- **Master part:** M1–M4. Sửa tay được; khi chưa có master thì hiện "—". Sau một chu trình master, các giá trị mới hiện ngay.
- Sửa bằng bàn phím số, lưu bằng nút Save.

Các lệnh console:

| Lệnh | Mặc định | Ý nghĩa |
|---|---|---|
| `seq cfg tol <mm>` | 0,0200 mm | Dung sai ΔH. **Giá trị tạm**, cần dung sai thật của chi tiết. Cũng đặt được trên Settings › Measuring |
| `seq cfg master <mm>` / `<P01> <P02> <P03> <P04>` / `off` | off | Dung sai master: \|Hn − Mn\| tối đa, một giá trị cho cả bốn điểm hoặc riêng từng điểm (0 = điểm đó không xét). Cũng đặt được trên Settings › Measuring |
| `seq cfg master set <M1> <M2> <M3> <M4>` | — | Nhập tay độ cao master (mm), thay cho đo master |
| `seq cfg master clear` | — | Xóa master đã lưu |
| `seq cfg limits <dưới> <trên>` / `off` | off | Giới hạn tuyệt đối cho từng Hn |
| `seq cfg samples <1–20>` | 3 | Số lần đọc lấy trung bình ở mỗi vị trí. Cũng đặt được trên Settings › Measuring |
| `seq cfg gauge <id>` | 00 | ID amplifier trên DL-RS1A |
| `seq cfg axis <tên>` | AX1 | Trục xoay |
| `seq cfg home on\|off` | on | Homing trước chu trình đầu tiên |
| `seq cfg hold on\|off` | off | Phải giữ hai nút trong lúc trục quay |
| `seq cfg plc on\|off` | on | `off`: thử trên bàn không có PLC, chỉ start bằng `seq start` |

## 3. IO list PLC XBM-DN32S

**Điện:**
- Nguồn PLC 24 VDC (20,4–28,8 V) [HW 4.3].
- **Đầu vào:** 16 điểm, 24 VDC, chọn được sink hoặc source, chung một COM. Khoảng 4 mA mỗi điểm (X0–X3 khoảng 7 mA). Bộ lọc mặc định 3 ms [HW 7.2.3].
- **Đầu ra:** 16 điểm transistor **sink**, 12/24 VDC, tối đa **0,2 A mỗi điểm** (2 A mỗi COM). Phải cấp nguồn 12/24 V riêng cho đầu ra: chân B01/B02 là +24 V, chân A01/A02 là COM [HW 7.3.3]. Tải trên 0,2 A (van, còi lớn) phải đi qua relay trung gian.
- Địa chỉ: đầu vào **P0000–P000F**, đầu ra **P0020–P002F** [HW 6.8, p. 6-12; 7.3.3].
- Theo IO list của bạn (2026-11-30). Tên trên trang IO monitor giống bảng dưới.

### Đầu vào

| Bit | Địa chỉ | Tên | Tiếp điểm | 1 nghĩa là | Ghi chú |
|---|---|---|---|---|---|
| X0 | P0000 | EMG | **NC (giả định)** | EMG đã nhả | Đứt dây cũng đọc là EMG. Nếu nút của bạn là NO, báo tôi đảo logic |
| X1 | P0001 | START_BUTTON #1 | NO | đang nhấn | Nút có đèn (đèn = Y8) |
| X2 | P0002 | START_BUTTON #2 | NO | đang nhấn | Nút có đèn (đèn = Y8) |
| X3–XF | P0003–P000F | Dự phòng | | | |

### Đầu ra

| Bit | Địa chỉ | Tên | Bật khi |
|---|---|---|---|
| Y0 | P0020 | LED OK | Kết quả OK, giữ đến lần start sau |
| Y1 | P0021 | LED NG | Kết quả NG, giữ đến lần start sau |
| Y2 | P0022 | LED BUSY | Đang chạy (sáng liên tục); alarm (nhấp nháy 1 Hz) |
| Y3–Y7 | P0023–P0027 | Dự phòng | |
| Y8 | P0028 | LED START_BUTTON | Đang chạy chu trình hoặc ORG (tắt khi dừng) |
| Y9 | P0029 | BUZZER | NG trong T04; alarm, kêu ngắt quãng trong T05 |
| YA–YF | P002A–P002F | Dự phòng | |

P0020 và P0021 là đầu ra phát xung tốc độ cao, chỉ chịu 0,1 A [HW 7.3.3]. LED OK và LED NG nằm ở hai chân này: kiểm tra dòng của đèn, đèn LED 24 V thường dưới 0,1 A.

## 4. Cổng nối tiếp và bảng thanh ghi Modbus

**Nối dây:** dùng cổng RS-232C tích hợp của XBM (kênh 1, các chân TD/RD/SG) [CNET 2.2, HW 4.2], không cần module XBL-C21A. Nối chéo 3 dây với cáp USB-RS232 (đầu DB9):
- PLC TD → chân 2 (RXD) của cáp;
- PLC RD → chân 3 (TXD) của cáp;
- PLC SG → chân 5 (GND).

Đây là cách nối chéo thông thường **(chưa kiểm tra trên hình của sổ tay)**. Dây dài tối đa khoảng 15 m.

**XG5000 › Basic parameters › Cnet, kênh 1 (RS-232C)** [CNET 4.3.1, 6.1.2]:

| Tham số | Giá trị |
|---|---|
| Chế độ | Modbus RTU server |
| Station | 1 (khớp `CONFIG_ROTARY_PLC_SLAVE`) |
| Tốc độ / data / parity / stop | **115200** / 8 / None / 1 (khớp Kconfig "Rotary app › PLC"; PLC của máy này, ảnh XG5000 ngày 2026-11-30). Data / parity / stop nằm ở tab Advanced |
| Modbus Settings › Word write area Address | **D0000**: holding register N = D(N). FC03/06/16 dùng vùng này |
| Modbus Settings › Bit write area Address | **M0000**: coil n = bit n của M000, tức M000n. FC01/05/15 dùng vùng này |
| Các vùng khác (bit read, word read) | Không dùng |

**Địa chỉ Modbus** (đánh số từ 0; board là master; Kconfig `ROTARY_PLC_READ_ADDR` = 0, `ROTARY_PLC_COIL_ADDR` = 0):

| Modbus | Vùng PLC | Chiều | Lệnh Modbus | Nội dung |
|---|---|---|---|---|
| Holding register 0 | D0000 | PLC → board | FC03 | Đầu vào: bit n = X_n (`MOV P000 D000`) |
| Holding register 1 | D0001 | PLC → board | FC03 | Tùy chọn: heartbeat PLC (tăng mỗi 100 ms). Nếu D0001 không đổi lần nào thì board không dùng nó, chỉ coi PLC còn sống khi PLC còn trả lời |
| Holding register 2 | D0002 | PLC → board | FC03 | Đầu ra PLC đang xuất (`MOV P002 D002`). Board hiển thị bên cạnh word đầu ra nó yêu cầu |
| Coil 0–15 | M0000–M000F | board → PLC | **FC05** (write single coil) | Đầu ra Y0–YF (`MOV M000 P002`) |

**Cách board ghi coil:** sau khi đọc D0000–D0002, board ghi bằng FC05 những coil có giá trị khác với lần ghi trước. Khi vừa kết nối (hoặc kết nối lại), board ghi đủ 16 coil. Ngoài ra, mỗi lần trao đổi board ghi lại thêm một coil theo vòng, nên coil nào bị thay đổi từ nơi khác sẽ được sửa lại trong vòng 16 lần trao đổi (khoảng 1 s).

Mỗi lần trao đổi (mặc định 50 ms) ở 115200 bit/s: FC03 3 register và mỗi FC05 mất khoảng 1-2 ms truyền, cộng thời gian PLC trả lời (chưa đo).

**Tùy chọn:** `CONFIG_ROTARY_PLC_WRITE_COUNT` = 5 cho board ghi thêm D0010–D0014 bằng FC16 mỗi lần trao đổi. Mặc định là 0 (không ghi).

| Register | Word | Nội dung |
|---|---|---|
| 10 | D0010 | Word đầu ra (giống coil) |
| 11 | D0011 | Heartbeat board, dùng cho watchdog ở mục 5 |
| 12 | D0012 | Kết quả: 0 chưa có, 1 OK, 2 NG, 3 lỗi, 4 bị dừng, 5 đã lưu master, 10 đang chạy |
| 13 | D0013 | ΔH của chu trình cuối, µm (có dấu, giới hạn ±32767) |
| 14 | D0014 | Số chu trình (16 bit thấp) |

## 5. Chương trình PLC (XG5000)

Chương trình của bạn (2026-11-28) gồm ba lệnh, cùng điều kiện luôn đúng (cờ `_ON`):

```
MOV  P000  D000      ; đầu vào P0000-P000F -> D0000 (board đọc)
MOV  M000  P002      ; coil M0000-M000F (board ghi) -> đầu ra P0020-P002F
MOV  P002  D002      ; đầu ra P0020-P002F -> D0002 (board đọc lại)
```

**Điểm cần lưu ý:**
- Với chương trình này, nếu board treo hoặc mất nguồn, PLC giữ nguyên đầu ra cuối cùng, chẳng hạn đèn BUSY vẫn sáng hoặc còi vẫn kêu. Trục thì không quay nữa, vì nó chỉ chạy theo lệnh của board, còn driver tự tắt khi mất EtherCAT.
- Nếu muốn PLC tự tắt đầu ra khi mất board, đặt `CONFIG_ROTARY_PLC_WRITE_COUNT` = 5 rồi thêm watchdog trên D0011. **Gốc thời gian của timer chưa kiểm tra.**

```
(D0011 <> D0021)     MOV  D0011  D0021  ; board còn sống: nhớ giá trị
                     RST  T0000
(D0011 =  D0021)     TON  T0000  10     ; không đổi 1 s (timer 100 ms) -> mất board
(NOT T0000)          MOV  M000   P002   ; thay cho lệnh MOV M000 P002 ở trên
(T0000)              MOV  h0004  P002   ; mất board: chỉ bật LED BUSY (Y2)
```

- Heartbeat PLC (tùy chọn): `(sườn lên _T100MS) INC D0001`. Khi có heartbeat, nếu PLC chuyển sang STOP nhưng cổng Cnet vẫn trả lời, board vẫn nhận ra (sau T06).

## 6. Thử

- **Chưa có PLC:** `seq cfg plc off`, rồi `seq start`. Vẫn cần trục ở OP, đầu đo trả lời, và đã teach P01–P04.
- **Có PLC:**
  - `plc` in D0000–D0002. Nhấn từng nút và xem bit tương ứng đổi.
  - `seq out <hex>` (chỉ khi máy đứng yên) đặt word đầu ra để thử từng đèn và còi. Ví dụ `seq out 0001` bật LED OK (Y0), `seq out 0200` bật còi (Y9). `seq out off` trả đầu ra về cho trình tự. Cách khác: chuyển Manual, rồi dùng force trên trang IO monitor.
  - `seq` in word đầu ra yêu cầu (M000) cạnh word đọc lại (D0002). Hai số phải bằng nhau.
- `seq` in trạng thái, H1–H4, ΔH, kết quả và bộ đếm.
- **Ngày 2026-11-28**, trên board không có trục, PLC hay đầu đo:
  - Trình tự chạy và báo đúng lý do chưa sẵn sàng: "PLC not answering"; ở chế độ `plc off` là "EtherCAT not in OP".
  - Word đầu ra là 0x0002 (đèn vàng nhấp nháy, theo bản đồ IO cũ); `seq out 0011` đổi được word này.
- **Ngày 2026-11-30:** bản đồ IO mới (EMG, hai nút start, LED OK/NG/BUSY/START, còi). Đã build và chạy trên board.
  - PLC trả lời ở 115200: hơn 1000 lần trao đổi, không lần nào lỗi. D0000 = 0x0001, tức EMG = 1 khi không nhấn, khớp với giả định NC.
  - Lần thử đầu: PLC nhận FC05, nhưng D0002 vẫn là 0, vì chương trình PLC chưa có lệnh đọc lại đầu ra. Sau khi bạn thêm lệnh đó vào chương trình PLC:
    - mỗi đầu ra (`seq out` 0001, 0002, 0004, 0100, 0200, rồi 0000) đọc về D0002 đúng bằng word đã ghi;
    - 3256 lần trao đổi, 2 lần lỗi, có lẽ lúc PLC đang được nạp chương trình.
  - Người dùng đã kiểm tra lại trên HMI và xác nhận OK (2026-11-30).
  - Test host đạt cả FC05.
  - **Chưa ghi coil vào PLC thật, chưa chạy một chu trình nào.**
