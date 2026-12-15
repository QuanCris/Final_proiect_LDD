# sbpipe – character device hoạt động như pipe

Bài tập lớn cuối học phần **Lập trình điều khiển thiết bị (ELT3297)**, học kỳ I năm học 2026–2027.

Sinh viên: Đặng Bá Quân – 23020863. Giảng viên hướng dẫn: TS. Hoàng Gia Hưng.

`sbpipe.ko` được phát triển từ driver `simplebuf` của Lab 5 (bài 5.3). Module tạo hai thiết bị
`/dev/sbpipe0` và `/dev/sbpipe1`. Mỗi thiết bị có ring buffer `capacity` byte, một mutex và hai
wait queue riêng. Nhiều tiến trình đọc/ghi cùng lúc mà không mất byte, không đọc trùng và không
trộn lẫn dữ liệu của các lần ghi tối đa 64 byte. Driver hỗ trợ đọc/ghi chặn, `O_NONBLOCK`, `poll()`
và trả `-ERESTARTSYS` khi tiến trình đang ngủ nhận signal.

## Cấu trúc thư mục

```
driver/sbpipe.c       mã nguồn driver
driver/Kbuild         khai báo obj-m, cờ SBPIPE_BUG (bản lỗi dùng để kiểm chứng bộ test)
driver/Makefile       gọi kbuild với đúng compiler đã build kernel
tests/func_test.c     test chức năng TC02–TC13, TC15, TC17 (C + pthreads)
tests/stress_test.c   stress test nhiều luồng, dữ liệu tự kiểm chứng (TC16)
tests/common.h        hàm dùng chung
run_tests.sh          script duy nhất chạy toàn bộ bộ test, mã thoát 0 khi tất cả đạt
vm/start_vm.sh        khởi động máy ảo Ubuntu 26.04 bằng QEMU (cloud image + cloud-init)
logs/                 log lần chạy cuối: correct/, bug1/, bug2/
```

## Nền tảng đã kiểm thử

| Thành phần | Giá trị |
|---|---|
| Máy ảo | Ubuntu 26.04.1 LTS server cloud image, x86-64, QEMU 10.2.1 (`-smp 4 -m 4096`) |
| Kernel | `7.0.0-48-generic` (Ubuntu 7.0.0-48.48, upstream 7.0.14), `PREEMPT_DYNAMIC` |
| CPU | 4 vCPU |
| Compiler | `x86_64-linux-gnu-gcc` 15.2.0 (cùng compiler đã build kernel) |

## Chuẩn bị máy ảo (tùy chọn)

Trên host Linux/WSL2 có `qemu-system-x86_64`:

```bash
mkdir -p ~/ldd_final/vm && cd ~/ldd_final/vm
wget https://cloud-images.ubuntu.com/releases/resolute/release/ubuntu-26.04-server-cloudimg-amd64.img
VM_DIR=$PWD bash /đường/dẫn/repo/vm/start_vm.sh      # chạy ở foreground, console -> console.log
ssh -i id_vm -p 2223 student@127.0.0.1               # ở terminal khác
```

Script tự tạo khóa SSH, ổ overlay `qcow2` và seed cloud-init (user `student`, hostname `uetsys`).
Có quyền ghi `/dev/kvm` thì dùng KVM, nếu không thì dùng TCG đa luồng (mỗi vCPU một thread của host).

Trong máy ảo cài công cụ biên dịch:

```bash
sudo apt-get install -y build-essential dwarves linux-headers-$(uname -r) strace
```

## Biên dịch

```bash
make            # = make -C driver && make -C tests
```

Hoặc từng phần:

```bash
make -C driver              # sbpipe.ko
make -C driver W=1          # bật thêm cảnh báo của kbuild (vẫn 0 cảnh báo)
make -C tests               # func_test, stress_test
```

## Nạp, dùng thử và gỡ module

```bash
sudo insmod driver/sbpipe.ko                 # capacity mặc định 4096
# sudo insmod driver/sbpipe.ko capacity=128  # thay cho dòng trên nếu muốn dung lượng khác (64..1048576)
ls -l /dev/sbpipe0 /dev/sbpipe1
cat /sys/module/sbpipe/parameters/capacity

sudo chmod 666 /dev/sbpipe0
exec 3>/dev/sbpipe0                          # mở writer trước, nếu không cat nhận EOF ngay
cat /dev/sbpipe0 3>&- &                      # reader ngủ chờ dữ liệu (đóng fd 3 trong cat,
reader=$!                                    #  để cat không tự giữ một writer)
echo hello >&3                               # reader in "hello"
exec 3>&-                                    # writer cuối đóng -> cat nhận EOF và thoát
wait "$reader"
sudo rmmod sbpipe
```

## Chạy toàn bộ bộ test

```bash
sudo ./run_tests.sh                    # mã thoát 0 khi tất cả test case đạt
sudo STRESS_SECONDS=120 ./run_tests.sh # kéo dài stress test (mặc định 60 s)
```

Script biên dịch lại driver và test (kiểm tra 0 cảnh báo), nạp module, chạy lần lượt TC01–TC18,
ghi dấu `sbpipe-test[RUN_ID]: [TCxx] begin/end` vào kernel log và coi bất kỳ dòng `Oops`, `BUG:`,
`WARNING:`, `scheduling while atomic`, `blocked for more than`… xuất hiện trong lúc chạy một test
là test đó không đạt. Kết quả ghi vào `logs/correct/`:

- `test_run.log` – toàn bộ output của lần chạy
- `dmesg_suite.log` – kernel log giữa hai dấu `suite begin`/`suite end`
- `dmesg.log` – toàn bộ `dmesg` sau lần chạy
- `stress0.log`, `stress1.log`, `tc11.strace`, `build_*.log`

| Test | Yêu cầu | Nội dung |
|---|---|---|
| TC01 | Cấu trúc 1, 2 | biên dịch 0 cảnh báo, nạp module, hai node tự động, major động |
| TC02 | Cấu trúc 4 | `lseek`/`pread`/`pwrite` trả `ESPIPE` |
| TC03 | read có dữ liệu | FIFO, tối đa số byte yêu cầu, byte đã đọc bị xóa |
| TC04 | read/write, bất biến | ring buffer quay vòng, chứa đúng `capacity` byte |
| TC05 | read rỗng, còn writer | read ngủ (trạng thái `S`) cho tới khi có dữ liệu |
| TC06 | read rỗng, hết writer | trả 0; writer cuối đóng đánh thức reader |
| TC07 | write còn chỗ | lưu nhiều nhất có thể, trả số byte đã lưu |
| TC08 | write buffer đầy | write ngủ cho tới khi reader giải phóng chỗ |
| TC09 | write ≤ 64 byte | không ghi một phần, 8 writer đồng thời không xen kẽ |
| TC10 | O_NONBLOCK | read/write trả `EAGAIN` |
| TC11, TC11b | signal | `EINTR` khi không có `SA_RESTART`, tự gọi lại khi có; strace thấy `ERESTARTSYS` |
| TC12 | con trỏ user lỗi | `EFAULT`, buffer không đổi (cả khi dữ liệu vắt qua biên mảng) |
| TC13 | poll | `POLLIN`/`POLLOUT` đúng trạng thái, poll chặn được đánh thức |
| TC14 | rmmod | bị từ chối khi còn file mở; đóng hết thì gỡ sạch |
| TC15 | Cấu trúc 3 | hai thiết bị độc lập, tham số `capacity` |
| TC16 | Tính đúng đắn 1 | 4 writer + 4 reader × 2 thiết bị, 60 s, dữ liệu tự kiểm chứng |
| TC17 | Tính đúng đắn 2 | không ngủ khi giữ lock phía đánh thức cần (ping-pong, write khi reader ngủ) |
| TC18 | Tính đúng đắn 3 | toàn bộ `dmesg` của lần chạy không có Oops/BUG/WARNING |

## Kiểm chứng bộ test bằng driver lỗi

`driver/sbpipe.c` có hai lỗi cố ý, chỉ bật khi biên dịch với `SBPIPE_BUG`:

```bash
sudo ./run_tests.sh --bug 1   # read()/write() không lấy mutex  -> logs/bug1/
sudo ./run_tests.sh --bug 2   # read() ngủ khi vẫn giữ mutex     -> logs/bug2/
```

Script copy mã nguồn sang `build/bugN/`, biên dịch với `SBPIPE_BUG=N` rồi chạy cùng bộ test. Cả hai
lần chạy đều có test không đạt và trả mã thoát khác 0 (chi tiết trong `logs/bug1`, `logs/bug2`).

## Kết quả lần chạy chính thức

Máy ảo QEMU (TCG đa luồng, 4 vCPU), Ubuntu 26.04.1 LTS, kernel `7.0.0-48-generic`:

| Driver | Đạt | Test không đạt | Mã thoát |
|---|---|---|---|
| chuẩn | 19/19 | – | 0 |
| `--bug 1` | 14/19 | TC09, TC14, TC16, TC17, TC18 | 1 |
| `--bug 2` | 11/19 | TC05, TC06, TC09, TC11, TC11b, TC14, TC16, TC17 | 1 |
