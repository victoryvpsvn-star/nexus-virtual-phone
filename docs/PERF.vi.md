# Nexus Android Emulator — Hướng dẫn tối ưu độ mượt (v3.1)

> **"Mượt" là gì trong v3.1?** Phiên bản 3.1 tập trung vào một chủ đề duy nhất: **độ mượt** —
> chạm xuống nhanh hơn, chụp màn hình nhanh hơn, máy ảo được tune sẵn mượt hơn trên cả hai
> backend (Hyper-V và QEMU). Tài liệu này giải thích từng cải tiến nằm ở đâu, bật/tắt thế nào,
> chọn profile ra sao — và cách **tự đo trên chính máy của bạn**, vì con số thật luôn phụ thuộc
> phần cứng. Nexus chỉ đưa khoảng ước lượng thực tế, không hứa benchmark phòng lab.

Tài liệu liên quan: [TREO_GUIDE.vi.md](TREO_GUIDE.vi.md) (treo máy lâu dài) ·
[HYPERV.vi.md](HYPERV.vi.md) (backend Hyper-V) · [README](../README.md).

---

## Mục lục

1. [Tổng quan](#1-tổng-quan)
2. [Input Turbo (sendevent)](#2-input-turbo-sendevent)
3. [Screenshot nhanh](#3-screenshot-nhanh)
4. [Fast Shell Channel](#4-fast-shell-channel)
5. [Chọn profile](#5-chọn-profile)
6. [Tuning Hyper-V (v3.1)](#6-tuning-hyper-v-v31)
7. [Tuning QEMU (Linux)](#7-tuning-qemu-linux)
8. [Mẹo tổng hợp](#8-mẹo-tổng-hợp)
9. [Số đo nhanh](#9-số-đo-nhanh)

---

## 1. Tổng quan

v3.1 rút ngắn khoảng thời gian "gõ lệnh → máy ảo phản hồi" ở ba chỗ bạn cảm nhận rõ nhất: chạm
màn hình, chụp màn hình và chạy macro.

| Thao tác | Trước (v3.0) | Sau (v3.1) | Nhờ đâu |
|---|---|---|---|
| **Tap** — từ lúc gõ lệnh đến lúc máy ảo nhận chạm | ~400 ms | **~40–80 ms** | Input Turbo: ghi thẳng sự kiện kernel bằng `sendevent` ([mục 2](#2-input-turbo-sendevent)) |
| **Chụp màn hình** | ~0,5–1 giây | **~0,15–0,3 giây** | `--fast`: bỏ khâu mã hóa PNG trong guest, ghi BMP thô ([mục 3](#3-screenshot-nhanh)) |
| **Macro 50 sự kiện** | ~25 giây | **~3–5 giây** | Turbo + fast shell channel ([mục 2](#2-input-turbo-sendevent), [mục 4](#4-fast-shell-channel)) |

Nói thẳng luôn (Nexus không nói quá):

- Đây là **ước lượng thực tế** trên cấu hình phổ thông — Core i5 / Ryzen 5, RAM 16 GB, SSD,
  1–2 máy ảo đang chạy — có mở app nền như lúc dùng thật, không phải số liệu phòng lab.
- **Số thật phụ thuộc máy của bạn**: CPU, đĩa, số máy đang chạy, trạng thái mạng guest. Hãy tự
  đo theo [mục 9](#9-số-đo-nhanh) thay vì tin hoàn toàn vào con số của tài liệu này.
- Cả ba cải tiến **mặc định bật sẵn** từ v3.1 — bạn không phải cấu hình gì thêm để mượt hơn
  v3.0.

## 2. Input Turbo (sendevent)

### Tap cũ chậm vì sao?

Đường tap cổ điển là: `nexus tap` → chạy `adb shell input tap <x> <y>`. Vấn đề nằm ở chữ
`input`: **bên trong máy ảo**, mỗi lệnh `input` khởi động một bộ máy Java (JVM) chỉ để bấm một
cái rồi vứt đi. Chi phí khởi động này cộng vào **mỗi lần chạm** — nên tap cũ ngốn cỡ vài trăm
mili-giây, kể cả khi bạn chạm vào chỗ trống trên màn hình chính.

### Turbo làm khác chỗ nào?

Turbo **bỏ hẳn lớp `input`**: Nexus ghi thẳng chuỗi sự kiện cảm ứng xuống thiết bị kernel
**evdev** của guest (dạng `/dev/input/eventX`) bằng lệnh `sendevent`, và gộp **trọn cú tap**
(chạm xuống → nhấc lên → đồng bộ EV_SYN) thành **một lệnh shell duy nhất** — chỉ còn đúng một
lần qua lại ADB, không khởi động JVM trong guest.

- **Tap**: chạm xuống + nhấc lên gộp trong 1 lệnh — máy ảo nhận gần như tức thì.
- **Swipe**: được **nội suy ~60 Hz** (mỗi ~16 ms một điểm trung gian) thay vì "dịch chuyển tức
  thời" từ điểm đầu tới điểm cuối — vuốt mượt như tay thật và game đọc được quỹ đạo trung gian.
- **Keep-alive và macro đều đi đường turbo** — macro 50 sự kiện từ ~25 giây xuống còn ~3–5 giây
  (ước lượng, xem [mục 1](#1-tổng-quan)).

### Bật / tắt

```bat
nexus turbo 1        :: xem trạng thái hiện tại
nexus turbo 1 on     :: bật (MẶC ĐỊNH từ v3.1)
nexus turbo 1 off    :: tắt — input quay về đường "input" cổ điển
```

### Tự fallback khi guest không hợp

Không phải bản Android-x86 nào cũng có thiết bị cảm ứng chuẩn để `sendevent` ghi vào. Nếu turbo
thất bại **3 lần liên tiếp** (guest không có thiết bị cảm ứng chuẩn...), Nexus **tự tắt turbo
cho phiên làm việc hiện tại** và fallback về đường `input` cổ điển — máy vẫn chạy bình thường,
chỉ không mượt bằng. Bạn không phải can thiệp gì; muốn kiểm tra lại thì chạy `nexus turbo <id>`
xem trạng thái.

### Khi nào nên tắt turbo?

Turbo chạm thẳng vào **kernel input** của máy ảo: chuỗi sự kiện nó sinh ra "chuẩn máy" — tọa độ
và thời gian không có nhiễu tự nhiên như bàn tay người. Nếu game bạn treo có **anti-cheat** kiểu
phát hiện input "quá chuẩn" (quá đều, quá nhanh so với người thật) và game đó nổi tiếng cờ đỏ —
hãy tắt:

```bat
nexus turbo 1 off
```

Tắt turbo không mất gì ngoài việc tap chậm trở lại mức v3.0; mọi tính năng khác giữ nguyên.

## 3. Screenshot nhanh

Chụp màn hình cổ điển trên Hyper-V đi qua `adb exec-out screencap -p`: guest phải **mã hóa PNG
ngay bên trong máy ảo** rồi mới chuyển file ra — khâu mã hóa này ăn phần lớn thời gian, và càng
chậm hơn khi CPU guest đang bận chạy game.

`--fast` đổi cách làm: đọc **khung hình thô (RGBA)** từ guest rồi **đóng gói BMP ngay trên máy
thật** — bỏ hoàn toàn khâu mã hóa PNG trong guest, nhanh hơn khoảng **2–4 lần** (ước lượng):

```bash
nexus screenshot 1 --fast      # BMP: nhanh nhất — dùng cho theo dõi định kỳ
nexus screenshot 1 shot.png    # PNG: mặc định, giữ nguyên để tương thích
```

- **Dùng khi nào:** theo dõi định kỳ (mỗi vài phút chụp một tấm xem game còn sống không), kiểm
  tra farm sáng ra — những chỗ cần nhiều tấm, liên tục.
- **Đổi lại:** BMP **không nén** nên file lớn hơn PNG cùng nội dung — chụp dồn dập cả đêm có
  thể ngốn vài GB đĩa; nhớ dọn file hoặc ghi đè.
- **PNG vẫn là mặc định** — mọi script/tool cũ đang đợi file `.png` không vỡ; chỉ thêm `--fast`
  khi bạn cần tốc độ.

## 4. Fast Shell Channel

Trước v3.1, **mỗi** lệnh input / keep-alive / macro lại spawn một `adb.exe` mới và mở một shell
mới trong guest. Trên Windows, chi phí spawn process mỗi lần không nhỏ — macro 50 sự kiện là
cộng dồn 50 lần như vậy.

Từ v3.1, Nexus giữ **một kết nối `adb shell` sống lâu** cho mỗi máy và **đẩy N lệnh qua đúng
kết nối đó** — spawn đúng một lần, dùng cho cả phiên. Hưởng lợi lớn nhất:

- **Macro** — 50 sự kiện liên tiếp không còn 50 lần khởi động adb.exe.
- **Keep-alive** — nhịp tiêm input nền mỗi 60 giây gần như miễn phí.
- **Input turbo** — lệnh `sendevent` cũng đi qua kênh này.

Kênh này chạy tự động phía dưới, không cần cấu hình gì cả.

## 5. Chọn profile

Profile quyết định máy ảo được ưu tiên tới mức nào trên máy thật — chọn lúc tạo máy:
`nexus create my-droid --profile <tên>`.

| Profile | CPU weight (Hyper-V) | Thêm gì | Dùng khi |
|---|---|---|---|
| `eco` | **50** | — | Máy yếu hoặc treo **nhiều máy cùng lúc** — nhường CPU cho máy khác và cho máy thật. |
| `balanced` *(mặc định)* | **100** | — | Mức chuẩn của Windows, dùng hàng ngày. |
| `performance` | **200** | CPU reserve **10%** + (QEMU) đĩa `cache=writeback` | Máy chính, game cần **mượt nhất có thể**. |
| `treo` | **100** | Trọn gói ổn định: watchdog, keep-alive, daily restart | **Ổn định tối đa** — treo qua đêm, farm nghiêm túc. |

**Lưu ý quan trọng về `performance` + `writeback` (backend QEMU):** `cache=writeback` ghi đĩa
nhanh hơn vì ghi vào bộ đệm trước, nhưng nếu **cúp điện / máy thật treo đột ngột**, file đĩa
`qcow2` có **nguy cơ hỏng nhỏ** (mất đoạn dữ liệu cuối chưa kịp ghi xuống đĩa). Vì vậy:

- Game cần mượt, máy chính, có UPS hoặc chấp nhận rủi ro → `performance`.
- **Farm nghiêm túc, treo qua đêm** → cứ để `treo` hoặc `balanced` — đĩa chạy `writethrough`,
  chậm hơn một chút nhưng an toàn dữ liệu khi mất điện đột ngột.

## 6. Tuning Hyper-V (v3.1)

Nexus áp tự động các tuning này cho máy Hyper-V lúc tạo và lúc áp lại cấu hình — bạn không phải
mở Hyper-V Manager chỉnh gì. Danh sách đầy đủ từ v3.1:

| Tuning | Có từ | Tác dụng |
|---|---|---|
| Tắt auto-checkpoint | v3.0 (giữ) | Checkpoint tự động (mặc định Windows 10 1903+) làm giảm hiệu năng — tắt hẳn. |
| RAM cố định, `DynamicMemory` off | v3.0 (giữ) | Không ballooning — RAM không co giãn gây giật (jitter). |
| Tắt legacy-compat processor mode | **mới v3.1** | CPU features của máy thật lộ trọn cho máy ảo — không "hạ cấp" CPU để tương thích di chuyển máy. |
| Tắt integration services **VSS** và **Guest Service Interface** | **mới v3.1** | Bớt rác nền trong guest: VSS (chụp snapshot volume) và copy file host→guest là hai thứ máy treo không dùng — Nexus đi đường ADB. |
| `DhcpGuard` / `RouterGuard` off | **mới v3.1** | Bớt lớp lọc gói trên NIC ảo — subnet NAT riêng tư của host không cần chống DHCP/router giả mạo. |

**Nói thẳng một lỗi cũ đã sửa:** script tuning của v3.0 dính lỗi cắt ngắn bộ đệm khiến **cả
script thành một lỗi parse PowerShell** — nghĩa là những dòng "giữ từ v3.0" trước đây **chưa
từng được áp trên máy nào**. v3.1 sửa lỗi đó, nên đây là lần đầu toàn bộ danh sách trên thật sự
chạy.

**Yêu cầu** (như mọi thao tác Hyper-V): Windows 10/11 **Pro / Enterprise / Education**,
**VT-x hoặc AMD-V** bật trong BIOS, terminal mở bằng **Administrator**. Kiểm tra đủ hay chưa:
`nexus hyperv status`.

## 7. Tuning QEMU (Linux)

Trên backend QEMU (mặc định trên Linux), v3.1 thêm các cờ mượt vào lệnh khởi động máy. Tất cả
đều **tự dò** — bạn không phải sửa file cấu hình nào:

- **`hpet=off`** — không giả lập bộ timer HPET cho guest; Android chuyển sang các nguồn clock
  nhẹ hơn của KVM, bớt lần thoát VM (VM exit) → thời gian chạy đều hơn, bớt giật.
- **`-cpu max`** — dưới KVM sẽ resolve thành đúng model CPU máy thật + đầy đủ tính năng KVM
  (gần như không khác `-cpu host`), nhưng vẫn boot được khi rơi vào fallback TCG (máy KVM
  hỏng) — `host` sẽ bị QEMU từ chối trong trường hợp đó
  — nhanh hơn rõ so với bộ CPU giả lập mặc định.
- **`virtio-rng-pci`** — thêm thiết bị số ngẫu nhiên paravirtual. Không có nó, Android có thể
  **đứng hình hồi đầu boot** vì kernel chờ nguồn entropy; có nó là boot đều, hết kẹt.
- **`aio=io_uring`** (QEMU ≥ 5.0 + KVM) — đường I/O đĩa hiện đại của Linux, overhead thấp hơn
  mô hình thread cũ. Nexus **tự dò**: nếu QEMU hoặc kernel không hỗ trợ thì **tự tắt** về đường
  cũ — im lặng, không lỗi, không cần bạn làm gì.
- **`cache=writeback`** — **chỉ** áp khi máy chạy profile `performance`, kèm đánh đổi rủi ro như
  [mục 5](#5-chọn-profile). Các profile khác giữ `writethrough` an toàn.

## 8. Mẹo tổng hợp

Toàn bộ là **gợi ý**, không phải lệnh bắt buộc — chọn thứ hợp với máy bạn:

1. **Headless + `--fast` thay cho VNC** — khi chỉ cần biết "máy còn sống và đang ở màn hình
   nào", `nexus screenshot <id> --fast` rẻ hơn hẳn việc mở VNC viewer canh máy.
2. **RAM 4 GB cho Android 9/11** — game nặng chạy thoải mái ở 4096 MB; máy treo app nhẹ thì hạ
   xuống 2048/1536 theo bảng trong
   [TREO_GUIDE.vi.md](TREO_GUIDE.vi.md#3-bảng-cấu-hình-đề-xuất-theo-số-máy).
3. **Đĩa máy ảo để trên SSD** — qcow2/VHDX là file thưa; nhiều máy cùng đọc ghi trên HDD là điểm
   nghẽn số một của farm.
4. **Đừng chạy quá nhiều máy "nóng"** — nhiều hơn **số core vật lý − 2** (máy 8 core → tối đa
   ~6 máy performance cùng lúc) là tự làm nghẽn CPU; máy treo nhẹ có thể dày hơn.
5. **Loại trừ thư mục instances khỏi Windows Defender real-time scan** *(gợi ý tùy chọn — cân
   nhắc rủi ro bảo mật trước khi làm)*: khi nhiều máy cùng ghi đĩa, lớp quét real-time làm I/O
   chậm rõ rệt:

   ```powershell
   Add-MpPreference -ExclusionPath "$env:LOCALAPPDATA\NexusAndroidEmulator"
   ```

## 9. Số đo nhanh

Đừng tin con số của ai (kể cả của tài liệu này) — đo trên máy bạn, mất chừng một phút.

**Linux (bash):**

```bash
nexus turbo 1 off
time nexus tap 1 500 500        # lặp 3–5 lần lấy trung bình = tap cổ điển
nexus turbo 1 on
time nexus tap 1 500 500        # lặp 3–5 lần lấy trung bình = tap turbo

time nexus screenshot 1 --fast  # tốc độ screenshot nhanh
```

**Windows PowerShell (không có `time`, dùng `Measure-Command`):**

```powershell
Measure-Command { nexus tap 1 500 500 }
Measure-Command { nexus screenshot 1 --fast }
```

Vài mẹo để đo ra con số có ý nghĩa:

- Đo **sau khi máy boot xong hẳn** (đã vào được launcher) — đừng đo lúc máy đang khởi động.
- **Lặp 3–5 lần lấy trung bình** — lần đầu luôn chậm hơn vì ADB phải "làm nóng" kết nối.
- Đo cả cụm macro: `time nexus macro play 1 <tên-macro> 1` trước và sau khi bật turbo.

---

*Độ mượt không phải một con số quảng cáo — nó là tổng của nhiều cải tiến nhỏ cộng lại. Hãy tự
đo trên máy của mình và giữ lại cấu hình nhanh nhất cho đúng workload của bạn. Chúc farm mượt!*
