# luckfox/e907: EtherCAT trên nhân E907 của T153

Firmware FreeRTOS cho nhân RISC-V E907 của Luckfox Lume (AMP; Linux trên A7 giữ HMI). Bước 1: gửi và nhận khung EtherCAT thô trên GMAC1 (`eth1`) mỗi 1 ms. Bước 2: SOEM chạy trên E907 (lệnh `scan`, `brd`, `stats`). Chi tiết và kết quả đo ở `docs/LUCKFOX_LUME.md` mục 5.

| File | Việc |
|---|---|
| `src/ehmi_e907.c` | Task `ehmi` trên E907: endpoint RPMsg `ehmi`, phân lệnh; lệnh `run` đo RTT và chu kỳ (bước 1) |
| `src/ehmi_soem.c` | Lệnh dùng SOEM: `scan`, `brd` (tách riêng vì OSAL của SOEM và của SDK không chung file được) |
| `soem/` | Port SOEM cho E907: `oshw_e907.c` (GMAC1 qua `hal_dwmac`), `osal_e907.c`, header thay thế, `Makefile` Kbuild. Dùng chung `nicdrv.c`, `ec_config.c`, `pdo_layout.c` của `firmware/components/soem/port` |
| `install_sdk.sh` | Chạy trong container SDK (user `build`): tạo project `t153_e907_ehmi` từ demo, chép nguồn, `build` thì gọi `lunch_rtos` + `mrtos` |
| `test_loopback.sh` | Chạy trên board, tách khỏi SSH: đưa `eth1` xuống, chạy E907 với danh sách lệnh (`bmcr 0x6100` = PHY 2 loopback), ghi `/tmp/e907_test.log`, rồi trả lại như cũ |

Build (trong container `lume-build`, repo, hoặc ít nhất `luckfox/e907` và `firmware/components/soem`, đã chép vào `/tmp/e907x`):

```
docker exec -u build lume-build bash /tmp/e907x/luckfox/e907/install_sdk.sh /tmp/e907x/luckfox/e907 /tmp/e907x/firmware/components/soem build
# -> /work/Lume-sdk/rtos/lichee/rtos/build/t153_e907_ehmi/img/rt_system.elf
```

Trên board:

```
cp rt_system.elf /lib/firmware/ehmi_e907.elf
LOAD=1 setsid sh test_loopback.sh "bmcr 0x6100" "run 3000" "run 40000" "regs" </dev/null >/dev/null 2>&1 &
setsid sh test_loopback.sh "bmcr 0x6100" "info" "info" "brd" "scan" "stats" </dev/null >/dev/null 2>&1 &   # SOEM
# khoảng 1 phút sau: cat /tmp/e907_test.log
```

Chạy tay, khi không cần `eth1`:

```
echo ehmi_e907.elf > /sys/class/remoteproc/remoteproc0/firmware
echo start > /sys/class/remoteproc/remoteproc0/state
echo ehmi > /sys/class/rpmsg/rpmsg_ctrl-e907_rproc@1a00000/open    # tạo /dev/rpmsgN
cat /dev/rpmsg1 & echo info > /dev/rpmsg1
echo stop > /sys/class/remoteproc/remoteproc0/state
```

`amp_rv0.bin` (demo của SDK) không bị đụng tới. Tên firmware của remoteproc trở về mặc định khi khởi động lại.
