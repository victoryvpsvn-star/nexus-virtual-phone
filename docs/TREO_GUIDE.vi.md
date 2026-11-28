# Hướng Dẫn Treo Máy — Nexus Android Emulator 3.0.0

> **Treo máy là gì?** Là để máy ảo Android chạy game/app **liên tục nhiều giờ, nhiều ngày** mà bạn
> không cần ngồi canh: mở nòng, để qua đêm, hôm sau vào lấy kết quả. Nexus được thiết kế riêng cho
> kiểu dùng này — watchdog canh máy 24/7, máy bị crash thì tự khởi động lại, app bị "đứng hình vì
> nghĩ bạn không chạm màn hình" thì có keep-alive chống idle.

Tài liệu này viết cho người dùng thực tế, không cần biết lập trình. Làm theo từng bước là treo
được máy.

---

## Mục lục

1. [Checklist chuẩn bị](#1-checklist-chuẩn-bị)
2. [Quy trình tạo máy treo chuẩn (từng bước)](#2-quy-trình-tạo-máy-treo-chuẩn-từng-bước)
3. [Bảng cấu hình đề xuất theo số máy](#3-bảng-cấu-hình-đề-xuất-theo-số-máy)
4. [Từng cơ chế ổn định hoạt động thế nào](#4-từng-cơ-chế-ổn-định-hoạt-động-thế-nào)
5. [Lệnh thường dùng hằng ngày](#5-lệnh-thường-dùng-hằng-ngày)
6. [Mẹo tiết kiệm RAM](#6-mẹo-tiết-kiệm-ram)
7. [Xử lý sự cố](#7-xử-lý-sự-cố)
8. [Treo với backend Hyper-V (v3)](#8-treo-với-backend-hyper-v-v3)

---

## 1. Checklist chuẩn bị

Trước khi treo máy, kiểm tra đủ 4 mục này (chạy `nexus doctor` là biết ngay thiếu gì):

> **Từ v3.0.0:** nếu bạn dùng **Windows 10/11 Pro/Enterprise/Education** thì máy mới mặc định chạy
> trên backend **Hyper-V** — **không cần cài QEMU nữa** (chỉ cần bật Hyper-V, chạy terminal quyền
> Administrator và vẫn phải cài ADB). Xem hướng dẫn chi tiết:
> **[HYPERV.vi.md](HYPERV.vi.md)**. Mục QEMU bên dưới chỉ bắt buộc với Linux và với máy tạo bằng
> `--backend qemu`.

- [ ] **QEMU đã cài** *(chỉ cần cho backend QEMU — Linux mặc định, Windows nếu bạn chọn)* —
  Windows: `choco install qemu` hoặc tải installer tại
  <https://qemu.weilnetz.de/w64/> rồi thêm `C:\Program Files\qemu` vào PATH.
  Linux: `sudo apt install qemu-system-x86 qemu-utils`.
- [ ] **ADB đã cài** — tải Android platform-tools tại
  <https://developer.android.com/tools/releases/platform-tools>, giải nén, thêm vào PATH.
- [ ] **Có file ISO Android-x86** — khuyên dùng `android-x86_64-9.0-r2.iso` từ
  <https://www.android-x86.org/download> (BlissOS cũng chạy được). Tải về xong nên kiểm tra
  sha1/md5 đúng như trang chủ ghi để tránh file hỏng.
- [ ] **Đã bật ảo hóa trong BIOS / hệ điều hành** —
  - Vào BIOS bật **VT-x** (Intel) hoặc **AMD-V** / **SVM** (AMD).
  - Windows: bật thêm tính năng **Windows Hypervisor Platform (WHPX)** để QEMU chạy tốc độ đầy đủ
    (xem [INSTALLATION.md](INSTALLATION.md)). Không có WHPX thì QEMU chạy bằng TCG (giả lập mềm) —
    vẫn treo được nhưng chậm hơn nhiều.
  - Linux: gõ `ls -l /dev/kvm` — nếu thấy file này và user của bạn có quyền đọc/ghi là đạt.

Chạy `nexus doctor` — bạn muốn thấy các dòng đều báo **OK**: với backend QEMU là QEMU, qemu-img,
ADB và acceleration; với backend Hyper-V (Windows) là Hyper-V, quyền admin và ADB.

## 2. Quy trình tạo máy treo chuẩn (từng bước)

**Bước 1 — Đưa ISO vào Nexus:**

```bash
nexus image import /duong-dan/android-x86_64-9.0-r2.iso
nexus image list          # kiểm tra ISO đã là mặc định
```

**Bước 2 — Tạo máy với chế độ treo bật sẵn:**

```bash
nexus create nong-1 --treo --headless --cpu 2 --ram 2048
# Ghi nhớ ID máy in ra (ví dụ 1)
```

- `--treo`: bật trọn gói ổn định (watchdog + tự khởi động lại + keep-alive + restart định kỳ).
- `--headless`: không mở cửa sổ VNC — tiết kiệm RAM/CPU nhất, vẫn chụp màn hình được bằng
  `nexus screenshot`.

**Bước 3 — Cài Android vào đĩa (chỉ làm MỘT lần cho mỗi máy):**

```bash
nexus image install-boot 1
nexus start 1
```

Lần start này máy sẽ boot từ ISO vào bộ cài Android-x86. Mở VNC `127.0.0.1:5901` (bằng viewer bất
kỳ, ví dụ TigerVNC / TightVNC) và cài Android vào đĩa như trên laptop thật: chọn "Installation -
Install Android-x86 to harddisk", chia bảng phân vùng theo hướng dẫn của installer, chọn
filesystem ext4, cài GRUB. Cài xong, chọn *Run Android-x86* hoặc khởi động lại — từ đây máy boot
thẳng từ `disk.qcow2`, không cần ISO nữa.

**Bước 4 — Cài game/app và đăng nhập:**

Cứ để máy chạy (`nexus list` xem trạng thái), cài APK từ máy thật qua ADB:

```bash
nexus install 1 ~/Downloads/game.apk
nexus adb 1 shell am start -n com.game/.MainActivity
nexus screenshot 1 shot1.png     # chụp màn hình kiểm tra không cần mở VNC
```

**Bước 5 — "Snapshot tư duy": giữ lại một bản gốc sạch**

Nexus không có tính năng snapshot "đóng băng" máy ảo, nhưng bạn có thể đạt hiệu quả tương tự bằng
cách **clone máy** ngay lúc nó còn "đẹp" — mới cài Android + game, chưa dính lỗi:

```bash
nexus clone 1 nong-1-template
nexus stop 1
```

- Máy `nong-1-template` (không start) chính là "snapshot" của bạn: ổ đĩa qcow2 được copy nguyên vẹn.
- Máy chính hỏng, bị ban, dính lỗi lạ → `nexus delete` máy hỏng, clone lại từ template là có máy
  mới sạch sẽ trong vài phút, không phải cài lại Android + game.
- Mẹo: treo 5 máy giống nhau? Cài chuẩn 1 máy, clone 4 máy còn lại — mỗi lệnh `nexus clone`
  sẽ đặt tên riêng cho từng bản sao ngay khi clone.

**Bước 6 — Bật “lính gác” canh máy qua đêm (`nexus watch`):**

Watchdog là một thread **bên trong tiến trình Nexus** — nó chỉ hoạt động khi có một tiến trình
Nexus đang chạy. Chạy `nexus start` xong rồi đóng terminal thì không còn ai canh máy nữa. Vì vậy
trước khi đi ngủ, mở một terminal riêng và để lệnh này chạy suốt đêm:

```bash
nexus watch     # treo daemon: tự khởi động lại khi crash, keep-alive, restart định kỳ
```

- `watch` chạy cho tới khi bạn nhấn **Ctrl+C**. Thoát `watch` **không** tắt máy ảo — QEMU vẫn
  chạy, và lần chạy Nexus sau sẽ “nhận nuôi” lại đúng tiến trình cũ qua pidfile.
- Treo máy qua đêm nghĩa là **máy thật phải để bật** (tắt màn hình thoải mái). Host mà tắt thì
  mọi thứ tắt theo — treo máy ảo không thay thế được việc để host chạy.

Bây giờ máy đã ở chế độ treo thực sự: bạn cứ đi ngủ, máy ảo vẫn chạy và tự vá lỗi nhờ `watch`.

## 3. Bảng cấu hình đề xuất theo số máy

Cấu hình phụ thuộc vào máy thật của bạn. Bảng dưới là điểm khởi đầu hợp lý cho RAM 32GB / CPU 8
core; hãy giảm nếu máy yếu hơn. `--storage` để mặc định 16GB là đủ thoải mái cho 1–2 game.

| Số máy treo | CPU mỗi máy | RAM mỗi máy | Profile | Ghi chú |
|---|---|---|---|---|
| 1 máy (dùng chính) | 4 | 4096 MB | `--profile performance` | Mượt nhất, đủ cho game nặng. |
| 2–3 máy | 2–3 | 3072 MB | `--profile treo` | Cân bằng, treo qua đêm ổn. |
| 5 máy | 2 | 2048 MB | `--profile treo` + `--headless` | Mức phổ biến nhất cho farm treo. |
| 10 máy | 1–2 | 1536 MB | `--profile eco` + `--headless` | Game nhẹ / app idle. Eco tự hạ priority QEMU xuống mức thấp. |
| 20+ máy | 1 | 1024–1536 MB | `--profile eco` + `--headless` | Chỉ nên chạy app rất nhẹ; cần máy thật mạnh. |

Lưu ý thực tế:

- Nexus quản lý tối đa **64 máy**, nhưng giới hạn thật sự là **RAM + CPU của máy thật**. Cứ tính:
  tổng RAM tất cả máy ảo + RAM hệ điều hành ≤ 80% RAM thật.
- Cần ổ **SSD** nếu treo nhiều máy — 5 máy boot cùng lúc trên HDD sẽ rất lâu (dùng
  `nexus batch start` để bật lệch giờ từng máy, tránh bão I/O).
- Resolution càng cao càng tốn — treo máy thì 720x1280 là đủ, khỏi cần 1080p.

## 4. Từng cơ chế ổn định hoạt động thế nào

Bạn không cần cấu hình gì thêm — `--treo` bật tất cả. Nhưng hiểu cơ chế sẽ giúp bạn tin tưởng để
tắt máy đi ngủ:

### 4.1 Watchdog — lính gác chạy nền

Một thread trong Nexus **cứ ~2 giây kiểm tra một lần** mọi máy đang RUNNING: QEMU còn sống không?
PID còn hiệu lực không? Nếu QEMU chết bất ngờ (crash, hết ram, bị OS giết), watchdog tự gọi lại
trình tự start đầy đủ cho máy đó — không cần bạn bấm gì. Lưu ý: thread này sống trong tiến trình
Nexus, nên nó chỉ canh được máy khi có tiến trình Nexus đang chạy (`nexus watch`, hoặc GUI đang
mở) — xem [Bước 6](#2-quy-trình-tạo-máy-treo-chuẩn-từng-bước).

### 4.2 Backoff 30 giây → 2 giờ — chống restart cuồng loạn

Nếu máy crash liên tục (VD: đĩa hỏng, ISO lỗi), restart ngay lập tức liên tục sẽ đốt CPU và đĩa.
Nexus dùng **backoff lũy thừa**: lần crash đầu chờ 30 giây, các lần sau chờ gấp dần (1, 2, 4 phút…
tối đa 2 giờ giữa 2 lần restart). Bạn có thể đặt trần số lần restart bằng `--max-restarts N` khi
tạo máy cho từng máy (0 = không giới hạn). Khi bạn chủ động `nexus start`, backoff reset về 0.

### 4.3 Keep-alive — chống app "ngủ" vì tưởng bạn bỏ đi

Nhiều game/app tự pause hoặc hiện popup khi "không có người chạm màn hình". Keep-alive cứ mỗi
`keep_alive_interval_sec` (mặc định 60 giây, chỉnh được từ 10–3600 giây) **tiêm một thao tác input
nhỏ qua ADB** vào máy — đủ để app hiểu là "vẫn có người", không đủ để phá thao tác đang chạy.
Muốn thử tay: `nexus keepalive 1`.

### 4.4 Daily restart — khởi động lại giờ thấp điểm

Chạy Android liên tục nhiều ngày sẽ rác RAM, app nặng dần. Nexus cho phép hẹn **restart sạch vào
một giờ cố định** (mặc định treo mode đặt 4 giờ sáng; chỉnh bằng `--daily-restart H` khi tạo máy,
đặt `-1` để tắt). Máy sẽ được tắt và mở lại đúng giờ đó mỗi ngày — như "trọng tài" gọi nghỉ
giải lao. Lịch restart tính theo ngày lịch địa phương nên không bị lệch khi đổi giờ DST.

### 4.5 Event log — xem lịch sử máy đã trải qua gì

Mọi sự kiện (start, crash, restart lần thứ mấy, keep-alive lỗi, ADB timeout…) đều được ghi vào
`events.log` của từng máy. Khi máy có vấn đề, đừng đoán mò — xem log:

```bash
nexus events 1            # toàn bộ
nexus events 1 --tail 30  # 30 dòng cuối
```

Nếu thấy chuỗi "restarted (backoff 30s → 60s → 120s...)" là máy đang crash lặp lại — xem mục
[Xử lý sự cố](#7-xử-lý-sự-cố).

## 5. Lệnh thường dùng hằng ngày

Sáng ra kiểm tra 30 giây trước khi uống cà phê:

```bash
# Xem tất cả máy: trạng thái, uptime, số lần restart
nexus list

# Máy nào đáng ngờ? Xem 30 sự kiện cuối của nó
nexus events 2 --tail 30

# Chụp màn hình kiểm tra game có còn chạy đúng không (không cần VNC)
nexus screenshot 2 morning.png

# Tắt/restart hàng loạt máy (từng máy một, lệch nhau tránh quá tải)
nexus batch stop
nexus batch start
```

Lệnh khác hay dùng khi treo:

```bash
nexus info 2                  # chi tiết: PID, CPU/RAM đang dùng, lỗi gần nhất
nexus adb 2 shell dumpsys battery   # xem pin/giờ hệ thống của máy ảo
nexus macro record 2          # ghi thao tác (vd: nhận quest hằng ngày)
nexus macro stop 2 daily-quest
nexus macro play 2 daily-quest 1    # sáng mai chạy lại đúng thao tác đó
nexus restart 2               # restart tay 1 máy (reset backoff)
```

## 6. Mẹo tiết kiệm RAM

Treo nhiều máy thì RAM là vàng. Theo thứ tự hiệu quả:

1. **`--headless` luôn bật khi treo** — không mở cửa sổ VNC, tiết kiệm được cả chục MB mỗi máy và
   bớt gánh nặng đồ họa. Cần nhìn máy thì `nexus screenshot` là đủ.
2. **`--profile eco` cho máy nhẹ** — máy chạy app idle không cần ưu tiên cao: eco hạ priority
   QEMU xuống thấp (Windows: below normal; Linux: nice cao), máy thật không giật khi bạn làm
   việc khác.
3. **Treo mode (`--treo`) cũng tự hạ priority** — không có flag `--low-priority` riêng; muốn
   priority thấp thì dùng `--profile eco` hoặc để `--treo` bật (treo mode tự bật low priority).
4. **Giảm resolution và DPI** — treo máy không cần đẹp: `--width 720 --height 1280 --dpi 160`
   thay vì 1080p giúp bớt gánh framebuffer + vẽ hình.
5. **Giảm RAM mỗi máy xuống mức tối thiểu mà game chịu chạy** — thử 1536 MB trước, nếu game bị
   giết vì hết RAM thì tăng lên 2048. Đừng mặc định 4GB cho máy treo app nhẹ.
6. **Đặt `--daily-restart` đúng giờ thấp điểm khi tạo máy** để máy không rác bộ nhớ dần theo tuần.
7. **Đĩa để trên SSD** — qcow2 là file sparse, trên HDD sẽ là điểm nghẽn khi nhiều máy cùng ghi.

## 7. Xử lý sự cố

| Triệu chứng | Nguyên nhân thường gặp | Cách xử lý |
|---|---|---|
| Máy không start, báo lỗi QEMU | Thiếu QEMU / sai PATH / thiếu WHPX, KVM | Chạy `nexus doctor`, nó chỉ đúng mục nào hỏng. Cài lại QEMU, thêm PATH, bật WHPX (Windows Features) hoặc kiểm tra `/dev/kvm` (Linux). |
| Máy start xong vài giây lại tắt, lặp liên tục | ISO hỏng, đĩa qcow2 hỏng, hoặc hết RAM máy thật | Xem `nexus events <id> --tail 50`. RAM thật đầy thì bớt máy hoặc giảm `--ram`. Đĩa hỏng thì `nexus delete` rồi clone lại từ template. |
| ADB không kết nối (lệnh adb/tap/text báo lỗi) | Guest chưa boot xong, hoặc USB debugging chưa bật trong Android | Đợi boot xong (10–30s sau start). Vào Android: Settings → Developer options → bật USB debugging. Kiểm tra bằng `nexus adb <id> get-state` — lặp lại vài lần, máy đang chạy sẽ báo `device`. |
| ISO không boot / installer đơ | File ISO tải hỏng | Kiểm tra sha1/md5 của ISO với danh sách trên android-x86.org; tải lại, `nexus image import` lại file mới. |
| Máy chạy nhưng cực chậm | QEMU đang chạy TCG (thiếu VT-x/WHPX/KVM) | `nexus doctor` xem dòng acceleration. Bật VT-x/AMD-V trong BIOS, bật WHPX trên Windows, kiểm tra quyền `/dev/kvm` trên Linux. WHPX/KVM nhanh hơn TCG rất nhiều — đây là khác biệt lớn nhất về tốc độ. |
| Game tự pause sau vài tiếng dù keep-alive bật | Interval keep-alive quá dài với game đó | Thử `nexus keepalive <id>` tay xem game có chạy lại không; nếu có, giảm `keep_alive_interval_sec` xuống 30. |
| Không thấy cửa sổ máy ảo | Máy tạo với `--headless` | Bình thường — dùng `nexus screenshot <id>` hoặc mở VNC viewer tới `127.0.0.1:5901`. |
| Hai người dùng/nhiều terminal báo lỗi lock | Nexus chỉ cho **một** manager chạy cùng lúc (nexus.lock) | Đóng manager/GUI đang mở. Đây là chủ ý, để tránh 2 tiến trình cùng ghi instances.json. |
| Qua đêm máy crash mà không thấy tự khởi động lại | Không có tiến trình Nexus nào đang chạy (đã đóng terminal sau `nexus start`) | Mở một terminal riêng, chạy `nexus watch` và để nó chạy suốt đêm — xem Bước 6 ở trên. |

Vẫn kẹt? Xem thêm [INSTALLATION.md](INSTALLATION.md) (tiếng Anh), [HYPERV.vi.md](HYPERV.vi.md)
(Hyper-V) và event log — phần lớn câu trả lời nằm trong `nexus events <id>`.

## 8. Treo với backend Hyper-V (v3)

Từ v3.0.0, máy ảo trên Windows có thể chạy bằng backend **Hyper-V** — hypervisor có sẵn của
Windows, không cần tải QEMU. Nếu bạn treo máy bằng backend này, những điểm khác biệt cần biết:

- **Treo hoạt động y hệt như backend QEMU** — watchdog, keep-alive, daily restart đều giữ nguyên;
  backoff khởi động lại vẫn là **30 giây → 2 giờ**, không đổi. Bạn vẫn bật `--treo` như thường và
  vẫn chạy `nexus watch` qua đêm.
- **Crash detection qua tiến trình `vmwp.exe`** — mỗi máy ảo Hyper-V có một tiến trình worker
  riêng tên `vmwp.exe`. Nexus theo dõi pid của tiến trình này: máy ảo crash hoặc dột ngột tắt thì
  `vmwp.exe` chết, watchdog phát hiện ngay và tự gọi lại trình tự start — cùng cơ chế như theo dõi
  pid QEMU trước đây.
- **Máy ảo Hyper-V sống độc lập với Nexus** — Hyper-V service của Windows mới là người quản lý máy
  ảo, nên bạn đóng Nexus hay đóng terminal thì máy ảo vẫn chạy. Lần Nexus chạy sau sẽ "nhận nuôi"
  lại máy qua VM GUID đã lưu. (Tất nhiên watchdog/keep-alive chỉ hoạt động khi có tiến trình Nexus
  đang chạy — `nexus watch` vẫn là bắt buộc để treo qua đêm.)
- **Chạy `nexus watch` bằng terminal Administrator** — mọi thao tác với máy ảo Hyper-V cần quyền
  quản trị, nên terminal để `watch` chạy suốt đêm phải là terminal đã mở bằng *Run as administrator*.
- **Keep-alive cần ADB** — như mọi khi, keep-alive tiêm input qua ADB. Trong máy ảo, bật **Settings
  → Developer options → ADB over network**. Nếu ADB không kết nối được (IP đổi), chạy
  `nexus adb-rescan <id>` để Nexus dò lại IP của máy theo địa chỉ MAC tĩnh.
- **RAM cố định theo profile** — máy ảo Hyper-V không dùng ballooning (RAM không co giãn), mỗi máy
  chiếm đúng số MB bạn đặt khi tạo. Treo nhiều máy thì tính tổng RAM tất cả máy + RAM Windows ≤ 80%
  RAM thật.

Chi tiết cài đặt, tuning và xử lý sự cố Hyper-V: **[HYPERV.vi.md](HYPERV.vi.md)**.

---

*Chúc bạn treo máy vui vẻ — ngủ ngon, máy vẫn chạy. 🌙*
