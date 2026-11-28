# Hướng Dẫn Hyper-V — Nexus Android Emulator 3.0.0

> **Hyper-V backend là gì?** Từ v3.0.0, trên Windows máy ảo Android của Nexus chạy trực tiếp trên
> **Hyper-V** — hypervisor có sẵn trong Windows. Bạn **không cần tải QEMU** hay bất kỳ phần mềm
> ảo hóa bên thứ ba nào. Tài liệu này hướng dẫn bạn từ việc bật Hyper-V, tạo máy ảo đầu tiên, cài
> mạng/ADB, tuning cho "mượt", treo lâu dài đến xử lý sự cố — viết bằng tiếng Việt, cho người
> dùng thực tế.

Tài liệu liên quan: [TREO_GUIDE.vi.md](TREO_GUIDE.vi.md) (treo máy lâu dài) ·
[INSTALLATION.md](INSTALLATION.md) (cài đặt, tiếng Anh) · [README](../README.md).

---

## Mục lục

1. [Giới thiệu](#1-giới-thiệu)
2. [Yêu cầu](#2-yêu-cầu)
3. [Bật Hyper-V](#3-bật-hyper-v)
4. [Tạo máy ảo đầu tiên](#4-tạo-máy-ảo-đầu-tiên)
5. [Mạng & ADB](#5-mạng--adb)
6. [Tuning "mượt"](#6-tuning-mượt)
7. [Treo lâu dài](#7-treo-lâu-dài)
8. [Xử lý sự cố](#8-xử-lý-sự-cố)
9. [So sánh nhanh Hyper-V vs QEMU](#9-so-sánh-nhanh-hyper-v-vs-qemu)
10. [FAQ ngắn](#10-faq-ngắn)

---

## 1. Giới thiệu

**Hyper-V native** nghĩa là máy ảo Android của bạn chạy trên chính hypervisor mà Windows dùng cho
chính nó — không qua một lớp giả lập nào khác. So với đường cũ (cài QEMU trên Windows):

- **Không phải tải gì thêm.** Không có `qemu-system-x86_64.exe`, không có gói cài QEMU vài trăm MB.
  Hyper-V là tính năng tùy chọn có sẵn của Windows Pro/Enterprise/Education — bật lên là chạy.
- **Ít thành phần hơn, ít thứ để hỏng hơn.** Một máy ảo Hyper-V là một đối tượng do Hyper-V
  service của Windows quản lý (tên `NEXUS-<id>-<tên-máy>`), đĩa là một file `disk.vhdx` động
  (dynamic — chỉ chiếm dung lượng thực sự dùng đến). Watchdog của Nexus theo dõi tiến trình
  worker `vmwp.exe` của từng máy để phát hiện crash.
- **Manager vẫn siêu nhẹ như trước.** Nexus vẫn là chương trình C vài trăm KB, dùng khoảng
  **5–10 MB RAM khi rảnh**; mỗi máy ảo chiếm đúng số RAM bạn cấp cho nó (cố định, không
  ballooning).

Nói thẳng luôn phần **hạn chế** (Nexus không nói quá): console của Hyper-V là **basic video** —
màn hình phẳng dạng framebuffer, **không có 3D acceleration, không có virgl**. Android-x86 tự vẽ
bằng phần mềm bên trong máy ảo. Hiện chưa có GPU paravirtualization cho Android guest. Vì vậy
"mượt" trên Hyper-V đến từ phía compute — và Nexus đã tune sẵn phần đó: CPU weight/reserve theo
profile, RAM cố định, tắt auto-checkpoint (xem [mục 6](#6-tuning-mượt)). Nếu bạn cần đồ họa tăng
tốc, hãy dùng backend QEMU (có thể bật virgl) thay vì Hyper-V.

## 2. Yêu cầu

| Yêu cầu | Chi tiết |
|---|---|
| Hệ điều hành | Windows 10/11 **Pro / Enterprise / Education** (64-bit). **Windows Home KHÔNG hỗ trợ** — bản Home không có Hyper-V và không bật thêm được; hãy dùng backend QEMU (`nexus create --backend qemu`). |
| CPU ảo hóa | **VT-x** (Intel) hoặc **AMD-V** (AMD) bật trong BIOS/UEFI. Kiểm tra nhanh: Task Manager → Performance → CPU → "Virtualization: Enabled". |
| Hyper-V feature | Phải được bật (xem [mục 3](#3-bật-hyper-v)) — `nexus hyperv enable` + khởi động lại. |
| Quyền chạy | Terminal phải mở bằng **Run as administrator** cho mọi thao tác với máy ảo (tạo/start/stop/console...). |
| ISO Android | **Android-x86 9.0-r2 trở lên** hoặc **BlissOS 12+** — kernel phải "hiểu" Hyper-V (các bản Android-x86 quá cũ thiếu driver Hyper-V, sẽ không có mạng). |
| ADB | Android [platform-tools](https://developer.android.com/tools/releases/platform-tools) trên PATH — **vẫn bắt buộc** với backend Hyper-V (dùng cho tap/swipe/text, keep-alive, macro, chụp màn hình `adb exec-out screencap -p`). |

Chạy `nexus hyperv status` là biết ngay máy bạn thiếu mục nào.

## 3. Bật Hyper-V

Có **3 cách**, kết quả giống nhau, và **cách nào cũng phải khởi động lại Windows** sau khi bật:

**Cách 1 — bằng Nexus (dễ nhất):** mở terminal thường (không cần admin), gõ:

```bat
nexus hyperv enable
```

Nexus sẽ bật UAC hỏi quyền → bấm **Yes** → đợi nó chạy xong → **khởi động lại máy**. Lệnh này bật
tính năng `Microsoft-Hyper-V` (cả các tính năng con) và đặt chế độ hypervisor khởi động cùng
Windows.

**Cách 2 — bằng GUI Windows Features:**

- Windows 11: **Settings → Apps → Optional features → More Windows features** (cuộn xuống cuối)
  → tick **Hyper-V** → OK.
- Windows 10: Start → gõ "Turn Windows features on or off" → tick **Hyper-V** → OK.

**Cách 3 — bằng PowerShell/DISM (chạy PowerShell quyền admin):**

```powershell
Enable-WindowsOptionalFeature -Online -FeatureName Microsoft-Hyper-V -All

# hoặc tương đương bằng DISM:
dism.exe /online /enable-feature /featurename:Microsoft-Hyper-V-All /All /NoRestart
```

**Kiểm tra sau khi khởi động lại** (mở terminal **Administrator**):

```bat
nexus hyperv status
```

Bạn muốn thấy các dòng module / hypervisor / elevated / vmconnect / switch / edition đều báo OK.
Lệnh `nexus doctor` cũng gộp các kiểm tra này.

## 4. Tạo máy ảo đầu tiên

Làm theo đúng thứ tự sau (tất cả chạy trong terminal **Administrator**):

**Bước 0 — kiểm tra môi trường:**

```bat
nexus doctor
```

Muốn thấy Hyper-V và ADB đều OK.

**Bước 1 — đưa ISO vào Nexus:**

```bat
nexus image import C:\iso\android-x86_64-9.0-r2.iso
nexus image list
```

**Bước 2 — tạo máy:**

```bat
nexus create my-droid --treo
```

Giải thích `--backend`: khi tạo máy bạn có thể chọn `--backend <auto|qemu|hyperv>`:

- `auto` (mặc định): Windows → **Hyper-V**, Linux → QEMU. Chỉ phân giải đúng một lần lúc tạo và
  lưu vào máy — sau đó máy luôn chạy backend đó.
- `hyperv` / `qemu`: chỉ định thẳng. Máy tạo trên v2 (trước đây) tự động ở lại QEMU vì đĩa qcow2
  không dùng được cho Hyper-V.
- Đổi mặc định cho máy mới: `nexus backend hyperv` hoặc `nexus backend qemu`; xem mặc định hiện
  tại: `nexus backend`.

**Bước 3 — đánh dấu cài từ ISO (làm MỘT lần mỗi máy):**

```bat
nexus image install-boot 1
```

**Bước 4 — khởi động:**

```bat
nexus start 1
```

Lần start đầu: Nexus tạo đĩa `disk.vhdx` động (New-VHD), tạo máy ảo Hyper-V **Generation 1**
(boot BIOS — Android-x86 cần legacy boot), gắn ISO vào ổ DVD, áp tuning theo profile rồi khởi
động máy.

**Bước 5 — mở console:**

```bat
nexus console 1
```

Cửa sổ **VM Connect** (vmconnect.exe) mở ra — đây là "màn hình" của máy ảo. Bạn sẽ thấy menu
GRUB của bộ cài Android-x86.

**Bước 6 — cài Android trong GRUB:**

Trong cửa sổ VM Connect:

1. Chọn **Installation — Install Android-x86 to harddisk**.
2. Khi được hỏi **"Do you want to use GPT?"** → chọn **No** (máy Generation 1 boot BIOS, dùng
   bảng phân vùng MBR). Tạo partition rồi chọn filesystem **ext4**.
3. Cài **GRUB** khi installer hỏi.
4. Có thể hỏi cài GRUB EFI — chọn **No** (máy Gen 1 boot BIOS).
5. Cài xong, chọn **Reboot** (hoặc *Run Android-x86*).

**Bước 7 — khởi động lại từ đĩa:**

```bat
nexus restart 1
```

Từ đây máy boot thẳng từ `disk.vhdx` — **ISO tự động được eject** trên mọi lần start thông
thường (không phải gắn lại). Muốn tháo tay bất cứ lúc nào: `nexus iso-eject 1`.

Máy đã chạy. Tiếp theo: bật ADB bên trong Android (xem [mục 5](#5-mạng--adb)) để dùng
tap/swipe/text, keep-alive, macro và chụp màn hình.

## 5. Mạng & ADB

Máy ảo Hyper-V không có "cổng ADB trên 127.0.0.1" như QEMU. Thay vào đó:

- **NAT subnet riêng của host** — máy ảo nằm trên mạng nội bộ Hyper-V (subnet riêng tư chỉ tồn
  tại trên máy thật của bạn). Nexus tự chọn switch: ưu tiên **Default Switch**; nếu không có thì
  lấy switch external đầu tiên; nếu vẫn không có, tự tạo switch nội bộ tên **NexusNAT** kèm
  NetNat.
- **MAC tĩnh theo từng máy** — mỗi máy có một địa chỉ MAC cố định, sinh ra một cách tất định từ
  ID của máy (dạng `02-50-4E-...`). MAC không đổi giữa các lần boot.
- **Tự dò IP:** Nexus dò IP của máy ảo bằng cách tra bảng neighbor theo MAC (`Get-NetNeighbor`);
  nếu bảng neighbor trống, Nexus quét subnet (kiểm tra từng địa chỉ có cổng ADB mở hay không) để
  tìm đúng máy.

**Bật ADB bên trong Android (bắt buộc):**

1. Settings → About → bấm **Build number** 7 lần để mở **Developer options**.
2. Vào Developer options → bật **"ADB over network"** (trên một số bản: "Wireless debugging").

**Kiểm tra & xử lý khi không thấy:**

```bat
nexus adb 1 get-state     :: in ra: device  -> OK
nexus adb-rescan 1        :: dò lại IP theo MAC + quét subnet, rồi kết nối lại ADB
```

**Chỉ tay IP (khi tự dò không được):** xem IP của máy ảo trong Android (Settings → mạng, hoặc
terminal app gõ `ip` — IP sẽ nằm trong subnet NAT, ví dụ dạng `192.168.x.x`), rồi tạo máy với:

```bat
nexus create my-droid --adb-ip 192.168.137.50
```

Chụp màn hình vẫn đầu cuối qua ADB, không cần mở cửa sổ nào:

```bat
nexus screenshot 1 shot.png     :: Hyper-V: chụp bằng 'adb exec-out screencap -p'
```

## 6. Tuning "mượt"

Nexus tự áp các tuning này cho máy Hyper-V ngay khi tạo (và áp lại khi bạn đổi cấu hình). Bạn
không phải chỉnh gì trong Hyper-V Manager — nhưng nên hiểu chúng là gì:

| Profile | CPU RelativeWeight | CPU Reserve | Ý nghĩa thực tế |
|---|---|---|---|
| `eco` | **50** | 0 | Máy nền, nhường CPU cho máy khác và cho máy thật. |
| `balanced` (mặc định) | **100** | 0 | Mức chuẩn của Windows. |
| `treo` | **100** | 0 | Như balanced + tự bật trọn gói ổn định (watchdog, keep-alive, daily restart). |
| `performance` | **200** | **10%** | Máy chính, "nóng" nhất — CPU reserve 10% bảo đảm máy luôn được dành ít nhất 10% tài nguyên CPU. |

Chọn profile khi tạo máy: `nexus create my-droid --profile performance`.

Các tuning cố định khác (áp cho mọi máy Hyper-V của Nexus):

- **RAM cố định** — `DynamicMemoryEnabled $false`: không ballooning, RAM không co giãn gây giật
  (jitter); máy chiếm đúng số MB bạn đặt (`--ram 2048` = 2 GB thật).
- **Tắt auto-checkpoint** — checkpoint tự động (mặc định từ Windows 10 1903+) gây giảm hiệu năng;
  Nexus đặt CheckpointType off cho máy.
- **CompatibilityForMigration tắt** — CPU features của máy thật được lộ trực tiếp cho máy ảo
  (không "hạ cấp" CPU để tương thích di chuyển máy ảo).
- **MAC tĩnh** — như mục 5, giúp dò IP ổn định.

Mẹo bên ngoài Nexus (tùy chọn, tự cân nhắc):

- **Đặt data dir lên SSD** — file `disk.vhdx` là đĩa của máy ảo; trên HDD nhiều máy cùng đọc ghi
  sẽ chậm rõ rệt.
- **Loại trừ thư mục data khỏi Windows Defender** (tùy chọn — giảm quét file khi I/O nặng; chỉ
  làm nếu bạn chấp nhận rủi ro bảo mật của việc bỏ quét thư mục đó):

  ```powershell
  Add-MpPreference -ExclusionPath "$env:LOCALAPPDATA\NexusAndroidEmulator"
  ```

- **Power plan High performance** cho máy thật khi treo nhiều máy:

  ```powershell
  powercfg /setactive 8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c
  ```

## 7. Treo lâu dài

Treo máy (chạy qua đêm/nhiều ngày không canh) với backend Hyper-V **hoạt động y hệt** backend
QEMU — watchdog, keep-alive, daily restart, backoff **30 giây → 2 giờ** đều giữ nguyên. Điểm khác
duy nhất về kỹ thuật: watchdog theo dõi tiến trình worker **`vmwp.exe`** của từng máy (một tiến
trình mỗi máy ảo; máy chết thì vmwp.exe chết theo → watchdog nhận biết và tự start lại).

Ba lưu ý riêng cho Hyper-V khi treo:

1. Chạy `nexus watch` bằng terminal **Administrator** (thao tác máy ảo cần quyền này).
2. Bật **ADB over network** trong Android để keep-alive chạy được; IP lạc thì `nexus adb-rescan`.
3. RAM cố định — tính tổng RAM tất cả máy + RAM Windows ≤ 80% RAM thật trước khi tạo cả đám.

Hướng dẫn treo đầy đủ (bảng cấu hình theo số máy, mẹo tiết kiệm RAM, xử lý sự cố):
**[TREO_GUIDE.vi.md](TREO_GUIDE.vi.md)** — riêng mục 8 của tài liệu đó viết riêng cho Hyper-V.

## 8. Xử lý sự cố

| Triệu chứng | Nguyên nhân thường gặp | Cách xử lý |
|---|---|---|
| Báo "Hyper-V module not found" / `nexus hyperv status` thiếu module | Chưa bật tính năng Hyper-V, hoặc đang dùng **Windows Home** | Bật Hyper-V (mục 3) rồi khởi động lại. Nếu là Windows Home: Hyper-V không hỗ trợ — cài QEMU và tạo máy bằng `nexus create --backend qemu`. |
| Báo "access denied" khi tạo/start/stop máy | Terminal không chạy quyền Administrator | Đóng terminal, mở lại bằng *Run as administrator*, chạy lại lệnh. `nexus hyperv status` có dòng kiểm tra quyền nâng cao. |
| Máy ảo không có mạng / ADB không thấy máy | ISO quá cũ thiếu driver Hyper-V; chưa bật "ADB over network"; switch bị thiếu | Dùng Android-x86 **9.0-r2+** hoặc BlissOS 12+. Bật ADB over network trong Developer options. Chạy `nexus adb-rescan <id>`. Kiểm tra có switch (dòng switch trong `nexus hyperv status` — phải có **Default Switch** hoặc Nexus sẽ tự tạo NexusNAT). |
| Màn hình chỉ 640x480, mờ/dễ vỡ | Kernel chưa nhận đúng chế độ video (console basic video) | Khi boot, tại menu GRUB bấm `e` để sửa lệnh boot: thêm `vga=ask` vào cuối dòng, boot rồi chọn chế độ cao hơn; hoặc thêm `UVESA_MODE=1280x720` thay cho `vga=ask`. Cài xong Android thì sửa luôn mục boot trong cấu hình GRUB để khỏi làm lại mỗi lần. |
| Máy bị treo / chết, không rõ lý do | Xem event log trước tiên | `nexus events <id> --tail 50` xem chuỗi sự kiện (crash, backoff, lỗi ADB). Thử `nexus restart <id>`. Vẫn kỳ quặc thì `nexus doctor` + `nexus hyperv status`. Watchdog sẽ tự restart với backoff 30 giây → 2 giờ nếu máy bật treo mode. |
| `nexus console <id>` không mở cửa sổ | vmconnect không tìm thấy / lỗi spawn | Kiểm tra dòng vmconnect trong `nexus hyperv status`. Mở tay: `vmconnect localhost NEXUS-<id>-<tên>` (hoặc `vmconnect -G <guid>`). |
| ISO cứ gắn lại mỗi lần start | Máy vẫn ở chế độ install-boot | Bình thường nếu bạn chưa cài xong Android. Sau khi cài xong, các lần start thông thường tự eject ISO; tháo tay bằng `nexus iso-eject <id>`. |
| Máy dùng RAM/CPU nhiều hơn dự đoán | Hyper-V giữ nguyên RAM cố định theo profile; VHDX dynamic phình theo dữ liệu thật | Giảm `--ram` khi tạo máy nếu chạy farm nhiều máy; theo dõi dung lượng file `disk.vhdx` (chỉ phình theo dữ liệu thực sự ghi vào). |
| **Mở NexusAndroid.exe mà không thấy cửa sổ nào** (lỗi v3.0.0, đã sửa ở v3.1.0) | v3.0 tạo cửa sổ SAU khi engine khởi động xong — engine lại phải gọi PowerShell cho từng máy Hyper-V (mỗi lần vài giây), máy nào nhiều VM là tưởng app chết | **N đã sửa tận gốc ở v3.1.0**: cửa sổ hiện ngay trong tích tắc, engine khởi động nền, các nút bấm khóa tạm cho tới sẵn sàng. Nếu máy bạn vẫn gặp: xem file `%LOCALAPPDATA%\NexusAndroidEmulator\logs\gui-boot.log` — nó ghi từng bước boot kèm mili-giây, gửi file đó cho người hỗ trợ là biết ngay chỗ kẹt. |
| Double-click exe mà Windows chặn / hiện cảnh cáo "protected your PC" | File chưa ký số (unsigned) nên **SmartScreen** của Windows cảnh cáo khi tải về từ mạng | Nhấn *More info* → *Run anyway*. Hoặc chuột phải `NexusAndroid.exe` → *Properties* → đánh dấu **Unblock** → OK rồi chạy. Đây là hành vi chuẩn với mọi phần mềm mã nguồn mở chưa ký số, không phải lỗi của Nexus. |
| Windows Defender gán nhầm / xóa file exe | Máy học (heuristic) đôi khi nhầm executable mới tải | Thư mục chứa Nexus → chuột phải → *Properties* → *Exclusions* thêm vào Microsoft Defender, hoặc thêm exclusion trong *Windows Security* → *Virus & threat protection* → *Manage settings* → *Exclusions*. Kèm SHA256 ở file `checksums.sha256` để đối chiếu file nguyên bản. |

## 9. So sánh nhanh Hyper-V vs QEMU

| | **Hyper-V** (Windows mặc định từ v3) | **QEMU** (Linux mặc định; Windows tùy chọn) |
|---|---|---|
| Cần tải thêm | **Không** — hypervisor sẵn của Windows | `qemu-system-x86_64` + `qemu-img` (cài riêng) |
| Hệ điều hành | Windows 10/11 Pro/Enterprise/Education | Windows (mọi bản) + Linux |
| Quyền admin | Có (Administrator cho thao tác máy ảo) | Không |
| Đồ họa | Console **basic video** — framebuffer phẳng, không 3D, không virgl | VNC (127.0.0.1) — có thể bật virgl trên host hỗ trợ |
| Đĩa | VHDX động (New-VHD) | qcow2 thưa (qemu-img) |
| Giám sát crash | pid tiến trình `vmwp.exe` | pid tiến trình QEMU |
| Console | `vmconnect.exe` (`nexus console <id>`) | VNC viewer (`127.0.0.1:5901+`) |
| Chụp màn hình | `adb exec-out screencap -p` | QMP `screendump` (PNG; QEMU ≥ 7.1) |
| Đường ADB | Qua NAT subnet, IP dò theo MAC tĩnh | Port forward 127.0.0.1:5556+ |

**Chung cho cả hai:** watchdog + backoff 30 giây → 2 giờ, keep-alive, daily restart, ADB
tap/swipe/text/macro, tối đa 64 máy, `instances.json` ghi nguyên tử, mọi tiến trình con (kể cả
`powershell.exe` cho Hyper-V) đều spawn bằng argv — không bao giờ đi qua shell.

## 10. FAQ ngắn

**Windows Home có chạy được Hyper-V backend không?**
Không. Bản Home không có Hyper-V và không bật thêm được. Hãy dùng backend QEMU:
`nexus create --backend qemu` (cần cài QEMU).

**Tôi còn cần QEMU trên Windows không?**
Không, nếu dùng Hyper-V backend (mặc định từ v3). Chỉ cần QEMU khi bạn chủ động chọn
`--backend qemu` — ví dụ cần VNC/virgl hoặc đang ở Windows Home.

**Tại sao Hyper-V cần quyền Administrator?**
Tạo/start/stop máy ảo Hyper-V đi qua giao diện quản lý WMI/PowerShell của Hyper-V, và các giao
diện đó yêu cầu token nâng cao. `nexus hyperv status` cho biết terminal hiện tại có quyền chưa.

**Màn hình máy ảo "xấu"/trơn như bảng vẽ là lỗi gì?**
Không phải lỗi — console Hyper-V là basic video: Android-x86 tự vẽ phần mềm vào framebuffer, không
có 3D acceleration, không virgl, chưa có GPU paravirtualization cho Android guest. Phần "mượt"
của Hyper-V nằm ở compute: CPU weight/reserve theo profile, RAM cố định, không auto-checkpoint.

**Máy ảo có sống sót khi tôi đóng Nexus không?**
Có — Hyper-V service của Windows quản lý máy ảo, không phải Nexus. Đóng Nexus/terminal, máy vẫn
chạy; lần Nexus chạy sau sẽ nhận lại máy qua VM GUID. Nhưng watchdog/keep-alive/daily restart chỉ
hoạt động khi có tiến trình Nexus đang chạy — treo qua đêm thì để `nexus watch` chạy.

**ADB tự dò IP như thế nào?**
Mỗi máy có MAC tĩnh sinh từ ID máy. Nexus tra bảng neighbor theo MAC (Get-NetNeighbor); nếu chưa
có, quét subnet tìm địa chỉ có cổng ADB mở. Không được thì `nexus adb-rescan <id>` hoặc đặt tay
`--adb-ip` lúc tạo máy. Nhớ bật "ADB over network" trong Developer options của Android.

**Tối đa bao nhiêu máy?**
64 máy (như mọi phiên bản). Giới hạn thật là RAM + CPU máy thật — và trên Hyper-V RAM là cố định
theo từng máy, nên hãy cộng dồn trước khi tạo cả đàn.

---

*Hyper-V là thành phần của Windows (Microsoft). Nexus chỉ điều khiển nó qua PowerShell — không
sửa đổi hệ thống. Chúc bạn cài máy thuận lợi!*
