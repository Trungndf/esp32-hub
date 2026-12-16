/*
 * Demo 3 - Hub WiFi Scanner
 * Ví dụ thêm dữ liệu riêng vào telemetry (aps, best_ssid, best_rssi) và xử lý lệnh riêng "scan".
 * Quét không chặn (async) nên kết nối với server không bị gián đoạn.
 */
#include <HubClient.h>

HubClient hub;
bool cfgOk = false;
bool scanning = false;
uint32_t lastScan = 0;
int aps = -1, bestRssi = -127;
String bestSsid = "";

void startScan() {
  if (scanning) return;
  scanning = true;
  lastScan = millis();
  WiFi.scanNetworks(true);   // true = chạy nền
}

void collectScan() {
  int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_RUNNING || n == WIFI_SCAN_FAILED) { if (n == WIFI_SCAN_FAILED) scanning = false; return; }
  aps = n; bestRssi = -127; bestSsid = "";
  for (int i = 0; i < n; i++)
    if (WiFi.RSSI(i) > bestRssi) { bestRssi = WiFi.RSSI(i); bestSsid = WiFi.SSID(i); }
  WiFi.scanDelete();
  scanning = false;
  Serial.printf("[scan] %d mang, manh nhat: %s (%d dBm)\n", aps, bestSsid.c_str(), bestRssi);
  hub.sendTelemetry();   // đẩy kết quả lên web ngay
}

void setup() {
  Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(0);
#endif
  cfgOk = hub.begin("hub-wifi-scan", "1.0.0");
  if (!cfgOk) return;
  neopixelWrite(hub.cfg.rgbPin, 0, 0, 20);

  hub.onTelemetry([](JsonObject t) {
    if (aps >= 0) { t["aps"] = aps; t["best_ssid"] = bestSsid; t["best_rssi"] = bestRssi; }
    t["scanning"] = scanning;
  });

  hub.onCommand([](const String& cmd, JsonObject p, String& msg) {
    if (cmd == "scan") { startScan(); return true; }
    if (cmd == "rgb") { neopixelWrite(hub.cfg.rgbPin, p["r"] | 0, p["g"] | 0, p["b"] | 0); return true; }
    msg = "lenh khong ho tro";
    return false;
  });
}

void loop() {
  if (!cfgOk) {
    static uint32_t t = 0; static bool on = false;
    if (millis() - t > 500) {
      t = millis(); on = !on;
      neopixelWrite(48, on ? 30 : 0, 0, 0);
      if (!on) Serial.println("[hub] Chua co cau hinh WiFi/server. Hay nap lai bang trang web Hub (muc Nap firmware).");
    }
    return;
  }
  hub.loop();
  if (scanning) collectScan();
  else if (hub.connected() && millis() - lastScan > 30000) startScan();
}
