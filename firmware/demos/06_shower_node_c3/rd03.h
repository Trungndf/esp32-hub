// Cấu hình radar Ai-Thinker RD-03 (24 GHz) qua UART, theo "Rd-03 Serial communication protocol V1.0.1":
//   115200 8N1, khung lệnh FD FC FB FA | độ dài (2 byte LE) | mã lệnh (2) | giá trị | 04 03 02 01,
//   ACK = mã lệnh | 0x0100, 2 byte trạng thái (0 = thành công).
//   Tham số (lệnh ghi 0x0007 / đọc 0x0008): 0x0000 cổng gần nhất, 0x0001 cổng xa nhất (0-15, mỗi cổng 0,7 m),
//   0x0004 thời gian giữ "có người" sau khi mất mục tiêu (giây), 0x0010-0x001F ngưỡng kích hoạt từng cổng,
//   0x0020-0x002F ngưỡng duy trì từng cổng. Lệnh 0x0009 tự tính ngưỡng theo nhiễu môi trường, 0x000A hỏi tiến độ.
// Chân OT1 vẫn dùng để báo có người (nhanh, không phụ thuộc UART); UART chỉ để cài đặt và đọc khoảng cách.
#pragma once
#include <Arduino.h>

class Rd03 {
 public:
  static constexpr float GATE_M = 0.7f;
  static constexpr uint8_t GATES = 16;
  uint16_t distCm = 0;          // khoảng cách mục tiêu đọc được ở chế độ thường (0 = chưa có)
  uint32_t distAt = 0;
  uint32_t rxAt = 0;            // lần cuối nhận được byte nào từ radar (để phát hiện lỗi radar)

  void begin(HardwareSerial &s, int rx, int tx) { s_ = &s; s_->begin(115200, SERIAL_8N1, rx, tx); }

  bool enterCfg() { uint8_t v[2] = {1, 0}; return cmd(0x00FF, v, 2); }
  bool exitCfg() { return cmd(0x00FE, nullptr, 0); }

  bool readParam(uint16_t id, uint32_t &out) {
    uint8_t v[2] = {(uint8_t)id, (uint8_t)(id >> 8)}, r[8]; uint8_t n = 0;
    if (!cmd(0x0008, v, 2, r, &n) || n < 4) return false;
    out = r[0] | (r[1] << 8) | ((uint32_t)r[2] << 16) | ((uint32_t)r[3] << 24);
    return true;
  }
  bool writeParam(uint16_t id, uint32_t val) {
    uint8_t v[6] = {(uint8_t)id, (uint8_t)(id >> 8), (uint8_t)val, (uint8_t)(val >> 8), (uint8_t)(val >> 16), (uint8_t)(val >> 24)};
    return cmd(0x0007, v, 6);
  }
  // Hệ số x10 (vd 40 = 4,0): ngưỡng = nhiễu đo được x hệ số
  bool autoThreshold(uint16_t trig_x10, uint16_t hold_x10) {
    uint8_t v[4] = {(uint8_t)trig_x10, (uint8_t)(trig_x10 >> 8), (uint8_t)hold_x10, (uint8_t)(hold_x10 >> 8)};
    return cmd(0x0009, v, 4);
  }
  int autoProgress() {   // 0-100, -1 nếu lỗi
    uint8_t r[8]; uint8_t n = 0;
    if (!cmd(0x000A, nullptr, 0, r, &n) || n < 2) return -1;
    return r[0] | (r[1] << 8);
  }

  // Gọi trong loop(): đọc dòng chữ của chế độ thường ("ON", "OFF", "Range 123"...) để lấy khoảng cách
  void poll(uint32_t now) {
    if (!s_) return;
    while (s_->available()) {
      int c = s_->read();
      if (c < 0) break;
      rxAt = now;   // radar còn gửi dữ liệu qua UART
      if (c == '\n' || c == '\r') { line_[ln_] = 0; parseLine(now); ln_ = 0; }
      else if (ln_ < sizeof(line_) - 1) line_[ln_++] = (char)c;
      else ln_ = 0;
    }
    if (distCm && now - distAt > 3000) distCm = 0;
  }

 private:
  HardwareSerial *s_ = nullptr;
  char line_[40];
  uint8_t ln_ = 0;

  void parseLine(uint32_t now) {
    if (!ln_) return;
    for (uint8_t i = 0; i < ln_; i++) {
      if (line_[i] >= '0' && line_[i] <= '9' && i >= 5 && (strstr(line_, "ange") || strstr(line_, "ist"))) {
        long v = atol(line_ + i);
        if (v > 0 && v < 2000) { distCm = (uint16_t)v; distAt = now; }
        return;
      }
    }
    if (!strncmp(line_, "OFF", 3)) distCm = 0;
  }

  bool cmd(uint16_t word, const uint8_t *val, uint8_t vlen, uint8_t *ret = nullptr, uint8_t *retLen = nullptr, uint32_t timeout = 300) {
    if (!s_) return false;
    while (s_->available()) s_->read();
    uint8_t f[4 + 2 + 2 + 16 + 4] = {0xFD, 0xFC, 0xFB, 0xFA};
    uint16_t len = 2 + vlen;
    f[4] = len; f[5] = len >> 8; f[6] = word; f[7] = word >> 8;
    if (vlen) memcpy(f + 8, val, vlen);
    memcpy(f + 8 + vlen, "\x04\x03\x02\x01", 4);
    s_->write(f, 12 + vlen);
    // Đọc tới khi gặp khung ACK đúng mã lệnh
    static const uint8_t HDR[4] = {0xFD, 0xFC, 0xFB, 0xFA};
    uint8_t b[40]; uint8_t pos = 0; uint16_t need = 0;
    uint32_t t0 = millis();
    while (millis() - t0 < timeout) {
      if (!s_->available()) { delay(1); continue; }
      uint8_t c = s_->read();
      if (pos < 4) { pos = (c == HDR[pos]) ? pos + 1 : (c == HDR[0] ? 1 : 0); continue; }
      if (pos < sizeof(b)) b[pos] = c;
      pos++;
      if (pos == 6) { need = b[4] | (b[5] << 8); if (need < 4 || need > 24) { pos = 0; continue; } }
      if (pos >= 6 && pos == 6 + need + 4) {
        uint16_t w = b[6] | (b[7] << 8), st = b[8] | (b[9] << 8);
        if (w != (word | 0x0100)) { pos = 0; continue; }
        if (ret && retLen) { *retLen = min<uint16_t>(need - 4, 8); memcpy(ret, b + 10, *retLen); }
        return st == 0;
      }
    }
    return false;
  }
};
