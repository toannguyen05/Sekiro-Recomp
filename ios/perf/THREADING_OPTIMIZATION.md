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

## 4. Các thay đổi, chỉ làm khi `[sync]` cho thấy cần

| Thay đổi | Điều kiện kích hoạt | Rủi ro phải kiểm |
|---|---|---|
| Spin thích ứng cho critical section (đổi số vòng 64) | nhiều `cs slow`, phần lớn ngủ | độ trễ khung hình; đo cả 40 và 60 fps |
| `hmu` → khóa theo đối tượng hoặc `os_unfair_lock` (có priority donation) | `handle mutex contended` cao, luồng chính chờ `hmu` | deadlock khi chờ nhiều đối tượng; mất wakeup |
| SRW bằng khóa không broadcast | SRW wait nhiều | đói (starvation) writer/reader |
| Bỏ `SEKIRO_LOW_QOS` cho nhóm mà luồng chính đợi | luồng chính bị chặn chờ việc trên nhân E | nhiệt, điện năng (`[power]`) |

Mỗi thay đổi: một commit riêng, chạy lại `wait_stress.c`, A/B trên iPad (BENCHMARK_RESULTS.md).
