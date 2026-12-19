// Bộ trung tâm ESP32-S3 N16R8 của MỘT phòng tắm (demo 07):
//  - nhận dữ liệu các node C3 (ô tắm, lối vào zíc zắc) qua ESP-NOW, đọc loa trung tâm,
//  - tính chu kỳ nhóm cho 1 hoặc 2 cửa qua khu sạch: KHÔNG khóa, chỉ thông báo bằng loa (+ đèn, cảm biến
//    đếm người qua là tùy chọn), không dùng thẻ RFID,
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

// ---- Cửa qua khu sạch: không khóa, chỉ thông báo bằng loa ----
// Cảm biến đếm người qua cửa (tùy chọn, vd Omron E3JK-DR11 qua opto PC817 như node lối vào, hoặc tia
// hồng ngoại NPN): mức THẤP = có người, dùng pull-up nội. Không lắp thì đặt grp_out_count = 0 trên Hub.
static const uint8_t OUT_PINS[2] = {10, 14};   // cửa 1 GPIO10, cửa 2 (nam/nữ riêng) GPIO14
#define OUT_DEBOUNCE_MS    40
#define OUT_MIN_GAP_MS    500       // 2 lần cắt tia cách nhau ít hơn chừng này coi là 1 người
#define PIN_LED_GREEN 39         // đèn xanh (tùy chọn): đang mời nhóm qua khu sạch
#define PIN_LED_RED   40         // đèn đỏ (tùy chọn): chưa được qua (ô lỗi / thiếu lượt đạt / có người qua sớm)

// ---- Giá trị mặc định, cài lại được trên trang Hub (lưu flash S3, S3 gửi xuống các node) ----
#define DEF_TARGET_L       20.0f
#define DEF_NOPRES_S        5.0f
#define DEF_SESSION_END_S  30.0f
#define DEF_FAIL_REPEAT_S  10.0f
#define DEF_SPRAY_S         5.0f    // lối vào: bơm chạy thêm chừng này giây sau khi người cuối ra khỏi zíc zắc (C2)
#define DEF_FLOW_ERR_S    120.0f    // ô tắm: có người liên tục mà không có xung lưu lượng quá chừng này giây => lỗi cảm biến (0 = tắt)
#define DEF_WALK_S         20.0f    // lối vào: đi hết đường zíc zắc (C1 -> C2) tối đa chừng này giây
#define DEF_VOLUME         80.0f    // âm lượng loa (%)
// Chu kỳ nhóm (theo "Nguyên lý vận hành nhà tắm thông minh theo thiết kế tập thể")
#define DEF_GRP_COUNTDOWN_S 420.0f  // đếm ngược tới lúc mời qua khu sạch, tính từ người cuối qua C1 (7 phút)
#define DEF_GRP_GAP_S       120.0f  // 2 người liên tiếp cách nhau tối đa 2 phút, quá thì báo "vào muộn"
#define DEF_GRP_NEED_PASS     1.0f  // 1: số lượt đạt phải >= số người C1 đếm mới mời qua khu sạch
#define DEF_GRP_OUT_COUNT     1.0f  // 1: có cảm biến đếm người qua cửa khu sạch (qua đủ mới báo nhóm sau)
#define DEF_GRP_RELEASE_S   300.0f  // sau khi mời qua, tối đa chừng này giây thì báo nhóm sau
#define DEF_C2_ENABLED        1.0f
#define DEF_C2_HOLD_S         5.0f  // C2 thấy người đi ngược ra: ngắt bơm, C1 không đếm trong 5 giây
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
