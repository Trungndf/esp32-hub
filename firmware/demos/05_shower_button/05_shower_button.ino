/*
 * Demo 5 - Hệ thống tắm có kiểm soát, bản mô phỏng bằng CÔNG TẮC (ESP32-S3), 6 ô tắm
 *  - Mỗi ô: 1 công tắc giả lập radar (nhấn giữ = có người, nhả = không có người)
 *           1 công tắc giả lập lưu lượng (giữ = nước chảy, số giây giữ = lượng nước).
 *    Chân: ô1 39/40, ô2 9/10, ô3 11/12, ô4 13/8, ô5 17/18, ô6 21/47 (radar/nước).
 *  - Chỉ tính thời gian giữ công tắc nước khi ô đó đang có người. Giữ công tắc nước khi
 *    không có người quá ngưỡng => loa đọc "Ô tắm số N. Bạn tắm chưa đạt, yêu cầu tắm lại".
 *  - Đủ số giây cài đặt => loa đọc "Ô tắm số N. Bạn đã tắm đạt yêu cầu".
 *  - Loa MAX98357A: BCLK 15, LRC 16, DIN 7. OLED 0.91" SSD1306: SDA 41, SCL 42.
 *  - LED RGB onboard: đỏ = có ô không đạt, tím = vừa có ô đạt, xanh dương = có ô đang tắm.
 *  - Lệnh web: shower_target {liters: số giây}, shower_reset {stall: 0 = tất cả}, rgb.
 *  - Lệnh Serial 115200: status | target <giây> | nopres <giây> | reset [ô] | play start|pass|fail [ô]
 */
#include <HubClient.h>
#include <Preferences.h>
#include "shower_config.h"
#include "shower_audio.h"
#include "oled.h"

enum StallState : uint8_t { ST_IDLE, ST_SHOWERING, ST_PASSED, ST_FAILED };
static const char *STATE_NAME[] = {"cho", "dang_tam", "dat", "khong_dat"};

struct Button {
  uint8_t pin = 0;
  bool stable = false, last = false;   // true = đang nhấn
  uint32_t changedMs = 0;
  bool pressedEdge = false;            // chốt cạnh nhấn, tick() xử lý rồi xóa
  void begin(uint8_t p) { pin = p; pinMode(pin, INPUT_PULLUP); }
  void update(uint32_t now) {
    bool raw = digitalRead(pin) == LOW;
    if (raw != last) { last = raw; changedMs = now; }
    if (raw != stable && now - changedMs >= BTN_DEBOUNCE_MS) {
      stable = raw;
      if (stable) pressedEdge = true;
    }
  }
};

struct Stall {
  uint8_t id = 0;
  Button radar, flow;
  StallState state = ST_IDLE;
  bool present = false, flowing = false, startAnnounced = false;
  float validS = 0, noPresS = 0, totalS = 0;
  uint16_t failCount = 0, passCount = 0;
  uint32_t lastRadarMs = 0, lastActivityMs = 0, lastFailMs = 0;
};

HubClient hub;
bool hubOk = false;
Preferences prefs;
MiniOled oled;
Stall stalls[STALL_COUNT];
float targetS = DEFAULT_TARGET_S, noPresLimit = DEFAULT_NOPRES_S;
bool pushNow = false;
uint32_t lastPassMs = 0;

static void setState(Stall &s, StallState st) {
  if (s.state == st) return;
  Serial.printf("[O%u] %s -> %s\n", s.id, STATE_NAME[s.state], STATE_NAME[st]);
  s.state = st;
  pushNow = true;
}

static void resetSession(Stall &s) {
  s.validS = s.noPresS = s.totalS = 0;
  s.failCount = 0;
  s.lastFailMs = 0;
  s.startAnnounced = false;
  setState(s, ST_IDLE);
}

static void tick(Stall &s, uint32_t now, float dt) {
  // Công tắc radar
  bool present;
  if (RADAR_BTN_TOGGLE) {
    present = s.present;
    if (s.radar.pressedEdge) { s.radar.pressedEdge = false; present = !present; }
  } else {
    s.radar.pressedEdge = false;
    if (s.radar.stable) s.lastRadarMs = now;
    present = s.radar.stable;
#if PRESENCE_HOLD_MS > 0
    present = present || (s.lastRadarMs && now - s.lastRadarMs < PRESENCE_HOLD_MS);
#endif
  }
  if (present != s.present) {
    s.present = present; pushNow = true;
    Serial.printf("[O%u] radar: %s\n", s.id, present ? "CO NGUOI" : "KHONG CO NGUOI");
  }
  // Công tắc lưu lượng
  if (s.flow.stable != s.flowing) {
    s.flowing = s.flow.stable; pushNow = true;
    Serial.printf("[O%u] nuoc: %s\n", s.id, s.flowing ? "CHAY" : "DUNG");
  }
  float sec = s.flowing ? dt : 0;
  s.totalS += sec;
  if (s.present || s.flowing) s.lastActivityMs = now;

  if (s.state == ST_IDLE && s.flowing) setState(s, ST_SHOWERING);

  if (s.state == ST_SHOWERING || s.state == ST_FAILED) {
    if (s.present) {
      if (s.flowing) {
        if (s.state == ST_FAILED) setState(s, ST_SHOWERING);
        if (!s.startAnnounced) { s.startAnnounced = true; if (ANNOUNCE_START) audioPlay(SND_START, s.id); }
        s.validS += sec;
      }
      s.noPresS = 0;
    } else if (s.flowing) {
      s.noPresS += sec;
      bool firstFail = s.state != ST_FAILED && s.noPresS >= noPresLimit;
      bool repeat = s.state == ST_FAILED && now - s.lastFailMs >= FAIL_REPEAT_MS;
      if (firstFail || repeat) {
        if (firstFail) {
          s.failCount++;
          Serial.printf("[O%u] KHONG DAT: giu nuoc %.1f s khi khong co nguoi\n", s.id, s.noPresS);
          if (RESET_ON_FAIL) s.validS = 0;
          s.startAnnounced = false;
          setState(s, ST_FAILED);
        }
        s.lastFailMs = now;
        audioPlay(SND_FAIL, s.id);
      }
    }
    if (s.state == ST_SHOWERING && s.validS >= targetS) {
      Serial.printf("[O%u] DAT: %.1f / %.1f s\n", s.id, s.validS, targetS);
      s.passCount++;
      lastPassMs = now;
      setState(s, ST_PASSED);
      audioPlay(SND_PASS, s.id);
    }
  }

  if (s.state != ST_IDLE && now - s.lastActivityMs >= SESSION_END_MS) {
    Serial.printf("[O%u] Ket thuc luot: %s, tinh %.1f s / tong %.1f s, %u lan vi pham\n", s.id,
                  s.state == ST_PASSED ? "DAT" : "KHONG DAT", s.validS, s.totalS, s.failCount);
    resetSession(s);
  }
}

static void updateLed(uint32_t now) {
  static uint32_t key = 0xFFFFFFFF;
  bool anyFail = false, anyShower = false, anyPresent = false;
  for (auto &s : stalls) {
    anyFail |= s.state == ST_FAILED;
    anyShower |= s.state == ST_SHOWERING;
    anyPresent |= s.present;
  }
  uint8_t r = 4, g = 4, b = 4;                                 // chờ: trắng nhạt
  if (anyFail) { r = 40; g = 0; b = 0; }
  else if (lastPassMs && now - lastPassMs < 3000) { r = 25; g = 0; b = 30; }
  else if (anyShower) { r = 0; g = 10; b = 40; }
  else if (anyPresent) { r = 0; g = 30; b = 0; }
  uint32_t k = (r << 16) | (g << 8) | b;
  if (k != key) { key = k; hubLed(hub.cfg, r, g, b); }
}

// OLED 128x32: dòng 1 tiêu đề + mức cần đạt + HUB; 3 dòng sau mỗi dòng 2 ô.
// Mỗi ô: "<số><*: có người><~: nước chảy> <giây | DAT | LOI | -->"
static void updateOled(uint32_t now) {
  static uint32_t last = 0;
  if (!oled.ok() || now - last < 200) return;
  last = now;
  char b[24];
  bool blink = (now / 400) & 1;
  oled.clear();
  snprintf(b, sizeof(b), "MUC %.0fs", targetS);
  oled.text(0, 0, b);
  const char *net = !hubOk ? "" : hub.connected() ? "HUB" : "...";
  oled.text(128 - 6 * strlen(net), 0, net);
  for (uint8_t i = 0; i < STALL_COUNT; i++) {
    Stall &s = stalls[i];
    char v[8];
    if (s.state == ST_PASSED) strcpy(v, " DAT");
    else if (s.state == ST_FAILED) strcpy(v, blink ? " LOI" : "");
    else if (s.state == ST_IDLE) strcpy(v, "  --");
    else snprintf(v, sizeof(v), "%4.1f", s.validS);
    snprintf(b, sizeof(b), "%u%c%c%s", s.id, s.present ? '*' : ' ', s.flowing ? '~' : ' ', v);
    oled.text((i & 1) ? 66 : 0, 8 + (i / 2) * 8, b);
  }
  if (STALL_COUNT > 1) for (int y = 8; y < 32; y += 2) oled.pixel(62, y);
  oled.show();
}

static float r1(float v) { return roundf(v * 10) / 10; }

// Telemetry: o1_state, o1_present, o1_flowing, o1_water_s, o1_fails, o1_passes ... o6_*
static void addTelemetry(JsonObject t) {
  t["target_s"] = targetS;
  for (auto &s : stalls) {
    String px = "o" + String(s.id) + "_";
    t[px + "state"] = STATE_NAME[s.state];
    t[px + "present"] = s.present;
    t[px + "flowing"] = s.flowing;
    t[px + "water_s"] = r1(s.validS);
    t[px + "fails"] = s.failCount;
    t[px + "passes"] = s.passCount;
  }
}

static void printStatus() {
  for (auto &s : stalls)
    Serial.printf("[O%u] %-9s nguoi=%d nuoc=%d tinh %.1f/%.1f s, khong nguoi %.1f s, dat %u, vi pham %u\n", s.id,
                  STATE_NAME[s.state], s.present, s.flowing, s.validS, targetS, s.noPresS, s.passCount, s.failCount);
  Serial.printf("target=%.1f s, nopres=%.1f s, hub=%s\n", targetS, noPresLimit,
                !hubOk ? "chua cau hinh" : hub.connected() ? "online" : "offline");
}

static void setTarget(float v) { targetS = v; prefs.putFloat("target", v); pushNow = true; }
static void resetStalls(int n) { for (auto &s : stalls) if (!n || s.id == n) resetSession(s); }

static void handleSerial() {
  static String line;
  while (Serial.available()) {
    char c = Serial.read();
    if (c != '\n' && c != '\r') { if (line.length() < 64) line += c; continue; }
    line.trim();
    if (!line.length()) continue;
    String cmd = line, arg;
    int sp = line.indexOf(' ');
    if (sp > 0) { cmd = line.substring(0, sp); arg = line.substring(sp + 1); arg.trim(); }
    cmd.toLowerCase();
    float v = arg.toFloat();
    if (cmd == "target" && v > 0) setTarget(v);
    else if (cmd == "nopres" && v > 0) { noPresLimit = v; prefs.putFloat("nopres", v); }
    else if (cmd == "reset") resetStalls(arg.toInt());
    else if (cmd == "play") {
      int sp2 = arg.indexOf(' ');
      String what = sp2 > 0 ? arg.substring(0, sp2) : arg;
      uint8_t st = sp2 > 0 ? arg.substring(sp2 + 1).toInt() : 0;
      audioPlay(what == "start" ? SND_START : what == "pass" ? SND_PASS : SND_FAIL, st);
    }
    else if (cmd != "status") Serial.println("Lenh: status | target <giay> | nopres <giay> | reset [o] | play start|pass|fail [o]");
    printStatus();
    line = "";
  }
}

void setup() {
  Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(0);
#endif
  delay(200);
  Serial.printf("\n=== He thong tam - ban demo cong tac, %u o (ESP32 Hub) ===\n", STALL_COUNT);
  prefs.begin("showerbtn", false);
  targetS = prefs.getFloat("target", DEFAULT_TARGET_S);
  noPresLimit = prefs.getFloat("nopres", DEFAULT_NOPRES_S);
  for (uint8_t i = 0; i < STALL_COUNT; i++) {
    Stall &s = stalls[i];
    s.id = i + 1;
    s.radar.begin(STALL_PINS[i].radarBtn);
    s.flow.begin(STALL_PINS[i].flowBtn);
    Serial.printf("[O%u] cong tac radar GPIO%u (%s), cong tac nuoc GPIO%u\n", s.id, STALL_PINS[i].radarBtn,
                  RADAR_BTN_TOGGLE ? "nhan doi trang thai" : "nhan giu = co nguoi", STALL_PINS[i].flowBtn);
  }
  audioBegin();
  Serial.printf("[oled] %s\n", oled.begin(OLED_SDA_PIN, OLED_SCL_PIN, OLED_ADDR) ? "OK" : "khong tim thay (kiem tra SDA/SCL)");

  hubOk = hub.begin("shower-button", "2.0.0");
  if (!hubOk) {
    Serial.println("[hub] Chua co cau hinh WiFi/server: chay doc lap.");
  } else {
    hub.interval = 2000;
    hub.onTelemetry(addTelemetry);
    hub.onCommand([](const String &cmd, JsonObject p, String &msg) {
      if (cmd == "shower_target") {
        float v = p["liters"] | 0.0f;   // bản công tắc: đơn vị là giây
        if (v < 1 || v > 500) { msg = "1-500 giay"; return false; }
        setTarget(v);
        return true;
      }
      if (cmd == "shower_reset") { resetStalls(p["stall"] | 0); return true; }
      if (cmd == "rgb") { hubLed(hub.cfg, p["r"] | 0, p["g"] | 0, p["b"] | 0); return true; }
      msg = "lenh khong ho tro";
      return false;
    });
  }
  printStatus();
}

void loop() {
  static uint32_t lastTick = millis();
  uint32_t now = millis();
  handleSerial();
  for (auto &s : stalls) { s.radar.update(now); s.flow.update(now); }
  if (now - lastTick >= TICK_MS) {
    float dt = (now - lastTick) / 1000.0f;
    lastTick = now;
    for (auto &s : stalls) tick(s, now, dt);
  }
  updateLed(now);
  updateOled(now);
  if (hubOk) {
    hub.loop();
    if (pushNow && hub.connected()) { pushNow = false; hub.sendTelemetry(); }
  }
}
