# Đường đồ họa

Từ renderer của game tới GPU: phần nào sửa được trong repo này, và đã đo được gì.

## 1. Đường đi

game (D3D11, code đã dịch) → COM bridge (`ios/native-dxvk/bridge`) → DXVK 2.7.1 **native** (`ios/native-dxvk`,
patch `dxvk-2.7.1-ios.patch`) → Vulkan → KosmicKrisp (`libvulkan_kosmickrisp.dylib`, Mesa, **chỉ có binary**) →
Metal 4.

Sửa được trong repo: DXVK (mã nguồn + patch) và lớp `ios/runtime/vk_ios.c`. KosmicKrisp: cần mã nguồn Mesa và
các patch của DOOM-Recomp; không có trong repo này.

## 2. Đã đo

| Số liệu | Giá trị | Nguồn |
|---|---|---|
| dxvk-cs (luồng dịch lệnh D3D11 → Vulkan, gồm cả CPU của KosmicKrisp khi encode) | 23,8% một nhân ở 60 fps | log-native-1338 `[perf]` |
| Luồng Metal/IOKit không tên + `q:com.Metal4.SubmissionQueue` | ~21% + 3,6% | như trên |
| Mỗi khung hình ở menu: commit / command buffer / render encoder / compute encoder / Vulkan barrier | 3,0 / 3,5 / 6,4 / 1,4 / 12,9 | log 23/11 trên iPad, MESA_KK_STATS |
| Mỗi khung hình khi chơi (log cũ) | 4,1 / 6,3 / 80,1 / 17,0 / 173,5 | log-sample-1117 |
| `kk_timeline_wait` | chờ chặn (`waitUntilSignaledValue`), không thăm dò | otool, REA_ANALYSIS.md |
| Compile pipeline chậm (ms) | 146–251 ms mỗi lần trong lần chạy đầu sau khi cài lại | log 23/11 |

## 3. Đã có từ trước (không làm lại)

Bỏ chờ present (`VK_KHR_present_wait` tắt), submit Metal 4 nhẹ hơn (một commit mỗi submit, residency set chỉ
commit khi đổi), MetalFX, đường tiler của DXVK, pipeline cache trên đĩa, async pipelines (tùy chọn, mặc định tắt,
**chưa đo**).

## 4. Hướng tiếp theo, chỉ khi số liệu chỉ ra

- `[cpu]` tách CPU của dxvk-cs và nhóm metal/system mỗi khung hình; so với số encoder/barrier của MESA_KK_STATS để
  biết chi phí mỗi encoder.
- Phía DXVK (sửa được): gộp render pass, giảm barrier dư, nếu số liệu cho thấy chi phí nằm ở đó.
- Async pipelines: A/B để đo hitch khi vào khu vực mới (p99, số khung hình > 50 ms).
- Không đổi chất lượng đồ họa, không tăng độ trễ input.
