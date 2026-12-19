// Cấu hình phần cứng & thông số cho hệ thống tắm có kiểm soát (ESP32-S3)
// KHÔNG dùng GPIO35-37 (PSRAM OPI trên N16R8). Tránh GPIO0/3/45/46 (strapping), 19/20 (USB).
#pragma once
#include <Arduino.h>

// Số ô tắm (1..7). Mỗi ô = 1 radar RD-03 (chân OT1) + 1 cảm biến YF-S201.
#define STALL_COUNT 1

struct StallPins { uint8_t radarOut, flowPulse; };
static const StallPins STALL_PINS[7] = {
  {4, 5}, {6, 7}, {15, 16}, {17, 18}, {8, 9}, {10, 11}, {12, 13},
};
#define RADAR_ACTIVE_HIGH true   // RD-03 OT1 lên mức cao khi có người [GIẢ ĐỊNH]

// Loa: MAX98357A (I2S)
#define I2S_BCLK_PIN 40
#define I2S_LRC_PIN  41
#define I2S_DIN_PIN  42
#define AUDIO_VOLUME_PERCENT 80

// YF-S201: Q (L/phút) = F (Hz) / 7.5  =>  1 lít = 450 xung
#define DEFAULT_FLOW_K          7.5f
#define DEFAULT_TARGET_LITERS  20.0f   // lượng nước cần đạt (đổi được từ web / Serial)
#define DEFAULT_NOPRES_LITERS   0.5f   // nước chảy khi không có người vượt mức này => không đạt
#define PRESENCE_HOLD_MS        3000   // giữ "có người" thêm 3s khi radar chập chờn
#define SESSION_END_MS         60000   // không nước + không người 60s => kết thúc lượt
#define FAIL_REPEAT_MS         15000   // vẫn xả nước không người => nhắc lại sau 15s
#define MIN_FLOW_HZ             2.0f   // dưới 2 Hz coi như không chảy
#define RESET_ON_FAIL           true   // không đạt => xóa lượng nước đã tính, tắm lại từ đầu
#define TICK_MS                  250
