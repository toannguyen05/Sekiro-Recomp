# Tối ưu ARM64 của code đã dịch

Code đã dịch được sinh ra thế nào, cái gì đắt, và hướng nào đáng làm. Phần đo ở đây chạy trên **M1 Pro của
máy Mac** (cùng dòng nhân Apple, không phải M4); dòng `[tso]` của bản build B0 sẽ đo cùng phép đo trên iPad.

## 1. Cách code được sinh (đã có, không làm lại)

- `framework/tools/recomp64.py` dịch mỗi hàm x86-64 thành một hàm C (`gen/`, ~1 GB C, 237.269 hàm), clang `-O2`
  biên dịch cho `-mcpu=apple-m3` (LDAPR, LSE). Một lần biên dịch lại toàn bộ trên M1 Pro mất ~5 phút.
- Truy cập bộ nhớ (`framework/runtime/cpu.h`): load số nguyên không thuộc stack là **acquire (LDAPR)**, store là
  **release (STLR)**, kèm một nhánh kiểm tra căn lề (đường lệch căn lề có `dmb` nằm ngoài đường nóng). Truy cập
  stack qua `rsp` và qua `rbp` khi `rbp` là frame pointer (tối ưu 8 trong `recomp_win.py`) và load từ vùng chỉ đọc
  của image dùng load/store thường. Float/vector relaxed (`RT_RELAX_FP`).
- Tối ưu 9: trước mỗi lời gọi chỉ ghi các thanh ghi đã đổi. Gọi gián tiếp qua bảng tra trực tiếp (`call_ind`).
  ABI trim (trừ OpenSSL). Native CRT (HOT_FUNCTIONS.md).

## 2. Đo trên M1 Pro (micro-benchmark, mã trong commit `db6866b`, `perf_ios.c` `tso_probe`)

Vòng cập nhật struct (4 load + 2 store mỗi phần tử 32 byte, kiểu cập nhật đối tượng game), ns mỗi phần tử:

| Cách truy cập | 64 KB (L1/L2) | 8 MB | Nhân E (64 KB) |
|---|---|---|---|
| Như `cpu.h` (acquire + release + kiểm tra căn lề) | 2,90 | 3,24 | 6,35 |
| Bỏ kiểm tra căn lề | 2,91 | 3,10 | |
| Load acquire, store thường | 2,84 | | 5,02 |
| Load thường, store release | 0,87 | | |
| Relaxed (load/store thường) | 0,82 | 0,99 | 2,29 |

- **Chi phí là load acquire (LDAPR)**: ~1,4 chu kỳ thông lượng mỗi load trong code dày đặc load trúng cache.
  Store release (STLR) chỉ +0,07 ns mỗi store. Kiểm tra căn lề ≈ 0 (≤ 5% khi vượt L2).
- **LDAPR không làm mất chồng cache miss**: 4 miss độc lập mỗi bước mất 151 ns với LDAPR, 150 ns với LDR.
- Độ trễ một load (pointer chase trong L1): 1,61 ns cho cả LDAPR và LDR.

**Trên iPad Pro M4** (dòng `[tso]` của B0, một lần lúc khởi động, cùng vòng lặp, ns mỗi phần tử):

| | Như `cpu.h` | Chỉ load acquire | Relaxed |
|---|---|---|---|
| Nhân P (cpu 7) | 1,24 | 0,97 | 0,39 |
| Nhân E (cpu 2) | 1,28 | 1,32 | 1,28 |

Trên nhân P, thứ tự x86 làm vòng lặp này chậm 3,2×; trên nhân E không tốn thêm. Đây là giới hạn trên của một phép
thử tổng hợp, không phải tốc độ của game: nó chỉ áp cho code đã dịch chạy trên nhân P (chủ yếu luồng chính;
dxvk-cs là code native, các worker ở nhân E). Không suy ra mức tăng fps nào từ đây.

## 3. Đếm tĩnh trong `gen/` (số điểm truy cập, không phải tần suất lúc chạy)

| | Load | Store |
|---|---|---|
| Có thứ tự (`rd8..64` / `wr8..64`) | 1.344.973 (66%) | 612.721 (43%) |
| Stack (`rds*` / `wrs*`) | 485.873 (24%) | 694.650 (49%) |
| Hằng, vùng chỉ đọc (`rdc*`) | 43.396 (2%) | |
| Float/vector relaxed (`rdf/rdd/rdx` / `wrf/wrd/wrx`) | 167.717 (8%) | 109.384 (8%) |

`rd64` (con trỏ: trường đối tượng, vtable) chiếm 946.825 điểm. Ví dụ hàm `F_140f3ac20`: 1.207 lệnh ARM64,
51 LDAPR, 26 STLR, 38 `dmb` (đều ở đường lệch căn lề), 24 kiểm tra căn lề, 54 `movk` (dựng địa chỉ tuyệt đối 64-bit
của biến toàn cục: 3 lệnh mỗi địa chỉ).

## 4. Đã thử và thất bại

`GAME_CFLAGS=-DRT_ORDER_RELAXED` (mọi truy cập relaxed, chỉ để đo): **treo lúc khởi động** (log-relaxed-1229:
luồng chính 100%, 10 khung hình). Code không khóa của game cần thứ tự x86. Không bỏ thứ tự đại trà; chỉ nới ở
những truy cập chứng minh được.

## 5. Các hướng, đánh giá

| Hướng | An toàn | Lợi ích | Trạng thái |
|---|---|---|---|
| Load từ vùng chỉ đọc với địa chỉ tính lúc chạy (slot vtable, bảng tra) bằng kiểm tra dải địa chỉ → load thường | Đúng: bộ nhớ không bao giờ đổi nên không thể quan sát thứ tự | chưa biết: cần đếm tần suất | chưa làm |
| Load vào stack của chính luồng qua thanh ghi khác `rsp`/`rbp` (kiểm tra `c->stack_lo/hi` lúc chạy) | Cùng giả định với tối ưu 8 đang dùng | chưa biết; thêm 2–3 lệnh cho mọi truy cập heap | chưa làm |
| Gộp load lặp cùng địa chỉ không có store/fence xen giữa | Hợp lệ theo TSO; phức tạp trong generator | chưa biết | chưa làm |
| Bỏ kiểm tra căn lề (dựa vào LSE2) | Không rõ cài đặt `nAA` của iOS: có thể lỗi alignment | ≤ 5% | **không làm** |
| PGO (`-fprofile-instr-generate/use`) | Không đổi ngữ nghĩa | bố cục code 145 MB, trọng số nhánh | cần một phiên huấn luyện trên iPad |
| Order file (hàm nóng liền nhau, Apple ld `-order_file`) | Không đổi ngữ nghĩa | iTLB/I-cache | cần `Sekiro-profile.txt` |
| ThinLTO | Không đổi ngữ nghĩa | inline xuyên file | build rất nặng với 1 GB C; chưa đo |
| LTO đầy đủ | | | không khả thi (bộ nhớ, thời gian) |
| `-O3`, `-mcpu=apple-m4` | Không đổi ngữ nghĩa | chưa biết | chưa đo |

## 6. Điều kiện trước khi đổi generator

Mọi thay đổi generator áp lên 237k hàm. Trước khi chạy trên iPad: `framework/tests/insn_fuzz.py` (kiểm thử vi sai
từng lệnh: x86 thật qua Rosetta so với bản dịch) phải qua; bật/tắt được bằng biến môi trường của translator như
tối ưu 8/9 (`RT_FRAME_ORDERED`, `RT_FLOW_FLUSH`) để rollback.
