# Threading và job system

Cơ chế đồng bộ của runtime, những gì đã đo, và các thay đổi chỉ làm khi số liệu cho phép.

## 1. Runtime hiện tại (đọc từ mã nguồn)

| Primitive Windows | Cài đặt (framework/runtime) |
|---|---|
| CRITICAL_SECTION | khóa nằm ngay trong struct của guest: 1 CAS khi không tranh chấp; tranh chấp thì spin 64 vòng (`yield`) rồi ngủ bằng `os_sync_wait_on_address` (kernel32.c) |
| Event, semaphore, mutex, wait | **một mutex toàn cục `hmu`** cho mọi đối tượng; mỗi luồng chờ có condition variable riêng, đăng ký lên đối tượng; SetEvent/ReleaseSemaphore chỉ đánh thức người chờ của đối tượng đó (handles.c) |
| SRW lock | mutex + condvar, `broadcast` ở mỗi lần unlock |
| CONDITION_VARIABLE | mutex + condvar + số thứ tự |
| SwitchToThread | `sched_yield`; sau 64 lần gọi cách nhau < 50 µs thì ngủ 20 µs |
| Sleep(0) / Sleep(n) | `sched_yield` / `nanosleep` |

Các luồng job: 7 GXWorker, 4 FD4JobWorker, EzWorkPool (D1, B1, B3), GXRenderThread. `SEKIRO_LOW_QOS` đưa các luồng
worker xuống QoS utility (nhân E).

## 2. Đã đo

- `EnterCriticalSection`: ~2% một nhân trong log profiler cũ (HOT_FUNCTIONS.md). Mẫu PC không tách được đường
  không tranh chấp và vòng spin: **chưa xác lập** là có tranh chấp.
- GXWorker: CPU chỉ giảm còn 0,82 khi fps giảm còn 0,67 (CPU_BOTTLENECKS.md): có phần cố định; nguyên nhân chưa biết.
- Hàm nóng nhất của FD4JobWorker (`F_140f3ac20`) và `F_14267abd0` là tính toán thật, không phải vòng chờ
  (REA_ANALYSIS.md).

## 3. Bộ đếm mới (patch 0012/0013, B0)

Đếm theo từng luồng, chỉ ở đường chậm, không chung cache line:
- critical section: lần vào gặp khóa đang giữ, số lần lấy được khi spin, số lần ngủ và thời gian ngủ, số lần
  đánh thức;
- `hmu`: số lần gặp đang bị giữ, thời gian chờ;
- wait: số lần gọi, xong ngay, poll (timeout 0) thất bại, bị chặn (và bao lâu), hết giờ; số luồng được đánh thức;
- SRW, CV: số lần phải chờ và thời gian; Sleep(0), Sleep(n), SwitchToThread và số lần ngủ.

Báo cáo theo nhóm luồng (main, GXWorker, FD4JobWorker, EzWorkPool, GXRenderThread, dxvk, other), kèm **thời gian
luồng chính bị chặn mỗi khung hình theo loại chờ**: đây là số liệu quyết định có tối ưu threading hay không.

Kiểm tra: `framework/tests/wait_stress.c` với `handles.c` đã vá 0013 (4 producer, 8 consumer, 800.000 release):
3 lần chạy đều **OK** (semaphore nhận đủ, event không đánh thức thừa).

## 4. Đo trên iPad (B0, phiên khảo sát 26/11, chơi tự do, có bật HUD)

Log: `ios/build/deploy/log-B0-survey-1824.log` (không phải phiên đo chuẩn: dùng để biết cái gì lớn).

| Mỗi giây (đoạn chơi) | Giá trị |
|---|---|
| `WaitForSingleObject`/`WaitForMultipleObjects` | **230.000–540.000**, ~95% xong ngay (đối tượng đã báo hiệu) |
| `hmu` bị tranh chấp | 3.300–4.700 lần, ~51–70 ms chờ |
| Critical section gặp khóa đang giữ | 64.000–165.000 (85–90% lấy được khi spin), 10.000–21.000 lần ngủ (63–94 ms) |
| `Sleep(0)` | 7.000–22.000 (phần lớn từ luồng chính: 146–408 mỗi khung hình) |
| SetEvent / ReleaseSemaphore | 11.000–44.000 / 5.000–6.000 |

Theo nhóm, mỗi khung hình: **FD4JobWorker 3.500–10.800 lần chờ** và 1.000–3.200 lần vào critical section bị tranh
chấp; luồng chính 430–510 lần chờ, 140–310 lần tranh chấp, bị chặn 1,2–2,0 ms (chờ) + 0,15–0,41 ms (critical section).

## 5. Đã làm: chờ không khóa trên đối tượng đã báo hiệu (patch 0014, commit `4686f88`)

- `WaitForSingleObject` trên một event hoặc semaphore đã báo hiệu trả về ngay, không lấy `hmu`. Event manual-reset
  chỉ đọc; event auto-reset và semaphore lấy bằng compare-and-swap.
- Dưới `hmu`, việc lấy cũng là CAS (có thể thất bại: người chờ kiểm tra lại); wait-all không lấy được hết thì trả
  lại; `ReleaseSemaphore` cộng bằng CAS. `hmu_lock` kết thúc bằng release fence, để dữ liệu ghi trước khi đặt event
  (kết quả I/O overlapped, kết quả job) có thứ tự trước trạng thái mà đường nhanh đọc.
- Tắt bằng `SEKIRO_FASTWAIT=0` (cùng binary). `bench60-ab.env` tự luân phiên bật/tắt giữa các lần mở app.

Kiểm tra trên Mac (M1 Pro): `wait_stress.c` OK 5/5; stress mới (wait-all đua với các lần chờ không khóa trên
{semaphore, event auto-reset}; 200.000 lần chuyển dữ liệu qua event manual-reset): OK, không thấy dữ liệu cũ, khi
bật và khi tắt.

| Một lần chờ xong ngay | 1 luồng | 4 luồng | 8 luồng |
|---|---|---|---|
| Event manual-reset, đường nhanh | 22 ns | 21 ns | 28 ns |
| Event manual-reset, cũ (qua `hmu`) | 188 ns | 945 ns | 1.510 ns |
| Chờ + đặt lại event auto-reset / semaphore, đường nhanh | (nhiễu) | ~600 ns | ~960–1.020 ns |
| Như trên, cũ | (nhiễu) | ~1.250 ns | ~1.750–1.880 ns |

(Với 1 luồng, số dao động 290–1.470 ns giữa các lần đo ở mọi bản, do luồng phụ liên tục SetEvent trên `hmu`; fence
không đổi gì đo được.) **Trên iPad: chưa đo** (BENCHMARK_RESULTS.md).

## 5b. Vì sao tranh chấp critical section tăng gấp đôi sau 0014, và đo tiếp thế nào

So mã trước/sau (commit `4686f88`): 0014 chỉ bỏ `hmu` khỏi các lần chờ đã báo hiệu sẵn; không đổi critical section.
Trước đó mọi lần chờ của worker đi qua `hmu` (3.300–4.700 lần tranh chấp/s, 51–88 ms chờ/s): việc xếp hàng ở `hmu` làm
các worker chậm lại và giãn ra. Bỏ nút đó, worker chạy vòng job nhanh hơn (lần chờ +30%/s) và dồn vào các khóa của
chính game: số lần gặp khóa đang giữ 171–240k/s → 393–485k/s. fps vẫn +4%, luồng chính bị chặn −17%.

Phần lớn khóa của engine đi qua `DLLightMutex::Lock` (`F_1419fbf60`, REA_ANALYSIS.md §3b). Dòng `[hot]` (patch 0015)
cho biết từng khóa bị tranh chấp: địa chỉ khóa, hàm gọi (hai cấp: qua hàm bọc tới người gọi thật), nhóm luồng đang giữ.
Chưa đổi cơ chế khóa: chưa có bằng chứng khóa nào, giữ bao lâu.

## 5c. Chờ futex (patch 0018, `SEKIRO_FUTEXWAIT=1`, tắt mặc định)

Một lần chờ trên một event hoặc semaphore phải chặn thì ngủ bằng `os_sync_wait_on_address` trên chính giá trị đó, không
qua `hmu` và condition variable; SetEvent/ReleaseSemaphore luôn đánh thức cả hai kiểu người chờ (đổi cờ lúc chạy vẫn an
toàn). Trên Mac: CPU mỗi job −14%, thời gian kernel −25%. Trên iPad (BENCHMARK_RESULTS.md §10): đánh thức qua condition
variable ~500 → ~5 mỗi khung hình, tranh chấp `hmu` −75–80%, nhưng CPU, lệnh và năng lượng mỗi khung hình chênh ≤ 3%:
không đo được tác dụng.

## 6. Các thay đổi tiếp theo, chỉ làm khi `[sync]` cho thấy cần

| Thay đổi | Điều kiện kích hoạt | Rủi ro phải kiểm |
|---|---|---|
| Spin thích ứng cho critical section (đổi số vòng 64) | nhiều `cs slow`, phần lớn ngủ | độ trễ khung hình; đo cả 40 và 60 fps |
| `hmu` → khóa theo đối tượng hoặc `os_unfair_lock` (có priority donation) | `handle mutex contended` cao, luồng chính chờ `hmu` | deadlock khi chờ nhiều đối tượng; mất wakeup |
| SRW bằng khóa không broadcast | SRW wait nhiều | đói (starvation) writer/reader |
| Bỏ `SEKIRO_LOW_QOS` cho nhóm mà luồng chính đợi | luồng chính bị chặn chờ việc trên nhân E | nhiệt, điện năng (`[power]`) |

Mỗi thay đổi: một commit riêng, chạy lại `wait_stress.c`, A/B trên iPad (BENCHMARK_RESULTS.md).
