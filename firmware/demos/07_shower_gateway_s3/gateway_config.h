// Bộ trung tâm ESP32-S3 N16R8 của MỘT phòng tắm (demo 07):
//  - nhận dữ liệu các node C3 (ô tắm, trạm xà phòng) qua ESP-NOW, đọc loa trung tâm,
//  - điều khiển 1 hoặc 2 cửa vào khu sạch (đầu đọc thẻ, khóa, công tắc cửa, nút mở bên trong),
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

// ---- Cửa khu sạch: RC522 chung bus SPI ----
#define DOOR_SPI_SCK  12
#define DOOR_SPI_MOSI 11
#define DOOR_SPI_MISO 13
#define DOOR_RC_RST   9          // RST của cả 2 đầu đọc
struct DoorPins { uint8_t ss, relay, reed, button; };
static const DoorPins DOOR_PINS[2] = {
  {10, 17, 18, 21},   // cửa 1: SS10, relay khóa GPIO17, công tắc cửa (reed) GPIO18, nút mở bên trong GPIO21
  {14, 1, 2, 4},      // cửa 2 (nam/nữ riêng): SS14, relay GPIO1, reed GPIO2, nút GPIO4
};
#define PIN_BUZZER    47         // còi chip (active buzzer) qua transistor
#define PIN_LED_GREEN 39
#define PIN_LED_RED   40
#define RELAY_ACTIVE_HIGH_DEFAULT true   // relay hút (= mở khóa) khi chân lên mức CAO; đổi bằng lệnh "rele 0"

// ---- Giá trị mặc định, cài lại được trên trang Hub (lưu flash S3, S3 gửi xuống các node) ----
#define DEF_TARGET_L       20.0f
#define DEF_NOPRES_S        5.0f
#define DEF_SESSION_END_S  30.0f
#define DEF_FAIL_REPEAT_S  10.0f
#define DEF_CARD_REPEAT_S   8.0f
#define DEF_VALVE_MODE      1.0f
#define DEF_OFFLINE_ACCEPT  1.0f
#define DEF_DOOR_VALID_S  900.0f    // lượt ĐẠT dùng qua cửa khu sạch trong 15 phút
#define DEF_DOOR_OPEN_S     5.0f    // mở khóa 5 giây
#define DEF_DOOR_ALARM_S   30.0f    // cửa mở quá 30 giây => còi + báo app (0 = tắt)
#define DEF_SOAP_REQUIRED   1.0f    // 1: phải phun xà phòng trước khi tắm
#define DEF_SOAP_VALID_S  900.0f    // phun xà phòng có giá trị trong 15 phút
#define DEF_SPRAY_S        15.0f
#define DEF_SOAP_MIN_S     10.0f
#define DEF_SOAP_ARM_S     20.0f
#define DEF_VOLUME         80.0f    // âm lượng loa (%)

#define NODE_ONLINE_MS     10000    // không nghe node chừng này => coi là mất kết nối
#define NODE_OFFLINE_NOTIFY_MS 60000 // mất kết nối quá 60 s thì báo Hub/app
#define STALE_ANNOUNCE_S   10       // sự kiện đến trễ hơn chừng này (vd vừa có lại liên lạc) thì không đọc loa
#define FSQ_MAX            2000     // số sự kiện tối đa giữ trong flash chờ gửi Hub
#define HUB_RESEND_MS      6000
