#pragma once
#include <WiFi.h>
#include <WebSocketsClient.h>
#include <functional>
#include "HubConfig.h"

/*
 * Client WebSocket 2 chiều tới ESP32 Hub (ESP32 / S2 / S3 / C3).
 *   - Tự kết nối WiFi + WebSocket, tự kết nối lại, ping/pong phát hiện rớt mạng.
 *   - Tự gửi telemetry định kỳ (rssi, heap, psram, uptime, temp) + dữ liệu riêng của demo.
 *   - Nhận lệnh từ server, trả ack. Lệnh "interval" và "reboot" đã được xử lý sẵn.
 */
class HubClient {
 public:
  // Trả true nếu lệnh được xử lý; ghi lý do lỗi vào msg nếu trả false.
  using CmdHandler = std::function<bool(const String& cmd, JsonObject payload, String& msg)>;
  using TelemetryFn = std::function<void(JsonObject data)>;
  // Tin nhắn khác "command" từ server (vd "event_ack")
  using MessageFn = std::function<void(const String& type, JsonDocument& doc)>;

  HubConfig cfg;
  uint32_t interval = 5000;   // ms giữa 2 lần gửi telemetry

  void onCommand(CmdHandler h) { handler_ = h; }
  void onTelemetry(TelemetryFn f) { tele_ = f; }
  void onMessage(MessageFn f) { msg_ = f; }

  // Gửi một tin JSON tùy ý (vd {"type":"event",...}). Trả false nếu chưa kết nối.
  bool sendJson(JsonDocument& d) { if (!ready_) return false; send(d); return true; }
  bool connected() const { return ready_; }

  // Trả false nếu chưa có cấu hình (chưa nạp qua trang web).
  bool begin(const char* fwName, const char* fwVersion) {
    fwName_ = fwName; fwVer_ = fwVersion;
    if (!hubLoadConfig(cfg)) return false;
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(cfg.ssid.c_str(), cfg.pass.c_str());
    String path = "/ws/device?id=" + cfg.id + "&token=" + cfg.token;
    if (cfg.tls) ws_.beginSSL(cfg.host.c_str(), cfg.port, path.c_str());
    else         ws_.begin(cfg.host.c_str(), cfg.port, path.c_str());
    ws_.onEvent([this](WStype_t t, uint8_t* p, size_t l) { onEvent(t, p, l); });
    ws_.setReconnectInterval(3000);
    ws_.enableHeartbeat(15000, 3000, 2);
    return true;
  }

  void loop() {
    if (WiFi.status() != WL_CONNECTED) { ready_ = false; return; }
    ws_.loop();
    if (ready_ && millis() - last_ >= interval) sendTelemetry();
  }

  void sendTelemetry() {
    if (!ready_) return;
    last_ = millis();
    JsonDocument d;
    d["type"] = "telemetry";
    JsonObject t = d["data"].to<JsonObject>();
    t["temp"]   = temperatureRead();
    t["rssi"]   = WiFi.RSSI();
    t["heap"]   = ESP.getFreeHeap() / 1024;
    t["psram"]  = ESP.getFreePsram() / 1024;
    t["uptime"] = millis() / 1000;
    if (tele_) tele_(t);
    send(d);
  }

 private:
  WebSocketsClient ws_;
  CmdHandler handler_;
  TelemetryFn tele_;
  MessageFn msg_;
  String fwName_, fwVer_;
  bool ready_ = false;
  uint32_t last_ = 0;

  void send(JsonDocument& d) { String s; serializeJson(d, s); ws_.sendTXT(s); }

  void sendHello() {
    JsonDocument d;
    d["type"] = "hello";
    JsonObject i = d["info"].to<JsonObject>();
    i["chip"] = ESP.getChipModel();
    i["chip_rev"] = (int)ESP.getChipRevision();
    i["cores"] = (int)ESP.getChipCores();
    i["mac"] = WiFi.macAddress();
    i["flash_mb"] = ESP.getFlashChipSize() / 1048576;
    i["psram_mb"] = ESP.getPsramSize() / 1048576;
    i["ip"] = WiFi.localIP().toString();
    i["fw"] = fwName_;
    i["fw_ver"] = fwVer_;
    send(d);
  }

  void ack(uint32_t id, bool ok, const String& msg = "") {
    JsonDocument d;
    d["type"] = "ack";
    d["id"] = id;
    d["ok"] = ok;
    if (msg.length()) d["result"]["msg"] = msg;
    send(d);
  }

  void onCommand_(uint32_t id, const String& cmd, JsonObject p) {
    String msg; bool ok = true;
    if (cmd == "interval") {
      uint32_t ms = p["ms"] | 5000;
      interval = constrain(ms, 500, 600000);
    } else if (cmd == "reboot") {
      ack(id, true); delay(300); ESP.restart(); return;
    } else if (handler_) {
      ok = handler_(cmd, p, msg);
    } else { ok = false; msg = "lenh khong ho tro"; }
    ack(id, ok, msg);
    if (ok) sendTelemetry();
  }

  void onEvent(WStype_t type, uint8_t* payload, size_t length) {
    switch (type) {
      case WStype_CONNECTED:
        Serial.println("[hub] da ket noi server");
        ready_ = true; sendHello(); sendTelemetry(); break;
      case WStype_DISCONNECTED:
        Serial.println("[hub] mat ket noi"); ready_ = false; break;
      case WStype_TEXT: {
        JsonDocument d;
        if (deserializeJson(d, payload, length)) return;
        String type = (const char*)(d["type"] | "");
        if (type == "command")
          onCommand_(d["id"] | 0, String((const char*)(d["command"] | "")), d["payload"].as<JsonObject>());
        else if (msg_) msg_(type, d);
        break;
      }
      default: break;
    }
  }
};
