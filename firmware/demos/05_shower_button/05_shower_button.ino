/*
 * Demo 5 - Hệ thống tắm có kiểm soát, bản mô phỏng bằng NÚT ẤN (ESP32-S3)
 *  - Nút radar (GPIO39): nhấn để đổi trạng thái Có người / Không có người.
 *  - Nút lưu lượng (GPIO40): giữ nút = nước đang chảy, thời gian giữ (giây) = lượng nước.
 *  - Loa MAX98357A: BCLK 15, LRC 16, DIN 7. OLED 0.91" SSD1306: SDA 41, SCL 42.
 *  - Chỉ tính thời gian giữ khi đang "có người". Giữ nút khi không có người quá
 *    ngưỡng => loa báo "Tắm không đạt, vui lòng tắm lại" và xóa số giây đã tính.
 *  - Đủ số giây cài đặt => loa báo "Tắm đạt".
 *  - LED RGB onboard: xanh lá = có người, xanh dương = nước chảy, trắng nhạt = chờ,
 *    đỏ = không đạt, tím = đạt.
 *  - Lệnh web: shower_target {liters: số giây}, shower_reset, rgb. Chạy độc lập khi mất WiFi.
 *  - Lệnh Serial 115200: status | target <giây> | nopres <giây> | reset | play start|pass|fail
 */
#include <HubClient.h>
#include <Preferences.h>
#include "shower_config.h"
#include "shower_audio.h"
#include "oled.h"

enum StallState : uint8_t { ST_IDLE, ST_SHOWERING, ST_PASSED, ST_FAILED };
static const char *STATE_NAME[] = {"cho", "dang_tam", "dat", "khong_dat"};

struct Button {
  uint8_t pin;
  bool stable = false, last = false;   // true = đang nhấn
  uint32_t changedMs = 0;
  bool pressedEdge = false;   // chốt cạnh nhấn, tick() xử lý rồi xóa
  explicit Button(uint8_t p) : pin(p) {}
  void begin() { pinMode(pin, INPUT_PULLUP); }
  void update(uint32_t now) {
    bool raw = digitalRead(pin) == LOW;
    if (raw != last) { last = raw; changedMs = now; }
    if (raw != stable && now - changedMs >= BTN_DEBOUNCE_MS) {
      stable = raw;
      if (stable) pressedEdge = true;
    }
  }
};

HubClient hub;
bool hubOk = false;
Preferences prefs;
MiniOled oled;
Button btnRadar(BTN_RADAR_PIN), btnFlow(BTN_FLOW_PIN);

float targetS = DEFAULT_TARGET_S, noPresLimit = DEFAULT_NOPRES_S;
StallState state = ST_IDLE;
bool present = false, flowing = false, startAnnounced = false, pushNow = false;
float validS = 0, noPresS = 0, totalS = 0;
uint16_t failCount = 0, passCount = 0;
uint32_t lastActivityMs = 0, lastFailMs = 0;

static void setState(StallState st) {
  if (state == st) return;
  Serial.printf("[tam] %s -> %s\n", STATE_NAME[state], STATE_NAME[st]);
  state = st;
  pushNow = true;
}

static void resetSession() {
  validS = noPresS = totalS = 0;
  failCount = 0;
  lastFailMs = 0;
  startAnnounced = false;
  setState(ST_IDLE);
}

static void updateLed() {
  static uint32_t key = 0xFFFFFFFF;
  uint8_t r = 4, g = 4, b = 4;                       // chờ: trắng nhạt
  if (state == ST_FAILED) { r = 40; g = 0; b = 0; }
  else if (state == ST_PASSED) { r = 25; g = 0; b = 30; }
  else if (flowing && present) { r = 0; g = 10; b = 40; }
  else if (flowing) { r = 40; g = 15; b = 0; }       // nước chảy khi không người: cam
  else if (present) { r = 0; g = 30; b = 0; }
  uint32_t k = (r << 16) | (g << 8) | b;
  if (k != key) { key = k; hubLed(hub.cfg, r, g, b); }
}

static void tick(uint32_t now, float dt) {
  // Nút radar
  if (RADAR_BTN_TOGGLE) {
    if (btnRadar.pressedEdge) {
      btnRadar.pressedEdge = false;
      present = !present;
      pushNow = true;
      Serial.printf("[radar] %s\n", present ? "CO NGUOI" : "KHONG CO NGUOI");
    }
  } else if (btnRadar.stable != present) {
    present = btnRadar.stable; pushNow = true;
  }
  // Nút lưu lượng
  if (btnFlow.stable != flowing) {
    flowing = btnFlow.stable; pushNow = true;
    Serial.printf("[nuoc] %s\n", flowing ? "BAT DAU CHAY" : "DUNG");
  }
  float sec = flowing ? dt : 0;
  totalS += sec;
  if (present || flowing) lastActivityMs = now;

  if (state == ST_IDLE && flowing) setState(ST_SHOWERING);

  if (state == ST_SHOWERING || state == ST_FAILED) {
    if (present) {
      if (flowing) {
        if (state == ST_FAILED) setState(ST_SHOWERING);
        if (!startAnnounced) { startAnnounced = true; audioPlay(SND_START); }
        validS += sec;
      }
      noPresS = 0;
    } else if (flowing) {
      noPresS += sec;
      bool firstFail = state != ST_FAILED && noPresS >= noPresLimit;
      bool repeat = state == ST_FAILED && now - lastFailMs >= FAIL_REPEAT_MS;
      if (firstFail || repeat) {
        if (firstFail) {
          failCount++;
          Serial.printf("[tam] KHONG DAT: giu nut nuoc %.1f s khi khong co nguoi\n", noPresS);
          if (RESET_ON_FAIL) validS = 0;
          startAnnounced = false;
          setState(ST_FAILED);
        }
        lastFailMs = now;
        audioPlay(SND_FAIL);
      }
    }
    if (state == ST_SHOWERING && validS >= targetS) {
      Serial.printf("[tam] DAT: %.1f / %.1f s\n", validS, targetS);
      passCount++;
      setState(ST_PASSED);
      audioPlay(SND_PASS);
    }
  }

  if (state != ST_IDLE && now - lastActivityMs >= SESSION_END_MS) {
    Serial.printf("[tam] Ket thuc luot: %s, tinh %.1f s / tong %.1f s, %u lan vi pham\n",
                  state == ST_PASSED ? "DAT" : "KHONG DAT", validS, totalS, failCount);
    resetSession();
  }
}

static float r1(float v) { return roundf(v * 10) / 10; }

// Màn hình 128x32: dòng 1 trạng thái + WiFi, dòng 2 số giây (chữ to), dòng 4 người / nước
static void updateOled(uint32_t now) {
  static uint32_t last = 0;
  if (!oled.ok() || now - last < 200) return;
  last = now;
  static const char *ST[] = {"CHO", "DANG TAM", "DAT !", "KHONG DAT"};
  char b[24];
  oled.clear();
  bool blink = (now / 400) & 1;
  if (state != ST_FAILED || blink) oled.text(0, 0, ST[state]);
  const char *net = !hubOk ? "" : hub.connected() ? "HUB" : "...";
  oled.text(128 - 6 * strlen(net), 0, net);
  snprintf(b, sizeof(b), "%.1f/%.0fs", validS, targetS);
  oled.text(0, 9, b, 2);
  int pct = (int)min(100.0f, validS * 100 / targetS);
  oled.rect(100, 10, 28, 12);
  oled.fillRect(102, 12, 24 * pct / 100, 8);
  snprintf(b, sizeof(b), "NGUOI:%s NUOC:%s", present ? "CO" : "KHONG", flowing ? "CHAY" : "DUNG");
  oled.text(0, 25, b);
  oled.show();
}

static void addTelemetry(JsonObject t) {
  t["state"] = STATE_NAME[state];
  t["present"] = present;
  t["flowing"] = flowing;
  t["water_s"] = r1(validS);
  t["target_s"] = targetS;
  t["progress"] = (int)min(100.0f, validS * 100 / targetS);
  t["nopres_s"] = r1(noPresS);
  t["total_s"] = r1(totalS);
  t["fails"] = failCount;
  t["passes"] = passCount;
}

static void printStatus() {
  Serial.printf("[tam] %s, co_nguoi=%d, nuoc_chay=%d, tinh %.1f/%.1f s, khong nguoi %.1f s, tong %.1f s, vi pham %u\n",
                STATE_NAME[state], present, flowing, validS, targetS, noPresS, totalS, failCount);
  Serial.printf("target=%.1f s, nopres=%.1f s, hub=%s\n", targetS, noPresLimit,
                !hubOk ? "chua cau hinh" : hub.connected() ? "online" : "offline");
}

static void setTarget(float v) { targetS = v; prefs.putFloat("target", v); pushNow = true; }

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
    else if (cmd == "reset") resetSession();
    else if (cmd == "play") audioPlay(arg == "start" ? SND_START : arg == "pass" ? SND_PASS : SND_FAIL);
    else if (cmd != "status") Serial.println("Lenh: status | target <giay> | nopres <giay> | reset | play start|pass|fail");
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
  Serial.println("\n=== He thong tam - ban demo nut an (ESP32 Hub) ===");
  prefs.begin("showerbtn", false);
  targetS = prefs.getFloat("target", DEFAULT_TARGET_S);
  noPresLimit = prefs.getFloat("nopres", DEFAULT_NOPRES_S);
  btnRadar.begin();
  btnFlow.begin();
  audioBegin();
  Serial.printf("[oled] %s\n", oled.begin(OLED_SDA_PIN, OLED_SCL_PIN, OLED_ADDR) ? "OK" : "khong tim thay (kiem tra SDA/SCL)");
  Serial.printf("Nut radar GPIO%u (%s), nut nuoc GPIO%u (giu = nuoc chay)\n", BTN_RADAR_PIN,
                RADAR_BTN_TOGGLE ? "nhan de doi trang thai" : "giu = co nguoi", BTN_FLOW_PIN);

  hubOk = hub.begin("shower-button", "1.1.0");
  if (!hubOk) {
    Serial.println("[hub] Chua co cau hinh WiFi/server: chay doc lap.");
  } else {
    hub.interval = 2000;
    hub.onTelemetry(addTelemetry);
    hub.onCommand([](const String &cmd, JsonObject p, String &msg) {
      if (cmd == "shower_target") {
        float v = p["liters"] | 0.0f;   // bản nút ấn: đơn vị là giây
        if (v < 1 || v > 500) { msg = "1-500 giay"; return false; }
        setTarget(v);
        return true;
      }
      if (cmd == "shower_reset") { resetSession(); return true; }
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
  btnRadar.update(now);
  btnFlow.update(now);
  if (now - lastTick >= TICK_MS) {
    float dt = (now - lastTick) / 1000.0f;
    lastTick = now;
    tick(now, dt);
  }
  updateLed();
  updateOled(now);
  if (hubOk) {
    hub.loop();
    if (pushNow && hub.connected()) { pushNow = false; hub.sendTelemetry(); }
  }
}
