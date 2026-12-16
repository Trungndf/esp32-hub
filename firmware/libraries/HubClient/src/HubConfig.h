#pragma once
/*
 * Đọc cấu hình (WiFi, địa chỉ server, token...) từ partition data "hubcfg" (subtype 0x40).
 * Trang web "Nạp firmware" ghi cấu hình này vào flash cùng lúc nạp firmware, nên KHÔNG cần
 * sửa code hay biên dịch lại khi đổi WiFi/server.
 *
 * Định dạng: "HUBCFG1\n" (8 byte) + độ dài JSON (uint32 little-endian) + JSON UTF-8.
 * Chạy trên ESP32, ESP32-S2, ESP32-S3, ESP32-C3.
 */
#include <Arduino.h>
#include <ArduinoJson.h>
#include <esp_partition.h>

#define HUB_CFG_SUBTYPE 0x40

// Chân LED mặc định theo từng dòng chip (có thể đổi trên trang web lúc nạp)
#if CONFIG_IDF_TARGET_ESP32S3
  #define HUB_DEF_LED_PIN 48     // LED RGB onboard: GPIO48 (board v1.0) hoặc GPIO38 (v1.1)
  #define HUB_DEF_LED_RGB 1
#elif CONFIG_IDF_TARGET_ESP32S2
  #define HUB_DEF_LED_PIN 18     // Saola-1: LED RGB ở GPIO18
  #define HUB_DEF_LED_RGB 1
#elif CONFIG_IDF_TARGET_ESP32C3
  #define HUB_DEF_LED_PIN 8      // DevKitM-1: LED RGB ở GPIO8 (nhiều board mini dùng LED thường)
  #define HUB_DEF_LED_RGB 1
#else
  #define HUB_DEF_LED_PIN 2      // ESP32 DevKit: LED thường ở GPIO2
  #define HUB_DEF_LED_RGB 0
#endif

struct HubConfig {
  String ssid, pass, host, id, token;
  uint16_t port = 80;
  bool tls = false;
  int  ledPin = HUB_DEF_LED_PIN;
  bool ledRgb = (HUB_DEF_LED_RGB != 0);   // true: WS2812 (RGB), false: LED thường bật/tắt
  int  relayPin = 4;                      // chân điều khiển relay/LED ngoài
};

// Đặt màu LED. LED thường: sáng nếu có bất kỳ kênh màu nào > 0.
inline void hubLed(const HubConfig& c, uint8_t r, uint8_t g, uint8_t b) {
  if (c.ledRgb) {
    neopixelWrite(c.ledPin, r, g, b);
  } else {
    pinMode(c.ledPin, OUTPUT);
    digitalWrite(c.ledPin, (r | g | b) ? HIGH : LOW);
  }
}

inline bool hubLoadConfig(HubConfig& c) {
  const esp_partition_t* p = esp_partition_find_first(
      ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)HUB_CFG_SUBTYPE, "hubcfg");
  if (!p) return false;
  uint8_t hdr[12];
  if (esp_partition_read(p, 0, hdr, sizeof(hdr)) != ESP_OK) return false;
  if (memcmp(hdr, "HUBCFG1\n", 8) != 0) return false;   // flash trống hoặc chưa cấu hình
  uint32_t len;
  memcpy(&len, hdr + 8, 4);
  if (len == 0 || len > 2048) return false;
  char* buf = (char*)malloc(len + 1);
  if (!buf) return false;
  if (esp_partition_read(p, 12, buf, len) != ESP_OK) { free(buf); return false; }
  buf[len] = 0;
  JsonDocument d;
  DeserializationError err = deserializeJson(d, buf);
  free(buf);
  if (err) return false;
  c.ssid     = (const char*)(d["ssid"] | "");
  c.pass     = (const char*)(d["pass"] | "");
  c.host     = (const char*)(d["host"] | "");
  c.id       = (const char*)(d["id"] | "esp32");
  c.token    = (const char*)(d["token"] | "");
  c.port     = d["port"] | 80;
  c.tls      = d["tls"] | false;
  c.ledPin   = d["led_pin"] | HUB_DEF_LED_PIN;
  c.ledRgb   = d["led_rgb"] | (HUB_DEF_LED_RGB != 0);
  c.relayPin = d["relay_pin"] | 4;
  return c.ssid.length() > 0;
}
