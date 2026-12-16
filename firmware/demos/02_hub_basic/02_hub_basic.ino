/*
 * Demo 2 - Hub Basic
 * Kết nối 2 chiều với ESP32 Hub:
 *   ESP32 -> Server : telemetry (nhiệt độ chip, rssi, heap, psram, uptime, relay)
 *   Server -> ESP32 : lệnh relay {on}, rgb {r,g,b}, interval {ms}, reboot
 * Cấu hình WiFi/server do trang web ghi vào phân vùng "hubcfg" lúc nạp.
 */
#include <HubClient.h>

HubClient hub;
bool cfgOk = false;
bool relayState = false;

void setup() {
  Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(0);
#endif
  cfgOk = hub.begin("hub-basic", "1.0.0");
  if (!cfgOk) return;

  pinMode(hub.cfg.relayPin, OUTPUT);
  digitalWrite(hub.cfg.relayPin, LOW);
  neopixelWrite(hub.cfg.rgbPin, 0, 0, 20);   // xanh dương nhạt: đang kết nối

  hub.onTelemetry([](JsonObject t) { t["relay"] = relayState; });

  hub.onCommand([](const String& cmd, JsonObject p, String& msg) {
    if (cmd == "relay") {
      relayState = p["on"] | false;
      digitalWrite(hub.cfg.relayPin, relayState);
      return true;
    }
    if (cmd == "rgb") {
      neopixelWrite(hub.cfg.rgbPin, p["r"] | 0, p["g"] | 0, p["b"] | 0);
      return true;
    }
    msg = "lenh khong ho tro";
    return false;
  });
}

void loop() {
  if (!cfgOk) {   // chưa cấu hình: nhấp nháy đỏ + nhắc trên Serial
    static uint32_t t = 0; static bool on = false;
    if (millis() - t > 500) {
      t = millis(); on = !on;
      neopixelWrite(48, on ? 30 : 0, 0, 0);
      if (!on) Serial.println("[hub] Chua co cau hinh WiFi/server. Hay nap lai bang trang web Hub (muc Nap firmware).");
    }
    return;
  }
  hub.loop();
}
