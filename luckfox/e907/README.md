# luckfox/e907: EtherCAT trên nhân E907 của T153

Firmware FreeRTOS cho nhân RISC-V E907 của Luckfox Lume (AMP; Linux trên A7 giữ HMI). Bước 1 là bản thử: gửi và nhận khung EtherCAT trên GMAC1 (`eth1`) mỗi 1 ms. Chi tiết và kết quả đo ở `docs/LUCKFOX_LUME.md` mục 5.

| File | Việc |
|---|---|
| `src/ehmi_e907.c` | Task `ehmi` trên E907: GMAC1 qua driver `hal_dwmac` của SDK, endpoint RPMsg `ehmi`, lệnh `run` đo RTT và chu kỳ |
| `install_sdk.sh` | Chạy trong container SDK (user `build`): tạo project `t153_e907_ehmi` từ demo, chép nguồn, `build` thì gọi `lunch_rtos` + `mrtos` |
| `test_loopback.sh` | Chạy trên board, tách khỏi SSH: đưa `eth1` xuống, cho PHY 2 loopback, chạy E907, ghi `/tmp/e907_test.log`, rồi trả lại như cũ |

Build (trong container `lume-build`, nguồn đã chép vào `/tmp/ehmi_e907`):

```
docker exec -u build lume-build bash /tmp/ehmi_e907/install_sdk.sh /tmp/ehmi_e907/src build
# -> /work/Lume-sdk/rtos/lichee/rtos/build/t153_e907_ehmi/img/rt_system.elf
```

Trên board:

```
cp rt_system.elf /lib/firmware/ehmi_e907.elf
LOAD=1 setsid sh test_loopback.sh "bmcr 0x6100" "run 3000" "run 40000" "regs" </dev/null >/dev/null 2>&1 &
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
