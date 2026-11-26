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

## 4. Chưa biết

- Hàm nào nóng nhất với bản build hiện tại (DXVK native): cần phiên profile trên iPad (`profile60.env`).
- Tên class (RTTI) của các hàm trên: cần phân tích đầy đủ (xem §2).
