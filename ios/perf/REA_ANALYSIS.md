# REA và phân tích binary

Trạng thái công cụ phân tích ngược và những gì đã rút ra từ binary gốc. Mỗi kết luận ghi rõ nguồn: chỉ kết quả
do REA trả về mới là "REA Evidence"; ở đây chưa có kết quả nào như vậy (xem mục 1).

## 1. REA MCP

| Kiểm tra | Kết quả |
|---|---|
| Skill `reverse-engineer-anything` (v63) | có, ở `~/.agents/skills/reverse-engineer-anything` |
| REA MCP đăng ký với Claude Code | **không**: không có tool REA trong phiên, `mcpServers` trong `~/.claude.json` trống |
| `rea` CLI | không cài |
| Chạy thử `npx -y rea-agents@6.10.1 doctor/setup --dry-run --client claude_code` | **bị chặn** bởi chính sách an toàn của phiên (công cụ thiết lập agent sửa cấu hình MCP của Claude Code); không thử lách |
| Ghidra | 12.2 (Homebrew), cần Java 25: có OpenJDK 25.0.5.1 |

Skill tự nói rõ: cài skill không đăng ký MCP server, và tool không xuất hiện trong một phiên đang chạy. Để dùng
REA trực tiếp ở phiên sau:

```bash
npx -y rea-agents@6.10.1 setup --client claude_code --dry-run --json   # xem trước đường dẫn, backup
npx -y rea-agents@6.10.1 setup --client claude_code --yes
# rồi khởi động lại Claude Code (VS Code) để các tool REA xuất hiện
```

## 2. Ghidra headless (dùng trực tiếp, không qua REA)

- Script trong repo: `ios/tools/ghidra/DecompileAt.java` (decompile theo danh sách địa chỉ, kèm caller/callee),
  `ios/tools/ghidra/ConfigureAnalysis.java` (tắt các analyzer chạy decompiler trên toàn bộ 237k hàm).
- Project (gitignore, chứa code game decompile: **không bao giờ commit**):
  - `ios/build/ghidra/quick`: import không phân tích (40 s), decompile theo yêu cầu.
  - `ios/build/ghidra/full`: phân tích đầy đủ (RTTI, .pdata, tham chiếu). **Không chạy xong trên máy Mac 16 GB**:
    hết heap với 2 GB (biến đúng là `GHIDRA_HEADLESS_MAXMEM`, không phải `MAXMEM`) và cả với 8 GB
    (`OutOfMemoryError` khi áp data type archive). Dùng project `quick` (decompile theo yêu cầu); phân tích đầy đủ cần
    máy nhiều RAM hơn hoặc quy trình checkpoint của REA.
- Lệnh:
  ```bash
  GHIDRA_HEADLESS_MAXMEM=3G /opt/homebrew/Cellar/ghidra/12.2/libexec/support/analyzeHeadless \
    ios/build/ghidra/quick sekiro -process sekiro.exe.unpacked.exe -noanalysis -scriptPath ios/tools/ghidra \
    -postScript DecompileAt.java <file địa chỉ> ios/build/ghidra/out/<kết quả>.c
  ```

## 3. Sổ kết quả

| Địa chỉ / symbol | Là gì | Nguồn | Độ chắc |
|---|---|---|---|
| `F_140f3ac20` (FD4JobWorker) | Cập nhật trạng thái blend/LOD theo khoảng cách có hysteresis, toán float; gọi `F_140161830` | Ghidra decompile (quick) | quan sát tĩnh |
| `F_140161830` | Hàm phụ 240 byte, gọi từ `F_140f3ac20` với (vector cục bộ, đối tượng, 0) | Ghidra | chưa rõ chức năng |
| `F_14267abd0` (main, FD4JobWorker) | Vòng điều phối máy trạng thái: duyệt bước, tra `std::map` của MSVC (cây đỏ-đen, cờ `_Isnil` ở +0x19), gọi hàm ảo; gọi `F_14267a1c0` mỗi vòng và `F_14267a110` | Ghidra | quan sát tĩnh; **không phải spin-wait** |
| `F_14267a1c0`, `F_14267a110` | Hàm bước/tiến trạng thái của vòng trên | Ghidra (caller) | suy luận |
| `kk_timeline_wait` (libvulkan_kosmickrisp.dylib) | Gọi `mtl_shared_event_wait_until_signaled_value` = `MTLSharedEvent waitUntilSignaledValue`: **chờ chặn**, không thăm dò | `otool -tV` trên dylib (có symbol) | quan sát tĩnh |

Hệ quả của dòng cuối: các mẫu `iokit_user_client_trap` của luồng `dxvk-queue` trong log profiler cũ là thời
gian bị chặn chờ GPU, không phải CPU (xem CPU_BOTTLENECKS.md).

Các hàm khác trong `ios/build/ghidra/out/hot-old2.c` (GXWorker `F_140382090`, `F_1401a7470`, `F_14019b820`,
`F_14030c430`; EzWorkPool `F_142118ee0`, `F_142160290`; GXRenderThread `F_14219f800`; `F_14152ff10`, `F_141520400`)
đã decompile nhưng **chưa phân loại**: thứ tự ưu tiên chờ profile mới trên bản build hiện tại.

## 3b. Kết quả REA MCP (26/11, provider Hopper qua REA 6.10.1)

REA đã được đăng ký và kết nối. Provider Ghidra của REA chạy với heap 2 GB và hết bộ nhớ ở analyzer "Address Table"
(cần `GHIDRA_HEADLESS_MAXMEM` và/hoặc `REA_GHIDRA_DISABLED_ANALYZERS="Address Table"` trong môi trường khởi động REA,
rồi khởi động lại REA). Provider Hopper của REA chạy được (khởi động 30 phút: `hopper.startup_timeout_ms=1800000`),
Hopper thấy 301.572 hàm. Mọi dòng dưới đây là kết quả REA (Evidence ID trong ngoặc, cùng phiên):

| Câu hỏi | Kết quả | Evidence |
|---|---|---|
| Chuỗi tên luồng GXWorker | `"GXWorker:%d"` @ `0x143263d18`; `"GXWorkerThread%u"` @ `0x142b61b80`; `"GXWorker 2".."7"` (UTF-16) @ `0x1431123a0..` | `ev_0dfaa4aa…` |
| Ai dùng `"GXWorker:%d"` | `0x14038c66f`, `0x14038c778`, trong `sub_14038c5e0` | `ev_55dd545d…`, `ev_bb844e3a…` |
| `sub_14038c5e0` | khởi tạo một worker: `this[0x92]=arg1`, `this[0x4]=chỉ số`, tạo tên bằng `sub_1402faa40("GXWorker:%d", chỉ số)`, gọi `sub_1402f74d0(this, …, tên)` (lớp thread cơ sở) | `ev_d37bf9a3…` |
| `F_140382090` (hàm nóng nhất của GXWorker trong profile cũ) | duyệt cây scene kiểu visitor: lọc theo mặt nạ bit (`this[0x3a]`, `this[0x3b]` với cờ của visitor), gọi hàm ảo của visitor (`vtbl+0x18/+0x20/+0x28/+0x30/+0x50`), đệ quy xuống mảng con `this[0xa]..this[0xb]` (`child->vtbl+0x28`). Không có caller trực tiếp: chỉ gọi qua vtable (quét caller dừng ở 6.720/301.572 hàm vì ngân sách 2 s) | `ev_9251dc93…`, `ev_6cd2a906…` |
| Điểm gọi `Sleep` | 19 (IAT `0x1442a077c`) | `ev_a03dc5fa…` |
| Điểm gọi `EnterCriticalSection` | ~260 (IAT `0x1442a076c`) | `ev_9cd5878b…` |
| `F_1419fbf60` (nóng ở FD4JobWorker trong profile cũ) | **`DLLightMutex::Lock`** (chuỗi `..\..\Source\win32\DLLightMutex.cpp`, "Illegal timeout value"): chỉ nhận timeout INFINITE, rồi `EnterCriticalSection(this+8)`; `push rbx; sub rsp,0x20; call [EnterCriticalSection]` → ở shim, người gọi thật nằm ở `[rsp+0x30]` | `ev_6daa7b9e…`, `ev_0c1a489b…` |

| `sub_141a3c2c0` | **`Yield()` của engine**: `xor ecx,ecx; jmp [Sleep]` = `Sleep(0)` (tail jump: ở shim, `[rsp]` là người gọi thật) | `ev_fecaa06a…`, `ev_03c2b402…` |
| Ai gọi `Yield()` | trực tiếp: `0x141a3ca00` (lớp bọc thứ hai), `0x141b5aa10`, `0x142695890`; qua `0x141a3ca00`: 21 hàm (`0x1402259b0`, `0x1403f1e70`, `0x1403f5160`, 7 hàm `0x141b00a70`..`0x141b0b1a0`, 3 hàm `0x141de7760`..`0x141de85b0`, 7 hàm `0x1424bb0a0`..`0x1424bc360`) | `ev_8acdbd6f…`, `ev_759438a3…` |
| `0x142695890` | **spin-wait trên pool**: `obj = sub_14265db90(pool@0x143f42240); while (!obj) { Yield(); obj = sub_14265db90(pool); }`, rồi trả lại bằng `sub_14265db10` | `ev_a6e9af97…` |
| `0x141b5aa10` | spin-wait: `while (sub_141b63380() == 0xa) Yield();` | `ev_e2a25546…` |
| `0x1424bb0a0` | spin-wait chờ hàng đợi rút bớt: khi `this[0x45d] > this[0x466]`, đánh thức bên tiêu thụ (`sub_141ae6930(this+0x8a0)`) rồi `Yield()` tới khi đầu hàng đợi `this[0x45c]` đổi | `ev_11bdf530…` |
| `F_142654bd0` (luồng chính, profile cũ) | điều phối: quét mảng phần tử 16 byte tìm cờ `+0x32`, gọi callback ảo, quét lại từ đầu (bình phương theo số việc chờ); cuối cùng xóa cờ `+8`. Logic game: không đổi | `ev_b6659f27…` |
| `sub_1402f74d0` | lớp thread cơ sở: cấp phát 0xC0 byte, dựng luồng (`sub_141a3c560`), khởi động (`sub_141a3c990`), lưu id (`sub_141a3c930`) | `ev_8500b647…` |

Engine chờ bằng "thăm dò + `Sleep(0)`" ở khoảng 23 nơi. Trên iOS, `sched_yield` trả về ngay khi nhân không có luồng nào
khác chờ chạy: vòng chờ đốt CPU 100% trong lúc chờ luồng khác (thường là worker trên nhân E). Dòng `[hot]` sẽ cho
biết nơi nào nóng trên luồng chính (146–408 `Sleep(0)` mỗi khung hình đo được ở B1).

Hệ quả: phần lớn khóa của engine đi qua một hàm bọc, nên dòng `[hot]` (patch 0015) ghi hai cấp người gọi (địa chỉ
trả về ở `[rsp]` và địa chỉ code tiếp theo trên stack guest), nếu không mọi khóa sẽ hiện là `F_1419fbf60`.

Việc GXWorker làm (kết luận hiện có): các worker chạy việc dựng lệnh vẽ (duyệt cây scene với nhiều lời gọi ảo nhỏ).
Đây là kiểu code mà chi phí lời gọi gián tiếp của code dịch (`call_ind`, xả/nạp thanh ghi quanh lời gọi) chiếm phần
lớn; PGO với indirect call promotion nhắm đúng vào đó (ARM64_OPTIMIZATION.md). Phân bổ thời gian thật của GXWorker
trong bản build hiện tại: chờ profile mới.

## 4. Chưa biết

- Hàm nào nóng nhất với bản build hiện tại (DXVK native): cần phiên profile trên iPad (`profile60.env`).
- Tên class (RTTI) của các hàm trên: cần phân tích đầy đủ (xem §2).
