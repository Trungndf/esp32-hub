// Loa thông báo văn phòng (demo 08) — ESP32-S3 N16R8 + DAC I2S PCM5102A + amply class-D (vd TPA3116 2x50 W).
// KHÔNG dùng GPIO35-37 (PSRAM OPI), GPIO19/20 (USB), GPIO0/3/45/46 (strapping).
#pragma once
#include <Arduino.h>

// ---- DAC PCM5102A (module tím GY-PCM5102): SCK -> GND (dùng PLL nội), FMT -> GND (I2S chuẩn),
//      FLT -> GND, DEMP -> GND, VIN 5 V (hoặc 3V3), ngõ ra LOUT/ROUT -> ngõ vào AUX của amply ----
#define I2S_BCLK_PIN 15     // PCM5102 BCK
#define I2S_LRC_PIN  16     // PCM5102 LCK (LRCK)
#define I2S_DIN_PIN  7      // PCM5102 DIN
#define PIN_MUTE     6      // PCM5102 XSMT: mức CAO = phát, THẤP = tắt tiếng (chống tiếng "bụp" khi im)

// ---- Amply: chân bật nguồn amply qua relay / MOSFET (amply chỉ chạy khi có thông báo, đỡ rè, đỡ tốn điện).
//      Không dùng thì để trống chân này, cấp nguồn amply thường trực. ----
#define PIN_AMP      5
#define AMP_ACTIVE_HIGH true

// ---- Nút thử loa (nối xuống GND) ----
#define PIN_BUTTON   4

// ---- Mặc định (đổi được trên trang Hub, lưu flash) ----
#define DEF_VOLUME       70     // %
#define DEF_CHIME        true   // "tinh tong" trước mỗi thông báo
#define DEF_AMP_WARM_MS  600    // chờ amply ổn định sau khi bật nguồn
#define DEF_AMP_HOLD_S   20     // giữ amply thêm sau thông báo cuối (đọc liên tiếp không bật/tắt liên tục)

#define MAX_CLIP_BYTES   (1536 * 1024)   // ~2 phút ADPCM 24 kHz
#define CACHE_MAX_FILES  400
