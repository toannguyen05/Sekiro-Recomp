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
40 fps đứng yên ~4,0 ms. `thermal` luôn là 0 trong cả hai: xung bị hạ khi tải cao, trước khi báo nóng; fps 60 dao
động theo. Cơ chế chưa xác lập (BENCHMARK_RESULTS.md §10). Giảm tổng công việc CPU (mọi luồng) là cách giữ xung cao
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

## 4b. Số liệu đầu tiên của B0 trên iPad (phiên khảo sát 26/11)

CPU mỗi khung hình khi chơi: **GXWorker 21,5 ms**, main 11,7, metal/system 7,9, dxvk-cs 7,2, game-other 6,8,
FD4JobWorker 6,6 (BENCHMARK_RESULTS.md §5). Đồng bộ: 230.000–540.000 lần chờ mỗi giây, ~95% xong ngay nhưng đều
qua mutex toàn cục; 64.000–165.000 lần critical section tranh chấp mỗi giây (THREADING_OPTIMIZATION.md §4).
Đây là lý do của thay đổi đầu tiên (patch 0014).

## 4c. Vì sao 60 fps lúc đầu rồi tụt còn ~47 (A/B 26/11, `ab1-on.log`, `ab4-off.log`)

Đứng yên trong cùng cảnh, **số lệnh mỗi khung hình không đổi** (~250–260 M): game không làm thêm việc. Cái đổi là chỗ
chạy:

| ab1-on, lúc | fps | lệnh M/khung hình | lệnh trên nhân P | năng lượng CPU/khung hình | công suất CPU | luồng chính |
|---|---|---|---|---|---|---|
| 116–121 s | 60 | 259–260 | 60–62% | 78–80 mJ | ~4,7 W | 8,4 ms, 99% trên nhân P |
| 131 s về sau | 47–48 | 251–258 | 3–7% | ~20 mJ | ~1 W | ~17 ms, phần lớn trên nhân E |

ab4-off cho cùng hình dạng (60 fps ở ~4,2 W, rồi phần nhân P giảm dần 74% → 41% → 0%, fps 60 → 58 → 47 → 43).
Thermal 0 suốt, không tiết kiệm pin: sau vài chục giây ở ~4–5 W, **CPU của app bị hạn chế** (~1 W, cả luồng chính sang
nhân E). Cơ chế chưa xác lập (BENCHMARK_RESULTS.md §10). Ở 60 fps trên nhân P, app cần ~70–80 mJ CPU mỗi khung hình.

Hệ quả: 60 fps ổn định cần (a) iOS giữ luồng chính trên nhân P (work interval: A/B `bench60-ab-workgroup.env`), hoặc
(b) giảm năng lượng CPU mỗi khung hình đủ nhiều để không vượt giới hạn (GXWorker ~22–29 ms/khung hình là nhóm lớn
nhất), hoặc cả hai. Không có số nào cho thấy giảm đồ họa sẽ giải quyết (đã ở LOW).

## 4d. Kiểm lại nguyên nhân P → E: chính sách real-time (giả thuyết, chưa kiểm chứng)

`SEKIRO_RT=1` (đang dùng) đặt luồng chính và dxvk-cs vào THREAD_TIME_CONSTRAINT_POLICY: chu kỳ 16,7 ms, **ngân sách
tính toán 10 ms** (`boot_ios.m` `set_realtime`). XNU hạ một luồng real-time chạy quá ngân sách mà không nhả CPU
xuống ưu tiên thường trong một thời gian (fail-safe). Trong các log A/B, việc chuyển sang nhân E xảy ra đúng khi luồng
chính vượt ~10 ms mỗi khung hình (ab1: 8,4 → 11,2 → 17 ms; ab4: lên ~11 ms ở t≈156 s rồi rời nhân P), và `[power]`
tính CPU của luồng chính vào QoS "DEF". Ngược lại: luồng probe (không real-time, QoS user-interactive) cũng chạy trên
nhân E, nên giới hạn ở mức hệ thống vẫn có thể là nguyên nhân. Phân xử bằng A/B 4 cấu hình (`sched-variants.env`):
RT tắt / RT 10 ms / RT 16 ms / RT + work interval (work interval cần RT; `sekiro_frame_boundary` mở interval
16,6 ms ở bộ giới hạn khung hình của game: `tools/probes.txt` `0x1411ab887`).

## 4e. Lượt 1 của phiên lập lịch (26/11, B2, `sched1-rt1.log`) và dòng `[hot]` đầu tiên

Vào game ở t≈66 s: 57–60 fps trên nhân P (luồng chính 7,9–8,6 ms/khung hình, 99% trên nhân P, CPU 4,1–4,7 W) tới
t≈121 s; t=126: 2,5 W, t=131: **0,9 W**, 44 fps, luồng chính 17,7 ms. **Luồng chính dưới ngân sách real-time 10 ms ngay
trước khi bị chuyển** → giả thuyết "fail-safe real-time" (§4d) không khớp lượt này; khớp hơn: một hạn chế ở mức
hệ thống sau ~60 s ở ~4,5 W (~1 W sau đó). Mục tiêu, nếu mức đó giữ nguyên: luồng chính < 16,7 ms trên nhân E và ít
việc hơn ~30% (BENCHMARK_RESULTS.md §10).

`[hot]` lúc 60 fps (t=105–121 s), mỗi giây:
- **Một khóa** (`0x70000004c0`, `DLLightMutex` của bộ chạy tác vụ nhiều pha FD4) nhận gần hết tranh chấp: ~110k lần,
  chủ yếu từ `F_14267a1c0+0x70` (43–48k, đang bị FD4JobWorker giữ 56%) và `F_142679ff0+0x38` (35–38k).
- Chờ: `DLConditionSignal::Wait` (`F_141a5bc80`) từ `F_14267a1c0+0x54`: 136–146k lần, event manual-reset (đường nhanh 0014).
- **Luồng chính `Sleep(0)`: ~45k lần** (≈750 mỗi khung hình) trong `F_1403f1e70+0xf5` (33–37k) và `F_1403f5160+0x45` (9k).

Ghidra (project đầy đủ, `ios/build/ghidra/out/hot-b2.c`): `F_1403f1e70`/`F_1403f5160` là **barrier fork-join**: tăng
nguyên tử bộ đếm "đã tới"; luồng chỉ số 0 (luồng chính) `while (arrived != n) Yield();` rồi đặt lại bộ đếm và
`DLConditionSignal::Signal` thả các worker; các worker chờ chặn trên event. → luồng chính quay vòng chờ worker: trên nhân
P đốt điện chỉ để chờ (đẩy app tới giới hạn công suất); trên nhân E chiếm thời gian của chính các worker nó chờ.
`F_14267a1c0` (bước của bộ chạy tác vụ, gọi từ `F_14267abd0`): đếm, chờ event của worker, khóa, chuyển pha 1→2→3, đặt
event cho 5 worker, mở khóa; `F_142679ff0`: khóa, kiểm tra, mở khóa.

Hệ quả cho các lượt tiếp theo (đã sắp lại): `SEKIRO_YIELD_NAP=1` (0016: vòng `Yield()` ngủ 20 µs sau 64 lần), `RT_NCPU=6`
(ít worker → ít luồng tranh khóa `0x70000004c0` và nhân E), cả hai, rồi mới tới RT=0 và work interval.

## 5. Giả thuyết, xếp theo khả năng có tác động

| # | Giả thuyết | Bằng chứng hiện có | Cách xác nhận |
|---|---|---|---|
| 1 | Thứ tự bộ nhớ TSO (LDAPR trên mỗi load) làm code đã dịch chậm đáng kể | Micro-benchmark M1 Pro: 3,5× trên vòng cập nhật struct trong L1 (ARM64_OPTIMIZATION.md); 66% điểm load là load có thứ tự | `[tso]` trên M4; A/B một thay đổi nới có chọn lọc |
| 2 | GXWorker tốn chi phí cố định do đánh thức/chờ | Tỉ lệ 0,82 so với 0,67 của fps; B0: 117–131 lần chờ mỗi khung hình, nhưng FD4JobWorker mới là nhóm chờ nhiều nhất (3.500–10.800) | profile `[sample]` của GXWorker |
| 2b | Chi phí đồng bộ của runtime (mutex `hmu` cho mọi lần chờ, critical section tranh chấp, `Sleep(0)`) | B0: các số ở §4b | A/B patch 0014; rồi spin của critical section |
| 3 | Luồng chính chờ việc chạy trên nhân E (priority inversion do `SEKIRO_LOW_QOS`) | Chưa có | `[sync]` main: thời gian bị chặn mỗi khung hình theo loại chờ |
| 4 | Bố cục code (145 MB `__TEXT`) gây miss I-cache/iTLB | Chưa có | A/B với order file từ `Sekiro-profile.txt`, hoặc PGO |
| 5 | Driver GPU (KosmicKrisp/Metal) tốn CPU mỗi lần submit | dxvk-cs 24%, luồng Metal ~21% | `[cpu]` nhóm metal/system + số commit/encoder của MESA_KK_STATS |
