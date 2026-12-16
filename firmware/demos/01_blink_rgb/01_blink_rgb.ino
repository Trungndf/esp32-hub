/*
 * Demo 1 - Blink (chạy độc lập, mọi dòng ESP32)
 *  - Board có LED RGB (S3/S2/C3): đổi màu cầu vồng.  Board có LED thường (ESP32 DevKit): nhấp nháy.
 *  - Serial (115200) in thông tin chip, flash, PSRAM, MAC mỗi 2 giây.
 * Nếu đã nạp qua trang web, chân/loại LED lấy từ cấu hình; nếu chưa thì dùng mặc định theo chip.
 */
#include <WiFi.h>
#include <HubConfig.h>

HubConfig cfg;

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
  hubLoadConfig(cfg);         // không bắt buộc: nếu chưa có cấu hình thì giữ giá trị mặc định
  WiFi.mode(WIFI_STA);        // để đọc được địa chỉ MAC
}

void loop() {
  static int hue = 0;
  static uint32_t lastPrint = 0, lastBlink = 0;
  static bool on = false;

  if (cfg.ledRgb) {
    uint8_t r, g, b;
    hsv(hue, r, g, b);
    hubLed(cfg, r, g, b);
    hue = (hue + 3) % 360;
  } else if (millis() - lastBlink > 400) {
    lastBlink = millis(); on = !on;
    hubLed(cfg, on ? 255 : 0, 0, 0);
  }

  if (millis() - lastPrint > 2000) {
    lastPrint = millis();
    Serial.printf("[blink] %s rev%d, %d nhan | flash %u MB | PSRAM %u MB | heap trong %u KB | uptime %lu s | MAC %s\n",
                  ESP.getChipModel(), (int)ESP.getChipRevision(), (int)ESP.getChipCores(),
                  (unsigned)(ESP.getFlashChipSize() / 1048576), (unsigned)(ESP.getPsramSize() / 1048576),
                  (unsigned)(ESP.getFreeHeap() / 1024), (unsigned long)(millis() / 1000), WiFi.macAddress().c_str());
  }
  delay(30);
}
