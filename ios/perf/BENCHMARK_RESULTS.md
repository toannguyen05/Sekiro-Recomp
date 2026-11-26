# Kết quả benchmark

Mọi phép đo dùng để quyết định thay đổi nào được giữ. Quy trình: `ios/tools/bench/README.md`. So sánh:
`python3 ios/tools/bench/analyze_log.py A.log B.log --md`.

## 1. Quy tắc

- Cùng chỗ đứng (một Sculptor's Idol cố định), cùng cấu hình đồ họa (`GraphicsConfig.xml.low`), cùng giới hạn fps,
  máy nguội 10 phút, không cắm sạc, 3 phút không chạm.
- Một cặp A/A trước: chênh lệch giữa hai lần chạy cùng bản build là mức nhiễu; thay đổi nhỏ hơn mức đó không phải kết quả.
- Số liệu không phụ thuộc xung iOS chọn: lệnh, năng lượng (mJ) và CPU ms **mỗi khung hình**. Người chơi thấy:
  fps, 1% low, p95/p99.
- 60 fps là mục tiêu chính; 40 fps đo kèm.

## 2. Các bản build

| Bản | Commit | Nội dung | Trạng thái |
|---|---|---|---|
| B0 | `db6866b` | baseline + đo đạc (`ios/build/Sekiro-B0-instrumented.ipa`) | **chưa đo trên iPad** |

## 3. Số liệu cũ (trước bản đo đạc, chỉ có `[fps]` và `[perf]`)

Trung bình sau khi load, iPad Pro M4:

| Log | Cấu hình | fps TB | fps thấp nhất (cửa sổ 5 s) | Cửa sổ có khung > 50 ms | Probe CPU (xung) |
|---|---|---|---|---|---|
| log-opt-1211 | 60 fps, MetalFX | 57,5 (trung vị 60) | | 4/34 | 5,66 ms TB |
| log-native-1338 | 60 fps, DXVK native, không MetalFX | 56,2 | 43,1 | 21/52 | 4,45–6,07 ms |
| log-native2-1353 | như trên | 57,3 | 45,6 | 7/34 | 4,08–5,71 ms |
| log-40fps-1400 | 40 fps, 120 Hz, MetalFX | 40,0 | 39,1 | 17/55 | ~4,0 ms, ổn định |
| log-relaxed-1229 | `RT_ORDER_RELAXED` (chẩn đoán) | **treo lúc khởi động** | | | |

## 4. Đo trên Mac (M1 Pro, micro-benchmark): ARM64_OPTIMIZATION.md §2

## 5. Kết quả B0 và các thay đổi

Chưa có: cần phiên đo trên iPad (A/A bằng B0 ở 60 fps, một lần 40 fps, một phiên profile). Bảng sẽ được điền
bằng đầu ra của `analyze_log.py --md`.
