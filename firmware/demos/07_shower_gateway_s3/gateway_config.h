// Bộ trung tâm ESP32-S3 N16R8 của MỘT phòng tắm (demo 07):
//  - nhận dữ liệu các node C3 (ô tắm, trạm xà phòng) qua ESP-NOW, đọc loa trung tâm,
//  - tính chu kỳ nhóm và điều khiển 1 hoặc 2 cửa từ T1 vào khu sạch (khóa, công tắc cửa, nút mở bên
//    trong, cảm biến đếm người ra), không dùng thẻ RFID,
//  - lưu sự kiện vào flash (LittleFS) rồi chuyển lên Hub qua WebSocket, xóa khi Hub xác nhận.
// KHÔNG dùng GPIO35-37 (PSRAM OPI), GPIO19/20 (USB), GPIO0/3/45/46 (strapping), GPIO48/38 (LED RGB).
#pragma once
#include <Arduino.h>

// ---- Loa MAX98357A (I2S): GAIN -> GND, SD -> VIN 5V ----
#define I2S_BCLK_PIN 15
#define I2S_LRC_PIN  16
#define I2S_DIN_PIN  7

// ---- OLED 0.91" SSD1306 128x32 ----
#define OLED_SDA_PIN 41
#define OLED_SCL_PIN 42
#define OLED_ADDR    0x3C

// ---- Cửa từ T1 vào khu sạch (GPIO9-13 còn trống, trước đây dùng cho đầu đọc thẻ) ----
struct DoorPins { uint8_t relay, reed, button, out; };
static const DoorPins DOOR_PINS[2] = {
  {17, 18, 21, 10},   // cửa 1: relay khóa GPIO17, công tắc cửa (reed) GPIO18, nút mở GPIO21, cảm biến đếm người ra GPIO10
  {1, 2, 4, 14},      // cửa 2 (nam/nữ riêng): relay GPIO1, reed GPIO2, nút GPIO4, đếm người ra GPIO14
};
// Cảm biến đếm người ra (tia hồng ngoại NPN / tiếp điểm khô): chạm GND = có người, dùng pull-up nội
#define OUT_DEBOUNCE_MS    40
#define OUT_MIN_GAP_MS    500       // 2 lần cắt tia cách nhau ít hơn chừng này coi là 1 người
#define PIN_BUZZER    47         // còi chip (active buzzer) qua transistor
#define PIN_LED_GREEN 39
#define PIN_LED_RED   40
#define RELAY_ACTIVE_HIGH_DEFAULT true   // relay hút (= mở khóa) khi chân lên mức CAO; đổi bằng lệnh "rele 0"

// ---- Giá trị mặc định, cài lại được trên trang Hub (lưu flash S3, S3 gửi xuống các node) ----
#define DEF_TARGET_L       20.0f
#define DEF_NOPRES_S        5.0f
#define DEF_SESSION_END_S  30.0f
#define DEF_FAIL_REPEAT_S  10.0f
#define DEF_DOOR_OPEN_S     5.0f    // nút mở / lệnh mở tay: mở khóa 5 giây
#define DEF_DOOR_ALARM_S   30.0f    // cửa mở quá 30 giây (ngoài lúc nhóm đang ra) => còi + báo app (0 = tắt)
#define DEF_SPRAY_S        15.0f
#define DEF_SOAP_MIN_S     10.0f
#define DEF_VOLUME         80.0f    // âm lượng loa (%)
// Chu kỳ nhóm (theo "Nguyên lý vận hành nhà tắm thông minh theo thiết kế tập thể")
#define DEF_GRP_COUNTDOWN_S 420.0f  // đếm ngược mở T1 tính từ người cuối qua C1 (7 phút)
#define DEF_GRP_GAP_S       120.0f  // 2 người liên tiếp cách nhau tối đa 2 phút, quá thì báo "vào muộn"
#define DEF_GRP_NEED_PASS     1.0f  // 1: số lượt đạt phải >= số người C1 đếm mới mở cửa
#define DEF_GRP_OUT_COUNT     1.0f  // 1: có cảm biến đếm người ra ở T1 (ra đủ mới báo nhóm sau)
#define DEF_GRP_RELEASE_S   300.0f  // T1 mở tối đa chừng này giây cho nhóm ra rồi khóa lại
#define DEF_C2_ENABLED        1.0f
#define DEF_C2_HOLD_S         5.0f  // C2 thấy người đi ra: C1 không đếm trong 5 giây
#define DEF_C2_OFF1_FROM    630.0f  // khung giờ tắt C2 (giờ phút dạng HHMM): 06:30-07:30
#define DEF_C2_OFF1_TO      730.0f
#define DEF_C2_OFF2_FROM   1330.0f  // 13:30-14:15
#define DEF_C2_OFF2_TO     1415.0f
#define DEF_UTC_OFFSET_H      7.0f  // múi giờ (Việt Nam UTC+7) để so khung giờ

#define NODE_ONLINE_MS     10000    // không nghe node chừng này => coi là mất kết nối
#define NODE_OFFLINE_NOTIFY_MS 60000 // mất kết nối quá 60 s thì báo Hub/app
#define STALE_ANNOUNCE_S   10       // sự kiện đến trễ hơn chừng này (vd vừa có lại liên lạc) thì không đọc loa
#define FSQ_MAX            2000     // số sự kiện tối đa giữ trong flash chờ gửi Hub
#define HUB_RESEND_MS      6000
