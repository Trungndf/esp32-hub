/*
 * Demo 1 - Blink RGB (chạy độc lập)
 * LED RGB onboard đổi màu cầu vồng; Serial (115200) in thông tin chip/flash/PSRAM mỗi 2 giây.
 */
#include <HubConfig.h>

int rgbPin = 48;

// Chuyển màu HSV (h: 0-359) sang RGB, độ sáng thấp để đỡ chói
void hsv(int h, uint8_t& r, uint8_t& g, uint8_t& b) {
  const uint8_t v = 40;
  int region = h / 60, rem = (h % 60) * 255 / 60;
  uint8_t q = v * (255 - rem) / 255, t = v * rem / 255;
  switch (region) {
    case 0: r = v; g = t; b = 0; break;
    case 1: r = q; g = v; b = 0; break;
    case 2: r = 0; g = v; b = t; break;
    case 3: r = 0; g = q; b = v; break;
    case 4: r = t; g = 0; b = v; break;
    default: r = v; g = 0; b = q; break;
  }
}

void setup() {
  Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(0);   // không bị chặn khi chưa mở Serial Monitor
#endif
  HubConfig c;
  if (hubLoadConfig(c)) rgbPin = c.rgbPin;   // nếu đã cấu hình qua web thì dùng chân LED đã chọn
}

void loop() {
  static int hue = 0;
  static uint32_t lastPrint = 0;
  uint8_t r, g, b;
  hsv(hue, r, g, b);
  neopixelWrite(rgbPin, r, g, b);
  hue = (hue + 3) % 360;

  if (millis() - lastPrint > 2000) {
    lastPrint = millis();
    Serial.printf("[blink] %s | flash %u MB | PSRAM %u MB (trống %u KB) | heap trống %u KB | uptime %lu s\n",
                  ESP.getChipModel(), ESP.getFlashChipSize() / 1048576,
                  ESP.getPsramSize() / 1048576, ESP.getFreePsram() / 1024,
                  ESP.getFreeHeap() / 1024, millis() / 1000);
  }
  delay(30);
}
