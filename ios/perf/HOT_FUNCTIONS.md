# Hàm nóng

Hàm nào tốn CPU nhất, và hàm nào đáng thay bằng bản native. **Bảng dưới đây lấy từ log profiler cũ**
(`log-sample-1117`, đo khi DXVK còn là code dịch, sampler tự tốn ~28% một nhân). Code game không đổi nên tên hàm
vẫn đúng, nhưng tỉ lệ của bản build hiện tại phải đo lại (`profile60.env` → `[sample]` và `Sekiro-profile.txt`).

## 1. Bảng (cửa sổ 15 s cuối của log-sample-1117)

"% mẫu bận" là tỉ lệ trong các mẫu luồng đó đang chạy; "≈ % một nhân" = % mẫu bận × tỉ lệ thời gian luồng bận.

| Hàm | Luồng | % mẫu bận | ≈ % một nhân | Là gì (REA_ANALYSIS.md) |
|---|---|---|---|---|
| `F_14508ae50` | g456 (fmod) | 30,0 | ~4 | trong fmodex64 (DLL dịch); chưa phân tích |
| `F_142654bd0` | game main | 3,3 | ~2,5 | chưa phân loại |
| `F_140f3ac20` | FD4JobWorker:1–3 | 14,5–18,5 | ~1,5 mỗi luồng | cập nhật blend/LOD (toán float) |
| `F_14267abd0` | FD4JobWorker, main | 8–11 / 1,7 | ~1 | vòng điều phối máy trạng thái + `std::map` |
| `F_140161830` | FD4JobWorker | 7,6–10,5 | ~0,8 | hàm phụ của `F_140f3ac20` |
| `F_14219f800` | GXRenderThread | 8,6 | ~0,9 | chưa phân loại |
| `F_142118ee0`, `F_142160290` | EzWorkPool_TypeD1 | 10,6 mỗi hàm | ~0,5 | chưa phân loại |
| `I_kernel32_dll_EnterCriticalSection` | FD4JobWorker, main | 3–8 / 1,0 | ~2 tổng | runtime (THREADING_OPTIMIZATION.md) |

## 2. Kết luận hiện tại

- **Luồng chính có profile phẳng**: hàm nóng nhất chỉ 3,3% số mẫu bận (~2,5% một nhân). Thay một vài hàm bằng
  native không thể làm thay đổi đáng kể luồng quyết định fps; chỉ thay đổi ở mức code generator (áp lên cả
  237k hàm) mới làm được. Cần xác nhận lại bằng profile mới.
- Các hàm tập trung nằm ở luồng nhỏ (fmod, worker trên nhân E). `F_14508ae50` (fmod) là ứng viên native/NEON
  đầu tiên nếu profile mới xác nhận ~4% một nhân; phải phân tích nó (vòng mix âm thanh?) trước khi kết luận.
- **Chưa có ứng viên thay thế native nào đủ bằng chứng.** Yêu cầu trước khi viết bản native: chức năng xác định
  được từ binary (Ghidra), đầu vào/đầu ra và tác dụng phụ rõ, kiểm thử so với bản dịch trên đầu vào ngẫu nhiên
  (như các hàm CRT ở `src/sekiro_native.c`), và tắt được qua `tools/native.txt` (rollback).

## 3. Đã thay native từ trước (không làm lại)

memcpy/memmove, memset, memcmp, memchr, strchr, strrchr, strstr, strcmp, strncmp, wcschr, wcsrchr, wcsstr,
wcsncmp, strcmp/strlen riêng của game (`src/sekiro_native.c`, `tools/native.txt`).
