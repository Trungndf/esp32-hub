/*
 * Demo 4 - Hệ thống tắm có kiểm soát (ESP32-S3)
 *  - YF-S201 (ngắt ngoài) đo lượng nước, radar RD-03 (chân OT1) xác định có người.
 *  - Nước chỉ được tính khi có người. Xả nước khi không có người (vượt ngưỡng)
 *    => loa báo "Tắm không đạt, vui lòng tắm lại" và xóa lượng đã tính.
 *  - Đủ lượng nước cài đặt => loa báo "Tắm đạt".
 *  - Gửi trạng thái lên Hub (telemetry), gửi ngay khi trạng thái đổi.
 *  - Lệnh từ web: shower_target {liters}, shower_reset {stall}, rgb.
 *  - Mất WiFi / chưa cấu hình Hub: vẫn chạy bình thường (chế độ độc lập).
 *  - Lệnh Serial 115200: status | target <L> | nopres <L> | k <hệ số> | reset | play start|pass|fail
 */
#include <HubClient.h>
#include <Preferences.h>
#include "shower_config.h"
#include "shower_audio.h"

enum StallState : uint8_t { ST_IDLE, ST_SHOWERING, ST_PASSED, ST_FAILED };
static const char *STATE_NAME[] = {"cho", "dang_tam", "dat", "khong_dat"};

struct Stall {
  uint8_t id;
  StallPins pins;
  volatile uint32_t pulses = 0;
  uint32_t lastPulses = 0, lastRadarMs = 0, lastActivityMs = 0, lastFailMs = 0;
  bool present = false, flowing = false, startAnnounced = false;
  float flowLpm = 0, validLiters = 0, noPresLiters = 0, totalLiters = 0;
  uint16_t failCount = 0, passCount = 0;
  StallState state = ST_IDLE;
};

HubClient hub;
bool hubOk = false;
static Stall stalls[STALL_COUNT];
static Preferences prefs;
static float targetLiters = DEFAULT_TARGET_LITERS;
static float noPresLimit = DEFAULT_NOPRES_LITERS;
static float flowK = DEFAULT_FLOW_K;
static bool pushNow = false;   // gửi telemetry ngay ở vòng loop kế tiếp

static void IRAM_ATTR onFlowPulse(void *arg) {
  Stall *s = (Stall *)arg;
  s->pulses = s->pulses + 1;
}

static void setState(Stall &s, StallState st) {
  if (s.state == st) return;
  Serial.printf("[O%u] %s -> %s\n", s.id, STATE_NAME[s.state], STATE_NAME[st]);
  s.state = st;
  pushNow = true;
}

static void resetSession(Stall &s) {
  s.validLiters = s.noPresLiters = s.totalLiters = 0;
  s.failCount = 0;
  s.lastFailMs = 0;
  s.startAnnounced = false;
  setState(s, ST_IDLE);
}

static void updateStall(Stall &s, uint32_t now, float dt) {
  bool radarNow = digitalRead(s.pins.radarOut) == (RADAR_ACTIVE_HIGH ? HIGH : LOW);
  if (radarNow) s.lastRadarMs = now;
  bool present = s.lastRadarMs && (now - s.lastRadarMs < PRESENCE_HOLD_MS);
  if (present != s.present) pushNow = true;
  s.present = present;

  uint32_t p = s.pulses, dp = p - s.lastPulses;
  s.lastPulses = p;
  float hz = dp / dt;
  s.flowing = hz >= MIN_FLOW_HZ;
  s.flowLpm = s.flowing ? hz / flowK : 0;
  float liters = s.flowing ? dp / (flowK * 60.0f) : 0;
  s.totalLiters += liters;
  if (s.present || s.flowing) s.lastActivityMs = now;

  if (s.state == ST_IDLE && s.flowing) setState(s, ST_SHOWERING);

  if (s.state == ST_SHOWERING || s.state == ST_FAILED) {
    if (s.present) {
      if (s.flowing) {
        if (s.state == ST_FAILED) setState(s, ST_SHOWERING);
        if (!s.startAnnounced) { s.startAnnounced = true; audioPlay(SND_START); }
        s.validLiters += liters;
      }
      s.noPresLiters = 0;
    } else if (s.flowing) {
      s.noPresLiters += liters;
      bool firstFail = s.state != ST_FAILED && s.noPresLiters >= noPresLimit;
      bool repeat = s.state == ST_FAILED && now - s.lastFailMs >= FAIL_REPEAT_MS;
      if (firstFail || repeat) {
        if (firstFail) {
          s.failCount++;
          Serial.printf("[O%u] TAM KHONG DAT: %.2f L nuoc chay khi khong co nguoi\n", s.id, s.noPresLiters);
          if (RESET_ON_FAIL) s.validLiters = 0;
          s.startAnnounced = false;
          setState(s, ST_FAILED);
        }
        s.lastFailMs = now;
        audioPlay(SND_FAIL);
      }
    }
    if (s.state == ST_SHOWERING && s.validLiters >= targetLiters) {
      Serial.printf("[O%u] TAM DAT: %.2f / %.1f L\n", s.id, s.validLiters, targetLiters);
      s.passCount++;
      setState(s, ST_PASSED);
      audioPlay(SND_PASS);
    }
  }

  if (s.state != ST_IDLE && now - s.lastActivityMs >= SESSION_END_MS) {
    Serial.printf("[O%u] Ket thuc luot: %s, tinh duoc %.2f L / tong %.2f L, %u lan vi pham\n",
                  s.id, s.state == ST_PASSED ? "DAT" : "KHONG DAT", s.validLiters, s.totalLiters, s.failCount);
    resetSession(s);
  }
}

static float r2(float v) { return roundf(v * 100) / 100; }

// Telemetry: 1 ô => khóa phẳng (state, liters...); nhiều ô => thêm tiền tố o1_, o2_...
static void addTelemetry(JsonObject t) {
  t["target_l"] = targetLiters;
  for (auto &s : stalls) {
    String px = STALL_COUNT > 1 ? "o" + String(s.id) + "_" : "";
    t[px + "state"] = STATE_NAME[s.state];
    t[px + "present"] = s.present;
    t[px + "flow_lpm"] = r2(s.flowLpm);
    t[px + "liters"] = r2(s.validLiters);
    t[px + "progress"] = (int)min(100.0f, s.validLiters * 100 / targetLiters);
    t[px + "nopres_l"] = r2(s.noPresLiters);
    t[px + "total_l"] = r2(s.totalLiters);
    t[px + "fails"] = s.failCount;
    t[px + "passes"] = s.passCount;
  }
}

static void printStatus() {
  for (auto &s : stalls)
    Serial.printf("[O%u] %s co_nguoi=%d %.2f L/ph, tinh %.2f/%.1f L, khong nguoi %.2f L, tong %.2f L, vi pham %u\n",
                  s.id, STATE_NAME[s.state], s.present, s.flowLpm, s.validLiters, targetLiters,
                  s.noPresLiters, s.totalLiters, s.failCount);
  Serial.printf("target=%.1f L, nopres=%.2f L, K=%.2f (1 L = %.0f xung), hub=%s\n", targetLiters, noPresLimit,
                flowK, flowK * 60, !hubOk ? "chua cau hinh" : hub.connected() ? "online" : "offline");
}

static void setTarget(float v) { targetLiters = v; prefs.putFloat("target", v); pushNow = true; }

static void resetStalls(int n) {
  for (auto &s : stalls) if (!n || s.id == n) resetSession(s);
}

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
    else if (cmd == "k" && v > 0) { flowK = v; prefs.putFloat("k", v); }
    else if (cmd == "reset") resetStalls(arg.toInt());
    else if (cmd == "play") audioPlay(arg == "start" ? SND_START : arg == "pass" ? SND_PASS : SND_FAIL);
    else if (cmd != "status") Serial.println("Lenh: status | target <L> | nopres <L> | k <he so> | reset [o] | play start|pass|fail");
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
  Serial.println("\n=== He thong tam co kiem soat (ESP32 Hub demo) ===");
  prefs.begin("shower", false);
  targetLiters = prefs.getFloat("target", DEFAULT_TARGET_LITERS);
  noPresLimit = prefs.getFloat("nopres", DEFAULT_NOPRES_LITERS);
  flowK = prefs.getFloat("k", DEFAULT_FLOW_K);
  audioBegin();

  for (uint8_t i = 0; i < STALL_COUNT; i++) {
    Stall &s = stalls[i];
    s.id = i + 1;
    s.pins = STALL_PINS[i];
    pinMode(s.pins.radarOut, RADAR_ACTIVE_HIGH ? INPUT_PULLDOWN : INPUT_PULLUP);
    pinMode(s.pins.flowPulse, INPUT_PULLUP);
    attachInterruptArg(digitalPinToInterrupt(s.pins.flowPulse), onFlowPulse, &s, FALLING);
    Serial.printf("[O%u] radar GPIO%u, luu luong GPIO%u\n", s.id, s.pins.radarOut, s.pins.flowPulse);
  }

  hubOk = hub.begin("shower-control", "1.0.0");
  if (!hubOk) {
    Serial.println("[hub] Chua co cau hinh WiFi/server: chay doc lap. Nap qua trang web Hub de ket noi.");
    return;
  }
  hubLed(hub.cfg, 0, 0, 20);
  hub.interval = 2000;
  hub.onTelemetry(addTelemetry);
  hub.onCommand([](const String &cmd, JsonObject p, String &msg) {
    if (cmd == "shower_target") {
      float v = p["liters"] | 0.0f;
      if (v < 1 || v > 500) { msg = "liters 1-500"; return false; }
      setTarget(v);
      return true;
    }
    if (cmd == "shower_reset") { resetStalls(p["stall"] | 0); return true; }
    if (cmd == "rgb") { hubLed(hub.cfg, p["r"] | 0, p["g"] | 0, p["b"] | 0); return true; }
    msg = "lenh khong ho tro";
    return false;
  });
}

void loop() {
  static uint32_t lastTick = millis();
  uint32_t now = millis();
  handleSerial();
  if (now - lastTick >= TICK_MS) {
    float dt = (now - lastTick) / 1000.0f;
    lastTick = now;
    for (auto &s : stalls) updateStall(s, now, dt);
  }
  if (hubOk) {
    hub.loop();
    if (pushNow && hub.connected()) { pushNow = false; hub.sendTelemetry(); }
  }
}
