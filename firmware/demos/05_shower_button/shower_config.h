// Bản demo NÚT ẤN của hệ thống tắm có kiểm soát (ESP32-S3), 6 ô tắm.
// Công tắc nối giữa chân GPIO và GND (dùng pull-up nội), không cần điện trở.
// Sơ đồ chân theo bản lắp thực tế của bạn (12/2026).
// KHÔNG dùng GPIO35-37 (PSRAM OPI trên N16R8), GPIO19/20 (USB nạp code / Serial).
#pragma once
#include <Arduino.h>

#define STALL_COUNT 6   // số ô tắm (1..6)

struct StallPins { uint8_t radarBtn, flowBtn; };
static const StallPins STALL_PINS[6] = {
  {39, 40},   // Ô 1
  {9, 10},    // Ô 2
  {11, 12},   // Ô 3
  {13, 8},    // Ô 4
  {17, 18},   // Ô 5
  {21, 47},   // Ô 6
};
#define BTN_DEBOUNCE_MS 30

// ---- Đầu đọc thẻ RFID RC522 (13.56 MHz), mỗi ô 1 đầu đọc, chung bus SPI ----
// RST của mọi RC522 nối 3V3. Ô nào không gắn đầu đọc thì ô đó chạy như cũ (không cần thẻ).
#define RFID_ENABLED  true
#define RFID_SCK_PIN  4
#define RFID_MOSI_PIN 5
#define RFID_MISO_PIN 6
static const uint8_t RFID_CS_PINS[6] = {1, 2, 14, 3, 43, 0};   // chân SDA(SS) của RC522 ô 1..6
#define RFID_POLL_MS      50     // mỗi lần quét 1 đầu đọc => mỗi ô được quét ~0,3 s/lần
#define CARD_NEED_REPEAT_MS 8000 // có người + nước chảy mà chưa quẹt thẻ => nhắc lại mỗi 8 s

// false: công tắc radar dạng nhấn nhả, KHÔNG giữ trạng thái (đang nhấn = có người)
// true : mỗi lần nhấn đổi Có người <-> Không có người
#define RADAR_BTN_TOGGLE false

// Loa: MAX98357A (I2S). GAIN nối GND (12 dB), SD nối VIN 5V (luôn bật, phát (L+R)/2).
#define I2S_BCLK_PIN 15
#define I2S_LRC_PIN  16
#define I2S_DIN_PIN  7
#define AUDIO_VOLUME_PERCENT 80
#define ANNOUNCE_START false   // true: đọc "Ô tắm số N, bắt đầu tính..." khi bắt đầu lượt

// Màn hình OLED 0.91" SSD1306 128x32 (I2C, địa chỉ 0x3C)
#define OLED_SDA_PIN 41
#define OLED_SCL_PIN 42
#define OLED_ADDR    0x3C

// Đơn vị nước = GIÂY giữ công tắc lưu lượng
// Các mốc dưới đây chỉ là GIÁ TRỊ MẶC ĐỊNH: chỉnh được trên trang Hub (Thiết bị → Cài đặt mốc ô tắm),
// giá trị mới lưu vào flash của board và giữ sau khi khởi động lại.
#define DEFAULT_TARGET_S  10.0f   // cần giữ công tắc nước (khi có người) tổng 10 giây là đạt
#define DEFAULT_NOPRES_S   2.0f   // giữ công tắc nước khi không có người quá 2 giây => không đạt
#define PRESENCE_HOLD_MS      0   // >0: nhả công tắc radar vẫn tính "có người" thêm chừng ấy ms (chống chập chờn)
#define SESSION_END_MS    30000   // không nước + không người 30s => kết thúc lượt
#define FAIL_REPEAT_MS    10000   // vẫn giữ công tắc nước khi không người => nhắc lại sau 10s
#define DEFAULT_DOOR_VALID_S 900.0f // lượt ĐẠT dùng để qua cửa khu sạch trong 15 phút
#define RESET_ON_FAIL      true   // không đạt => xóa số giây đã tính, tắm lại từ đầu
#define TICK_MS             100
