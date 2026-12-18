# Loa thông báo văn phòng (demo 08) – đấu nối cho khu văn phòng ~400 m²

## Sơ đồ khối

```
WiFi ── ESP32-S3 N16R8 ──I2S──> DAC PCM5102A ──LINE (jack 3.5 / LOUT-ROUT)──> AUX amply ──> loa ốp trần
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
| GPIO5 | IN của relay 1 kênh (opto) | Relay đóng cắt nguồn 24 V của amply. Không dùng thì cấp nguồn amply thường trực |
| GPIO4 | Nút nhấn, chân kia GND | Bấm: chuông + 5 nốt trầm → cao |
| 5V, GND | VIN, GND của PCM5102 và relay | |

PCM5102A (module tím): **SCK → GND** (dùng PLL nội), **FMT → GND**, **FLT → GND**, **DEMP → GND**. Nhiều module có cầu hàn H1L–H4L ở mặt sau, hàn theo đúng các mức trên.

## Chọn amply và loa cho 400 m²

Văn phòng 400 m² (khoảng 20 × 20 m), trần 3 m: mỗi loa ốp trần phủ tốt khoảng 40–50 m² cho giọng nói, nên dùng **8 loa** đặt lưới cách nhau 6–7 m. Nếu chia nhiều phòng nhỏ có tường ngăn thì mỗi phòng ít nhất 1 loa.

**Phương án A – trở kháng thấp (rẻ, dây ngắn < 30 m mỗi nhánh):**
- Amply class-D **TPA3116D2 2 × 50 W**, nguồn **24 V 5 A**.
- 8 loa ốp trần **8 Ω, 6–10 W**. Mỗi kênh 4 loa đấu **2 nối tiếp × 2 song song = 8 Ω** (không đấu 4 loa song song: còn 2 Ω làm hỏng amply).
- Dây loa 2 × 1,0 mm².

**Phương án B – loa 100 V (khi dây dài > 30–40 m, nhiều phòng, hay sau này thêm loa):**
- Amply truyền thanh 100 V 60–120 W có ngõ **AUX/LINE**, cắm ngõ ra PCM5102 vào AUX.
- Loa ốp trần 100 V 3–6 W (chỉnh nấc công suất từng loa), đấu song song trên một đường dây, dây 2 × 0,75–1,0 mm² đi xa vẫn được.
- Relay GPIO5 có thể bật/tắt amply (đặt `amp_warm_ms` 1500–3000 nếu amply khởi động chậm) hoặc để amply chạy thường trực.

## Nguồn và chống ù

- Dùng **một nguồn 24 V** cho amply, hạ áp **24 → 5 V (2 A)** cho ESP32-S3, PCM5102, relay: chung một điểm GND, tránh ù do vòng đất.
- Nếu vẫn ù khi dùng nguồn riêng cho ESP32: thêm bộ cách ly âm tần (ground loop isolator) ở dây AUX.
- Đặt hộp gần amply, dây LINE từ PCM5102 tới amply càng ngắn càng tốt (< 2 m). Dây dài là dây loa, không phải dây tín hiệu.

## Vật tư một bộ (giá ước tính, cần lấy báo giá)

| Hạng mục | SL | Đơn giá (đ) |
|---|---|---|
| ESP32-S3 N16R8 DevKit | 1 | 250.000 |
| Module DAC PCM5102A | 1 | 120.000 |
| Amply TPA3116D2 2 × 50 W | 1 | 180.000 |
| Nguồn 24 V 5 A | 1 | 250.000 |
| Hạ áp 24 → 5 V 2 A | 1 | 40.000 |
| Relay 1 kênh có opto | 1 | 30.000 |
| Loa ốp trần 8 Ω 6–10 W | 8 | 150.000 |
| Dây loa 2 × 1,0 mm² | 100 m | 5.000/m |
| Hộp, nút, cầu đấu, jack | 1 | 150.000 |
| **Cộng (phương án A)** | | **khoảng 2,7 triệu** |

## Cài đặt

1. Trang **Nạp firmware**: chọn "Loa thông báo văn phòng", board ESP32-S3 N16R8, nhập WiFi + địa chỉ Hub như thiết bị khác.
2. Trang **Thiết bị**: đặt tên loa (vd "Loa văn phòng tầng 1"). Muốn loa chỉ đọc sự kiện của một trại thì gán loa vào một phòng của site đó.
3. Trang **Loa văn phòng**: bấm **Thử loa**, chỉnh núm volume trên amply ở mức vừa đủ khi âm lượng Hub 100 %, rồi hạ âm lượng trên Hub xuống mức dùng hằng ngày (mặc định 70 %).
4. Thêm câu vào thư viện, đặt lịch (đầu ca, nghỉ trưa, hết giờ) và bật các sự kiện khu tắm cần đọc. Đặt giờ im lặng ban đêm.

Đèn RGB trên board: xanh lá = sẵn sàng, xanh dương nháy = đang tải câu, xanh ngọc = đang phát, đỏ nháy = mất Hub.
