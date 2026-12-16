/*
 * ESP32-S3 N16R8  <->  Web server (WebSocket 2 chiều)
 *
 * Thư viện cần cài (Library Manager):
 *   - WebSockets  (tác giả Markus Sattler / Links2004)
 *   - ArduinoJson (Benoit Blanchon) v7
 *
 * Cài đặt board trong Arduino IDE:
 *   Board           : ESP32S3 Dev Module
 *   Flash Size      : 16MB (128Mb)
 *   PSRAM           : OPI PSRAM        <-- bắt buộc với N16R8 (octal)
 *   Partition Scheme: 16M Flash (3MB APP/9.9MB FATFS) hoặc tương tự
 *   USB CDC On Boot : Enabled (để Serial in ra qua cổng USB)
 *
 * LƯU Ý: với N16R8, GPIO35/36/37 dùng cho PSRAM/Flash octal -> KHÔNG dùng.
 */
#include <WiFi.h>
#include <WebSocketsClient.h>
#include <ArduinoJson.h>

// ====== CẤU HÌNH ======
const char* WIFI_SSID   = "CHANNUOI.HPG";
const char* WIFI_PASS   = "hoaphat39@ndc";
const char* SERVER_HOST = "10.16.92.150";   // IP máy chạy docker compose
const uint16_t SERVER_PORT = 8080;           // = WEB_PORT trong .env
const char* DEVICE_ID   = "esp32s3-01";
const char* DEVICE_TOKEN = "DFSDfsdfSDFSDfew2";  // = DEVICE_TOKEN trong .env

#define RGB_PIN    48   // LED RGB onboard: GPIO48 (bản v1.0) hoặc GPIO38 (bản v1.1)
#define RELAY_PIN  4    // chân điều khiển relay/LED ngoài
// =======================

WebSocketsClient ws;
uint32_t sendInterval = 5000;
uint32_t lastSend = 0;
bool relayState = false;
bool wsReady = false;

void sendJson(JsonDocument& doc) {
  String s; serializeJson(doc, s);
  ws.sendTXT(s);
}

void sendHello() {
  JsonDocument d;
  d["type"] = "hello";
  JsonObject i = d["info"].to<JsonObject>();
  i["chip"] = ESP.getChipModel();
  i["flash_mb"] = ESP.getFlashChipSize() / 1048576;
  i["psram_mb"] = ESP.getPsramSize() / 1048576;
  i["ip"] = WiFi.localIP().toString();
  sendJson(d);
}

void sendTelemetry() {
  JsonDocument d;
  d["type"] = "telemetry";
  JsonObject t = d["data"].to<JsonObject>();
  t["temp"]   = temperatureRead();                 // nhiệt độ chip
  t["rssi"]   = WiFi.RSSI();
  t["heap"]   = ESP.getFreeHeap() / 1024;
  t["psram"]  = ESP.getFreePsram() / 1024;
  t["uptime"] = millis() / 1000;
  t["relay"]  = relayState;
  sendJson(d);
}

void sendAck(uint32_t id, bool ok, const char* msg = "") {
  JsonDocument d;
  d["type"] = "ack";
  d["id"] = id;
  d["ok"] = ok;
  if (*msg) d["result"]["msg"] = msg;
  sendJson(d);
}

void handleCommand(uint32_t id, const String& cmd, JsonObject p) {
  if (cmd == "relay") {
    relayState = p["on"] | false;
    digitalWrite(RELAY_PIN, relayState);
    sendAck(id, true);
    sendTelemetry();
  } else if (cmd == "rgb") {
    neopixelWrite(RGB_PIN, p["r"] | 0, p["g"] | 0, p["b"] | 0);
    sendAck(id, true);
  } else if (cmd == "interval") {
    uint32_t ms = p["ms"] | 5000;
    sendInterval = constrain(ms, 500, 600000);
    sendAck(id, true);
  } else if (cmd == "reboot") {
    sendAck(id, true);
    delay(300);
    ESP.restart();
  } else {
    sendAck(id, false, "lenh khong ho tro");
  }
}

void onWsEvent(WStype_t type, uint8_t* payload, size_t length) {
  switch (type) {
    case WStype_CONNECTED:
      Serial.println("[WS] da ket noi server");
      wsReady = true;
      sendHello();
      sendTelemetry();
      break;
    case WStype_DISCONNECTED:
      Serial.println("[WS] mat ket noi");
      wsReady = false;
      break;
    case WStype_TEXT: {
      JsonDocument d;
      if (deserializeJson(d, payload, length)) return;
      if (String((const char*)d["type"]) == "command") {
        handleCommand(d["id"] | 0, String((const char*)d["command"]), d["payload"].as<JsonObject>());
      }
      break;
    }
    default: break;
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(RELAY_PIN, OUTPUT);
  digitalWrite(RELAY_PIN, LOW);
  neopixelWrite(RGB_PIN, 0, 0, 0);

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.print("Ket noi WiFi");
  while (WiFi.status() != WL_CONNECTED) { delay(500); Serial.print("."); }
  Serial.printf("\nIP: %s | PSRAM: %u MB\n", WiFi.localIP().toString().c_str(), ESP.getPsramSize() / 1048576);

  String path = String("/ws/device?id=") + DEVICE_ID + "&token=" + DEVICE_TOKEN;
  ws.begin(SERVER_HOST, SERVER_PORT, path);
  ws.onEvent(onWsEvent);
  ws.setReconnectInterval(3000);
  ws.enableHeartbeat(15000, 3000, 2);   // ping/pong phát hiện rớt kết nối
}

void loop() {
  ws.loop();
  if (wsReady && millis() - lastSend >= sendInterval) {
    lastSend = millis();
    sendTelemetry();
  }
}
