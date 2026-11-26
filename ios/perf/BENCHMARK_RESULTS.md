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
| B0 | `db6866b` | baseline + đo đạc (`ios/build/Sekiro-B0-instrumented.ipa`) | phiên khảo sát (dưới); chưa có phiên đo chuẩn |
| B1 | `b7de0f4` | B0 + chờ không khóa (patch 0014), `SEKIRO_FASTWAIT`, `SEKIRO_AB` (`ios/build/Sekiro-B1-fastwait.ipa`) | **A/B xong 26/11: giữ (§7)** |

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

## 5. B0, phiên khảo sát (26/11, chơi tự do có HUD, có load/chuyển cảnh: không dùng để so A/B)

`analyze_log.py ios/build/deploy/log-B0-survey-1824.log --from 190` (3.138 khung hình):

| | |
|---|---|
| fps TB / p50 / p95 / p99 | 39,9 / 17,1 ms / 25,2 ms / 34,3 ms (có cảnh load trong cửa sổ) |
| CPU ms mỗi khung hình | GXWorker 21,5 · main 11,7 · metal/system 7,9 · dxvk-cs 7,2 · game-other 6,8 · FD4JobWorker 6,6 · EzWorkPool 2,5 · dxvk-other 1,6 · GXRenderThread 1,1 · tổng 67,3 |
| Lệnh / chu kỳ mỗi khung hình, IPC | 150–260 M / 87–176 M, 1,4–1,7 (các cửa sổ chơi) |
| Năng lượng CPU | 17–32 mJ mỗi khung hình, 1,0–1,4 W (các cửa sổ chơi); trường P/E có số trên iOS |
| Phần trên nhân P | 33% thời gian CPU, 45% số lệnh; có cửa sổ chỉ 6–9% (việc bị dồn xuống nhân E) |
| Probe CPU (xung) | 5,79 ms TB (3,93 ms lúc khởi động): xung bị hạ |
| Đồng bộ | THREADING_OPTIMIZATION.md §4 |

Ghi chú: CPU của luồng chính và dxvk-cs được tính vào QoS "DEF" trong `[power]` (có thể do `SEKIRO_RT=1`, chính sách
time-constraint; chưa kiểm chứng).

## 6. Phiên đo tiếp theo

B1 + `bench60-ab.env`: 4 lần chạy liên tiếp (A B A B) tại cùng một tượng Phật, mỗi lần 3 phút không chạm, nguội
giữa các lần; so `SEKIRO_FASTWAIT=1` với `=0`. Thêm một phiên `profile60.env` để có `Sekiro-profile.txt`.

## 7. A/B patch 0014 trên iPad (26/11, B1 + `bench60-ab.env`)

4 lượt liên tiếp, cùng tượng Phật, đứng yên, không HUD, rút sạc: lượt 1 và 3 `SEKIRO_FASTWAIT=1`, lượt 2 và 4 `=0`.
So 80 s đầu của cảnh đứng yên (bắt đầu: cửa sổ đầu tiên có tổng CPU > 80 ms/khung hình; logs
`ios/build/deploy/ab1-on.log` … `ab4-off.log`). Xung như nhau ở cả 4 lượt (probe 5,58–5,61 ms), thermal 0.

| | 1 bật | 2 tắt | 3 bật | 4 tắt | bật vs tắt |
|---|---|---|---|---|---|
| fps | 48,15 | 46,04 | 47,80 | 46,20 | **+4,0%** |
| p50 / p99 ms | 20,6 / 26,7 | 21,7 / 28,7 | 20,7 / 29,0 | 21,5 / 28,4 | −4,4% / −2,5% |
| 1% low fps | 34,8 | 29,8 | 29,6 | 32,0 | +4,1% (nhiễu) |
| CPU main / GXWorker / FD4JobWorker / dxvk-cs ms/khung hình | 17,0 / 28,3 / 8,7 / 11,0 | 16,9 / 29,3 / 8,7 / 10,8 | 16,4 / 28,7 / 10,0 / 10,6 | 17,0 / 28,9 / 7,5 / 11,0 | |
| CPU tổng ms/khung hình | 87,7 | 88,5 | 87,7 | 87,4 | −0,3% |
| Lệnh M / năng lượng mJ mỗi khung hình | 252 / 20,0 | 264 / 22,2 | 258 / 21,4 | 259 / 21,1 | −2,6% / −4,4% |
| `hmu` tranh chấp /s (ms chờ /s) | 1.811 (33) | 5.361 (88) | 1.862 (39) | 4.453 (73) | **−63%** (−55%) |
| Lần chờ /s (không khóa) | 516k (503k) | 465k | 596k (582k) | 392k | |
| Critical section tranh chấp /s | 393k | 240k | 485k | 171k | **+114%** |
| Luồng chính bị chặn chờ ms/khung hình | 2,35 | 3,46 | 2,91 | 2,91 | −17% |

Kết luận: **giữ** (mặc định bật). Cả hai lượt bật nhanh hơn cả hai lượt tắt; chênh lệch (1,9 fps) lớn hơn độ lệch
giữa hai lượt cùng chế độ (0,2–0,35 fps). Tác dụng phụ: tranh chấp chuyển sang critical section của game (gấp đôi):
mục tiêu tiếp theo.

Quan sát quan trọng: trong cảnh này **luồng chính là nút cổ chai (~17 ms/khung hình) và iOS chuyển nó qua lại giữa
nhân P và E** (phần thời gian trên nhân P của nó theo từng cửa sổ 5 s: 0–100%, giảm dần; cả luồng probe ở QoS
user-interactive cũng chạy trên nhân E), dù thermal 0, không tiết kiệm pin. Chỉ 4–8% tổng CPU nằm trên nhân P.

## 8. Phiên đo tiếp theo (đã cài sẵn: B2 + `sched-variants.env`)

Bản build (đều có 0014 bật):

| Bản | Commit | Thêm gì | Dùng cho |
|---|---|---|---|
| B2 | `dba9c2f` | `[hot]` hai cấp (0015), `Sleep(0)` thích ứng 0016 (tắt, bật bằng biến), `SEKIRO_VARIANTS` | 7 lượt dưới đây |
| B2-pgogen | `034adf1` | `PGO=gen`: code có bộ đếm, ghi `Sekiro.profraw` mỗi 60 s | một lượt chơi huấn luyện ~10 phút |
| B3 | (0017) | `CONST_FASTTAB=1`: bảng gọi gián tiếp hằng số | A/B với B2 (cài xen kẽ) |

7 lượt của `sched-variants.env` (mỗi lượt: Continue, 4 phút không chạm, đóng, nguội ~5–10 phút; app chỉ giữ 5 log
nên kéo log sau lượt 4):

| Lượt | Cấu hình | Câu hỏi |
|---|---|---|
| 1 | `SEKIRO_RT=1` (như trước) | tham chiếu |
| 2 | `SEKIRO_RT=0` | real-time fail-safe có phải nguyên nhân chuyển xuống nhân E? |
| 3 | `SEKIRO_RT=1`, ngân sách 16 ms | như trên, giữ RT |
| 4 | `RT_NCPU=6` | ít worker hơn (runnable 153 ms vs CPU 87 ms mỗi khung hình: quá tải luồng) |
| 5 | `SEKIRO_WORKGROUP=1` | work interval giữ luồng chính trên nhân P? |
| 6 | `SEKIRO_YIELD_NAP=1` | vòng chờ `Yield()` bớt đốt CPU? |
| 7 | `SEKIRO_SAMPLE=1` | profile: hàm nóng của GXWorker và luồng chính, `[hot]` |

Sau đó: lượt huấn luyện PGO, rồi A/B PGO và B3; cuối cùng một lượt dài (30 phút) với cấu hình tốt nhất, đo ở 5/10/20/30 phút.

## 9. Phiên lập lịch (26/11, B2, `sched*.log`, `python3 ios/tools/bench/phases.py`)

Lượt 2 (`SEKIRO_YIELD_NAP=1` riêng) mất log (app chỉ giữ 5); lượt 6 (`SEKIRO_WORKGROUP=1`) **crash lúc khởi động**:
`AudioWorkIntervalCreate` bị truyền một `OSStatus*` vào chỗ `os_workgroup_attr_t` (sửa ở `03f4c73`, chưa đo lại).
Giai đoạn trên nhân P (30–60 s đầu trong game):

| | 1 gốc (RT=1) | 3 `RT_NCPU=6` | 4 `RT_NCPU=6` + `YIELD_NAP` | 5 `RT=0` |
|---|---|---|---|---|
| fps | 57,6 | 55,5 | 54,3 | **48,3** |
| CPU ms/khung hình | 50,1 | 48,0 | 49,0 | 50,8 |
| mJ/khung hình | 74,1 | 73,0 | 71,8 | 72,6 |
| CPU W | 4,28 | 4,09 | **3,85** | 3,51 |
| `Sleep(0)`/s | 43.773 | 37.458 | **5.723** | 28.326 |
| Tranh chấp CS/s | 113.006 | **85.825** | 100.041 | 89.798 |
| Hạ xuống ~0,9 W sau | ~60 s | ~40 s | ~40 s | ~60 s |

Kết luận: không cấu hình lập lịch nào tránh được giới hạn ~0,9 W (mọi lượt bị hạ sau 30–60 s); **real-time phải giữ**
(tắt: 48 fps ngay trên nhân P); `YIELD_NAP` làm đúng việc (−87% `Sleep(0)`, −10% công suất) nhưng fps hơi thấp hơn;
`RT_NCPU=6` −24% tranh chấp, CPU chỉ −4%. Các lượt kết thúc 0–20 s sau khi bị hạ: chưa đủ số liệu giai đoạn nhân E.

Profile (lượt 7, `[sample]`): CPU **trong kernel** (syscall) 1,3–2,6 nhân, ngang code game (1,8–2,6). GXWorker: bận 25%,
45% thời gian chạy ngoài code dịch: 24% từ `DLSemaphore::Wait` (`F_141b13dd0`; mọi GXWorker chờ một semaphore chung trong
`F_14038c880`), 13,7% trong `DxvkSharedAllocationCache::freeAllocation` (mutex chung của DXVK). FD4JobWorker: `rt_cs_enter`
15,2% (quay chờ critical section). → thay đổi tiếp theo: patch 0018 (chờ futex), A/B ở phiên sau (`bench60-futex-ab.env`, B4).

## 10. A/B futex (patch 0018, B4, 26/11, `futex*.log`)

Lần mở 2 (tắt) không vào được game: lỗi giữ vùng nhớ guest lúc khởi động ("the guest address range 0x140000000 was
not available", lỗi thỉnh thoảng có từ trước, không liên quan B4). Còn 3 lượt bật (1, 3, 5) và 1 lượt tắt (4).

**0018 có chạy**: khi bật, số lần đánh thức qua condition variable giảm từ ~500 xuống ~5 mỗi khung hình, tranh chấp
`hmu` từ 36–41 xuống 7–10 mỗi khung hình (26–32 → 4–8 ms chờ mỗi giây); số lần chờ bị chặn mỗi khung hình không đổi
(~220–228): vẫn những lần chờ đó, giờ ngủ trên futex.

**Không đo được tác dụng (≤ 3%).** Các lượt khác nhau trước hết ở mức CPU iOS cho sau khi hạ, không phải ở cờ:

| | 1 bật | 3 bật | 5 bật | 4 tắt |
|---|---|---|---|---|
| bị hạ sau khi vào game | 65 s | 60 s | 20 s | 25 s |
| công suất CPU sau đó | 0,76–0,99 W; từ +35 s: 1,0–1,16 W | 0,92–0,99 W | 0,83 W | 0,74–0,92 W |
| phần lệnh trên nhân P | 0–8%; từ +35 s: 17–30% | 5–9% | 3% | 0–7% |
| fps | 38–51; từ +35 s: 54–56 | 47 | 42,8 | 36–44 (TB 41,5) |
| luồng chính ms/khung hình | 16–23; từ +35 s: 11–12 | 16,0 | 19,2 | 17–25 (TB 19,7) |

Cặp so được với nhau (5 bật, 4 tắt: cùng ~0,8 W, nhân P ≤ 3%): CPU 92,9 / 94,2 ms, lệnh 262 / 267 M, năng lượng
19,4 / 19,1 mJ, GXWorker 29,7 / 30,3 ms mỗi khung hình; lượt 5 chỉ có 15 s sau khi hạ. Trước khi hạ cũng vậy:
49,2–49,9 so với 50,2 ms CPU mỗi khung hình. 0018 để tắt mặc định.

### Sau khi bị hạ: những gì đo được (không giả định cơ chế)

| | trước khi hạ (mọi lượt) | sau khi hạ (lượt 4, nhân P ~0%) |
|---|---|---|
| công suất CPU | 3,2–4,3 W | 0,74–0,92 W |
| xung hiệu dụng (chu kỳ / thời gian CPU) | 3,0–3,2 GHz | 2,1 GHz |
| IPC | 1,6 | 1,35 |
| số nhân bận trung bình | 2,5–2,9 | 3,9 |
| runnable / CPU mỗi khung hình (`ri_runnable_time`) | 71 / 50 ms | 175 / 94 ms |
| lệnh mỗi khung hình | 240–253 M | 255–267 M |

Thermal 0, không bật tiết kiệm pin. Sau khi hạ, việc như cũ nhưng chạy trên nhân E ở ~2,1 GHz, và các luồng sẵn sàng
chạy phải chờ nhân nhiều hơn hẳn: iOS cho app ít CPU hơn. **Cơ chế chưa xác lập** (ngân sách điện năng, điều khiển
nhiệt độ vỏ máy trước khi `thermalState` đổi, hay cách iOS xếp loại luồng), và mức đó đổi giữa các lượt và ngay trong
một lượt (lượt 1 được trả lại một phần nhân P sau 35 s).

(Bản trước của mục này coi "fps ≈ công suất / năng lượng mỗi khung hình" là một phát hiện: đó là định nghĩa, không
chứng minh gì.)

Điều kiện cho 60 fps, **nếu** iOS vẫn cho như lượt 4 (~4 nhân E ở ~2,1 GHz): tổng CPU ≤ ~4 × 16,7 ≈ 66 ms mỗi khung
hình (đang 94) và luồng chính ≤ ~14 ms (đang 18–20), tức bớt ~30% việc. iOS có thể đổi mức cho khi tải đổi; chỉ đo mới
biết. Mọi thay đổi đồng bộ/lập lịch đã thử (0014, 0016, 0018, `RT_NCPU`) chỉ đổi vài %; `SEKIRO_YIELD_NAP` (0016) chưa
được đo sau khi hạ (lượt đó mất log). Còn lại: bớt lệnh của code đã dịch (PGO, generator) và việc của GXWorker/dxvk-cs.

Cách đo từ giờ: so giữa các lần mở bị lẫn với mức CPU iOS cho. Cờ runtime: đổi luân phiên trong cùng một lượt; bản
build khác nhau (PGO): xếp ABBA và chỉ so các cửa sổ cùng mức (công suất, phần nhân P).
