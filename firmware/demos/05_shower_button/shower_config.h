// Bản demo NÚT ẤN của hệ thống tắm có kiểm soát (ESP32-S3).
// Nút nối giữa chân GPIO và GND (dùng pull-up nội), không cần điện trở.
// Sơ đồ chân theo bản lắp thực tế của bạn (12/2026).
// KHÔNG dùng GPIO35-37 (PSRAM OPI trên N16R8).
#pragma once
#include <Arduino.h>

#define BTN_RADAR_PIN 39  // nút mô phỏng radar: mỗi lần nhấn đổi Có người <-> Không có người
#define BTN_FLOW_PIN  40  // nút mô phỏng lưu lượng: giữ nút = nước đang chảy
#define BTN_DEBOUNCE_MS 30

// true: nút radar dạng bật/tắt (nhấn 1 lần = có người, nhấn lần nữa = không có người)
// false: có người chỉ khi đang giữ nút
#define RADAR_BTN_TOGGLE true

// Loa: MAX98357A (I2S). GAIN nối GND (12 dB), SD nối VIN 5V (luôn bật, phát (L+R)/2).
// Không nối loa vẫn chạy, xem trạng thái qua OLED / LED RGB / Serial / web.
#define I2S_BCLK_PIN 15
#define I2S_LRC_PIN  16
#define I2S_DIN_PIN  7

// Màn hình OLED 0.91" SSD1306 128x32 (I2C, địa chỉ 0x3C)
#define OLED_SDA_PIN 41
#define OLED_SCL_PIN 42
#define OLED_ADDR    0x3C
#define AUDIO_VOLUME_PERCENT 80

// Đơn vị nước = GIÂY giữ nút lưu lượng
#define DEFAULT_TARGET_S  10.0f   // cần giữ nút (khi có người) tổng 10 giây là đạt
#define DEFAULT_NOPRES_S   2.0f   // giữ nút lưu lượng khi không có người quá 2 giây => không đạt
#define SESSION_END_MS   30000    // không giữ nút + không người 30s => kết thúc lượt
#define FAIL_REPEAT_MS   10000    // vẫn giữ nút khi không người => nhắc lại sau 10s
#define RESET_ON_FAIL     true    // không đạt => xóa số giây đã tính, tắm lại từ đầu
#define TICK_MS            100
