# Loa thông báo văn phòng (demo 08) – đấu nối cho khu văn phòng ~400 m², một loa nén 20 W

## Sơ đồ khối

```
WiFi ── ESP32-S3 N16R8 ──I2S──> DAC PCM5102A ──LOUT (mono)──> amply mono ──> 1 loa nén 20 W 8 Ω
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

## Chọn loa và amply: một loa nén 20 W, amply mono

Văn phòng 400 m² để trống dùng **một loa nén (loa phóng thanh) 20 W** là đủ nghe thông báo: loa nén hiệu suất cao, tiếng đi xa, rất hợp với giọng nói. Treo cao 2,5–3 m ở một đầu phòng, chúc nhẹ xuống và quay dọc theo chiều dài phòng. Phòng có vách kín sẽ nghe nhỏ, khi đó mới cần thêm loa.

- Loa nén **20 W, trở kháng thấp 8 Ω** (loại thường bán cho phát thanh, có giá bắt và chụp loa). Không mua loại chỉ có đầu 100 V.
- Amply **mono** class-D, ví dụ bo **TPA3116D2 mono (1 kênh, PBTL)** hoặc TPA3118 mono, nối thẳng loa 8 Ω. Ngõ vào lấy **LOUT** của PCM5102 (firmware phát cùng tiếng ra L = R; không chập LOUT với ROUT).
- Nguồn amply **19 V 3 A** (loại adapter laptop): ở 19 V amply ra tối đa khoảng 20 W vào 8 Ω, vừa công suất loa. **Không dùng nguồn 24 V**.
- Firmware có **lọc cắt tần số thấp dưới 250 Hz** (`HPF_HZ` trong `speaker_config.h`), vì loa nén chỉ phát từ khoảng 250 Hz trở lên; tiếng trầm hơn làm loa rè và dễ hỏng màng. Nốt thử loa cũng nằm trong dải 400–3500 Hz.
- Muốn dùng hàng TOA: TOA không có loa nén 20 W, gần nhất là **TOA SC-630 30 W 8 Ω** (dải 250 Hz–10 kHz). Dùng y hệt sơ đồ trên; với nguồn 19 V amply chỉ đẩy khoảng 20 W nên loa 30 W chạy rất an toàn. TOA SC-615 chỉ 15 W, không nên dùng với amply này.
- Dây loa 2 × 1,0 mm² (dưới 30 m). Loa nén để ngoài trời hoặc nơi ẩm vẫn được, nhưng hộp mạch ESP32 và amply phải đặt trong nhà.

## Nguồn và chống ù

- **Một nguồn 19 V** cho amply, hạ áp xuống 5 V cho mạch điều khiển, chung một điểm GND, tránh ù do vòng đất.
- Nếu vẫn ù khi dùng nguồn riêng cho ESP32: thêm bộ cách ly âm tần (ground loop isolator) ở dây AUX.
- Đặt hộp gần amply, dây LINE từ PCM5102 tới amply ngắn (< 2 m). Dây dài là dây loa, không phải dây tín hiệu.

## Vật tư (giá tham khảo 12/2026, cần lấy báo giá khi mua)

| Hạng mục | SL | Đơn giá (đ) | Ghi chú |
|---|---|---|---|
| Loa nén 20 W 8 Ω | 1 | 350.000 | ước tính; hoặc TOA SC-630 30 W 8 Ω 1.150.000 (giá meta.vn) |
| ESP32-S3 N16R8 DevKit | 1 | 250.000 | ước tính |
| Module DAC PCM5102A | 1 | 120.000 | ước tính |
| Amply mono TPA3116D2 (1 kênh) | 1 | 180.000 | ước tính |
| Nguồn 19 V 3 A | 1 | 200.000 | ước tính |
| Hạ áp 19 → 5 V 2 A | 1 | 40.000 | ước tính |
| Relay 1 kênh có opto | 1 | 30.000 | ước tính |
| Dây loa 2 × 1,0 mm² | 30 m | 5.000/m | ước tính |
| Hộp, nút, cầu đấu, jack | 1 | 150.000 | ước tính |
| **Cộng** | | **khoảng 1,5 triệu** (dùng TOA SC-630: khoảng 2,3 triệu) | |

Nguồn giá: [TOA SC-630](https://meta.vn/loa-nen-tro-khang-thap-30w-toa-sc-630-p117210).

## Cài đặt

1. Trang **Nạp firmware**: chọn "Loa thông báo văn phòng", board ESP32-S3 N16R8, nhập WiFi + địa chỉ Hub như thiết bị khác.
2. Trang **Thiết bị**: đặt tên loa (vd "Loa văn phòng tầng 1"). Muốn loa chỉ đọc sự kiện của một trại thì gán loa vào một phòng của site đó.
3. Trang **Loa văn phòng**: bấm **Thử loa**, chỉnh núm volume trên amply ở mức vừa đủ khi âm lượng Hub 100 %, rồi hạ âm lượng trên Hub xuống mức dùng hằng ngày (mặc định 70 %).
4. Thêm câu vào thư viện, đặt lịch (đầu ca, nghỉ trưa, hết giờ) và bật các sự kiện khu tắm cần đọc. Đặt giờ im lặng ban đêm.

Đèn RGB trên board: xanh lá = sẵn sàng, xanh dương nháy = đang tải câu, xanh ngọc = đang phát, đỏ nháy = mất Hub.
