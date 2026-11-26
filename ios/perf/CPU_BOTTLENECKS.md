# CPU bottleneck

CPU đang đi đâu, đo bằng gì, và những gì còn chưa biết. Số liệu dưới đây lấy từ các log có sẵn của các phiên
trên iPad Pro M4 (`ios/build/deploy/log-*.log`); số liệu mới của bản build hiện tại sẽ có sau phiên đo
(BENCHMARK_RESULTS.md).

## 1. CPU thật theo luồng (dòng `[perf]`, `thread_basic_info`)

Trung bình 2/3 cuối mỗi phiên (bỏ đoạn load), % của một nhân:

| Nhóm luồng | 60 fps, DXVK native (log-native-1338, ~5 phút) | 40 fps, 120 Hz (log-40fps-1400) | Tỉ lệ 40/60 |
|---|---|---|---|
| game main | 53,2 | 34,4 | 0,65 |
| 7 × GXWorker | 7 × ~11,8 = **82** | 7 × ~9,7 = 68 | **0,82** |
| 4 × FD4JobWorker | ~28 | ~16 | 0,57 |
| dxvk-cs | 23,8 | 13,3 | 0,56 |
| luồng không tên (Metal/IOKit, GCD) | 21,2 | 8,4 | 0,40 |
| g444 (luồng game không tên) | 6,8 | 4,7 | |
| GXRenderThread | 5,8 | 3,5 | |
| EzWorkPool (D1, B3) | ~7 | ~3 | |
| **Tổng các luồng ≥ 3%** | **~258** | **~169** | 0,66 |

Tỉ lệ fps là 0,67. Luồng chính, dxvk-cs và FD4JobWorker giảm đúng theo fps: việc của chúng tính theo khung
hình. **GXWorker chỉ giảm còn 0,82**: có một phần chi phí cố định, có thể là đánh thức/chờ/thăm dò. Cần dòng
`[sync]` mới để biết.

Lưu ý loại nhân: `SEKIRO_LOW_QOS` đưa GXWorker, FD4JobWorker, EzWorkPool… xuống QoS utility (nhân E, xung thấp),
nên % của chúng không so trực tiếp được với main/dxvk-cs về nhiệt và điện năng.

## 2. Xung CPU

Probe CPU (cùng một đoạn tính toán, đo mỗi 5 s): ở 60 fps dao động 4,1–6,1 ms (xung bị hạ tới ~1,5 lần), ở
40 fps đứng yên ~4,0 ms. `thermal` luôn là 0 trong cả hai. Kết luận: iOS hạ xung nhân P do giới hạn điện năng
khi tải cao, trước khi báo nóng; fps 60 dao động theo. Giảm tổng công việc CPU (mọi luồng) là cách giữ xung cao
cho luồng chính.

## 3. Sửa lại các diễn giải trước

- **"system 1,31 nhân" trong log profiler cũ là sai nhãn.** Profiler chỉ coi mẫu là "kernel" khi PC nằm trong
  `libsystem_kernel`; `iokit_user_client_trap` nằm ở thư viện khác, nên một luồng **bị chặn** chờ Metal/IOKit
  bị tính là bận. `kk_timeline_wait` là chờ chặn thật (REA_ANALYSIS.md). Profiler mới tách mẫu bị chặn bằng
  `run_state`.
- **Spin khóa nhỏ.** `EnterCriticalSection` là 3–8% số mẫu *bận* của các luồng chỉ dùng 5–8% một nhân: khoảng
  **2% một nhân** trên tổng ~258%. Lần trước tôi nói "5–8% thời gian các luồng job" là phóng đại. Mẫu PC không
  tách được đường không tranh chấp và vòng spin; bộ đếm `[sync]` mới tách được. **Chưa xác lập.**
- Log profiler cũ (log-sample-1117) được đo **trước khi DXVK chạy native**, và bản thân sampler tốn ~28% một
  nhân: không dùng tỉ lệ của nó cho bản build hiện tại.

## 4. Đo bằng gì từ giờ (bản build B0, commit `cb25f29`, `db6866b`)

| Dòng log | Cho biết |
|---|---|
| `[fps]`, `[ft]` | fps, p50/p95/p99, 1% low, hitch; từng frame time (`SEKIRO_BENCH=1`) |
| `[cpu]` | CPU ms mỗi khung hình theo nhóm luồng, chính xác (thời gian user+system) |
| `[power]` | lệnh, chu kỳ, **năng lượng (mJ) mỗi khung hình**, % trên nhân P, CPU theo QoS, wakeup |
| `[sync]` | critical section tranh chấp, mutex handle, wait/wake, SRW, CV, Sleep/SwitchToThread; thời gian luồng chính bị chặn mỗi khung hình |
| `[tso]` | chi phí thứ tự bộ nhớ x86 trên nhân P và E của chính thiết bị |
| `[sample]` (phiên profile riêng) | hàm nóng theo luồng, mẫu chạy/bị chặn, hàm game nào gọi vào runtime; `Sekiro-profile.txt` |

## 5. Giả thuyết, xếp theo khả năng có tác động

| # | Giả thuyết | Bằng chứng hiện có | Cách xác nhận |
|---|---|---|---|
| 1 | Thứ tự bộ nhớ TSO (LDAPR trên mỗi load) làm code đã dịch chậm đáng kể | Micro-benchmark M1 Pro: 3,5× trên vòng cập nhật struct trong L1 (ARM64_OPTIMIZATION.md); 66% điểm load là load có thứ tự | `[tso]` trên M4; A/B một thay đổi nới có chọn lọc |
| 2 | GXWorker tốn chi phí cố định do đánh thức/chờ | Tỉ lệ 0,82 so với 0,67 của fps | `[sync]` nhóm GXWorker: số wait/wake, poll thất bại mỗi khung hình |
| 3 | Luồng chính chờ việc chạy trên nhân E (priority inversion do `SEKIRO_LOW_QOS`) | Chưa có | `[sync]` main: thời gian bị chặn mỗi khung hình theo loại chờ |
| 4 | Bố cục code (145 MB `__TEXT`) gây miss I-cache/iTLB | Chưa có | A/B với order file từ `Sekiro-profile.txt`, hoặc PGO |
| 5 | Driver GPU (KosmicKrisp/Metal) tốn CPU mỗi lần submit | dxvk-cs 24%, luồng Metal ~21% | `[cpu]` nhóm metal/system + số commit/encoder của MESA_KK_STATS |
