# Loa thông báo văn phòng (demo 08) – đấu nối cho khu văn phòng ~400 m², một loa TOA 20 W

## Sơ đồ khối

```
WiFi ── ESP32-S3 N16R8 ──I2S──> DAC PCM5102A ──LOUT (mono)──> amply mono ──> 1 loa TOA 20 W
            │ GPIO5 ──> relay bật nguồn amply (tùy chọn)
            │ GPIO6 ──> XSMT của PCM5102 (tắt tiếng khi im)
            │ GPIO4 <── nút thử loa (xuống GND)
```

## Đấu chân

| ESP32-S3 | Nối tới | Ghi chú |
|---|---|---|
| GPIO15 | PCM5102 BCK | |
| GPIO16 | PCM5102 LCK (LRCK) | |
| GPIO7 | PCM5102 DIN | |
| GPIO6 | PCM5102 XSMT | Mức cao = phát. Không dùng thì nối XSMT lên 3V3 |
| GPIO5 | IN của relay 1 kênh (opto) | Relay đóng cắt nguồn của amply. Không dùng thì cấp nguồn amply thường trực |
| GPIO4 | Nút nhấn, chân kia GND | Bấm: chuông + 5 nốt trầm → cao |
| 5V, GND | VIN, GND của PCM5102 và relay | |

PCM5102A (module tím): **SCK → GND** (dùng PLL nội), **FMT → GND**, **FLT → GND**, **DEMP → GND**. Nhiều module có cầu hàn H1L–H4L ở mặt sau, hàn theo đúng các mức trên.

## Chọn loa và amply: một loa TOA 20 W

Văn phòng 400 m² để trống (không vách ngăn kín) dùng **một loa TOA 20 W** là đủ nghe thông báo, với điều kiện treo cao 2,5–3 m ở một đầu phòng và quay dọc theo chiều dài phòng. Nếu chia nhiều phòng có tường hay kính ngăn thì phòng kín cần thêm loa riêng (xem phương án B).

**Phương án A (khuyên dùng) – loa TOA BS-1120W ở chế độ 8 Ω, amply class-D nhỏ:**
- Loa hộp treo tường **TOA BS-1120W 20 W**: chuyển được giữa đường 100 V / 70 V và **8 Ω 20 W**. Đặt ở **8 Ω**.
- Amply **mono** class-D, ví dụ bo **TPA3116D2 mono (1 kênh, PBTL)** hoặc TPA3118 mono, nối thẳng loa 8 Ω. Ngõ vào mono lấy **LOUT** của PCM5102 (firmware phát cùng tiếng ra 2 kênh L = R, nên lấy kênh nào cũng được; không chập LOUT với ROUT).
- Nguồn amply **19 V 3 A** (loại adapter laptop): ở 19 V, TPA3116 ra tối đa khoảng 20 W vào 8 Ω, vừa công suất loa, không lo cháy loa khi vặn hết cỡ. **Không dùng nguồn 24 V** cho phương án này.
- Hạ áp 19 → 5 V 2 A cho ESP32-S3, PCM5102, relay (chung GND với amply).
- Dây loa 2 × 1,0 mm² (dưới 30 m).

**Phương án B – loa TOA 100 V, amply truyền thanh TOA (khi muốn mở rộng thêm loa sau này):**
- Loa TOA 20 W chỉ chạy đường 100 V, ví dụ loa cột **TOA TZ-206** (nấc 20 / 10 / 5 / 2,5 W).
- Amply **TOA A-2030H 30 W** (ngõ ra 100 V, 2 ngõ **AUX** RCA): cắm ngõ ra PCM5102 vào AUX. Sau này thêm loa 100 V chỉ việc đấu song song, tổng công suất các loa ≤ 30 W.
- Relay GPIO5 có thể bật/tắt amply (đặt `amp_warm_ms` 1500–3000 trên Hub) hoặc để amply chạy thường trực.
- Dây 2 × 0,75–1,0 mm², đi xa vẫn được.

## Nguồn và chống ù

- Phương án A: **một nguồn 19 V** cho amply, hạ áp xuống 5 V cho mạch điều khiển, chung một điểm GND, tránh ù do vòng đất.
- Nếu vẫn ù khi dùng nguồn riêng cho ESP32: thêm bộ cách ly âm tần (ground loop isolator) ở dây AUX.
- Đặt hộp gần amply, dây LINE từ PCM5102 tới amply ngắn (< 2 m). Dây dài là dây loa, không phải dây tín hiệu.

## Vật tư (giá tham khảo 12/2026, cần lấy báo giá khi mua)

**Phương án A – BS-1120W + TPA3116:**

| Hạng mục | SL | Đơn giá (đ) | Ghi chú |
|---|---|---|---|
| Loa TOA BS-1120W 20 W (đặt 8 Ω) | 1 | 2.890.000 | giá meta.vn |
| ESP32-S3 N16R8 DevKit | 1 | 250.000 | ước tính |
| Module DAC PCM5102A | 1 | 120.000 | ước tính |
| Amply mono TPA3116D2 (1 kênh) | 1 | 180.000 | ước tính |
| Nguồn 19 V 3 A | 1 | 200.000 | ước tính |
| Hạ áp 19 → 5 V 2 A | 1 | 40.000 | ước tính |
| Relay 1 kênh có opto | 1 | 30.000 | ước tính |
| Dây loa 2 × 1,0 mm² | 30 m | 5.000/m | ước tính |
| Hộp, nút, cầu đấu, jack | 1 | 150.000 | ước tính |
| **Cộng** | | **khoảng 4,0 triệu** | |

**Phương án B – TZ-206 + A-2030H:** loa TZ-206 1.450.000 đ, amply A-2030H 3.990.000 đ (giá meta.vn), cộng phần điều khiển (S3, PCM5102, hạ áp 5 V, relay, hộp, dây) khoảng 0,8 triệu: **khoảng 6,2 triệu**.

Nguồn giá: [TOA BS-1120W](https://meta.vn/loa-hop-toa-bs-1120w-p52736), [TOA TZ-206](https://meta.vn/loa-toa-tz-206b-w-as-p52185), [TOA A-2030H](https://meta.vn/amply-toa-a-2030h-p52139).

## Cài đặt

1. Trang **Nạp firmware**: chọn "Loa thông báo văn phòng", board ESP32-S3 N16R8, nhập WiFi + địa chỉ Hub như thiết bị khác.
2. Trang **Thiết bị**: đặt tên loa (vd "Loa văn phòng tầng 1"). Muốn loa chỉ đọc sự kiện của một trại thì gán loa vào một phòng của site đó.
3. Trang **Loa văn phòng**: bấm **Thử loa**, chỉnh núm volume trên amply ở mức vừa đủ khi âm lượng Hub 100 %, rồi hạ âm lượng trên Hub xuống mức dùng hằng ngày (mặc định 70 %).
4. Thêm câu vào thư viện, đặt lịch (đầu ca, nghỉ trưa, hết giờ) và bật các sự kiện khu tắm cần đọc. Đặt giờ im lặng ban đêm.

Đèn RGB trên board: xanh lá = sẵn sàng, xanh dương nháy = đang tải câu, xanh ngọc = đang phát, đỏ nháy = mất Hub.
