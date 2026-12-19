// Driver tối giản cho màn hình OLED 0.91" SSD1306 128x32 (I2C), không cần thư viện ngoài.
#pragma once
#include <Arduino.h>
#include <Wire.h>
#include "oled_font.h"

class MiniOled {
 public:
  bool begin(int sda, int scl, uint8_t addr = 0x3C) {
    addr_ = addr;
    Wire.begin(sda, scl, 400000);
    Wire.beginTransmission(addr_);
    ok_ = Wire.endTransmission() == 0;
    if (!ok_) return false;
    static const uint8_t init[] = {0xAE, 0xD5, 0x80, 0xA8, 0x1F, 0xD3, 0x00, 0x40, 0x8D, 0x14, 0x20, 0x00,
                                   0xA1, 0xC8, 0xDA, 0x02, 0x81, 0x8F, 0xD9, 0xF1, 0xDB, 0x40, 0xA4, 0xA6,
                                   0x2E, 0xAF};
    for (uint8_t c : init) cmd(c);
    clear();
    show();
    return true;
  }
  bool ok() const { return ok_; }
  void clear() { memset(buf_, 0, sizeof(buf_)); }

  void pixel(int x, int y, bool on = true) {
    if (x < 0 || x >= 128 || y < 0 || y >= 32) return;
    if (on) buf_[x + (y / 8) * 128] |= 1 << (y & 7);
    else    buf_[x + (y / 8) * 128] &= ~(1 << (y & 7));
  }
  void fillRect(int x, int y, int w, int h, bool on = true) {
    for (int i = x; i < x + w; i++) for (int j = y; j < y + h; j++) pixel(i, j, on);
  }
  void rect(int x, int y, int w, int h) {
    for (int i = x; i < x + w; i++) { pixel(i, y); pixel(i, y + h - 1); }
    for (int j = y; j < y + h; j++) { pixel(x, j); pixel(x + w - 1, j); }
  }
  // Vẽ chữ ASCII (không dấu). scale 1 = 6x8 px mỗi ký tự, scale 2 = 12x16.
  int text(int x, int y, const char *s, uint8_t scale = 1) {
    for (; *s; s++, x += 6 * scale) {
      char c = *s;
      if (c < 32 || c > 126) c = '?';
      const uint8_t *g = OLED_FONT5x7 + (c - 32) * 5;
      for (int col = 0; col < 5; col++) {
        uint8_t bits = pgm_read_byte(g + col);
        for (int row = 0; row < 8; row++)
          if (bits & (1 << row)) fillRect(x + col * scale, y + row * scale, scale, scale);
      }
    }
    return x;
  }
  void show() {
    if (!ok_) return;
    cmd(0x21); cmd(0); cmd(127);
    cmd(0x22); cmd(0); cmd(3);
    for (size_t i = 0; i < sizeof(buf_); i += 16) {
      Wire.beginTransmission(addr_);
      Wire.write(0x40);
      Wire.write(buf_ + i, 16);
      Wire.endTransmission();
    }
  }

 private:
  uint8_t addr_ = 0x3C, buf_[512];
  bool ok_ = false;
  void cmd(uint8_t c) { Wire.beginTransmission(addr_); Wire.write(0x00); Wire.write(c); Wire.endTransmission(); }
};
