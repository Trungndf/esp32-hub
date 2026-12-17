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
 *  - Thẻ RFID (RC522 mỗi ô, SPI SCK4 MOSI5 MISO6, CS 1/2/14/3/43/0): người vào ô quẹt thẻ,
 *    loa đọc "Ô tắm số N. Đã nhận thẻ...". Chưa quẹt thẻ thì nước không được tính và loa nhắc.
 *    Hết lượt (hoặc người khác quẹt thẻ) => gửi bản ghi lượt tắm (thẻ, ô, kết quả, số giây)
 *    về Hub; mất mạng thì giữ tối đa 20 bản ghi và gửi lại khi có mạng.
 *    Ô không gắn đầu đọc vẫn chạy như cũ (không cần thẻ).
 *  - Lệnh web: shower_target {liters: số giây}, shower_reset {stall: 0 = tất cả}, rgb,
 *    shower_config {target_s, nopres_s, session_end_s, fail_repeat_s, card_repeat_s} (cài trên trang Hub,
 *    lưu vào flash, gửi lại trong telemetry "cfg").
 *  - Thông báo về Hub/app: ô chuyển KHÔNG ĐẠT (event stall_fail), hết lượt (shower_session),
 *    quẹt thẻ cửa vào khu sạch (event door). Cửa sạch ở bản demo được mô phỏng bằng lệnh
 *    Serial "cua <uid>" hoặc lệnh web shower_door {uid}: thẻ có lượt ĐẠT trong door_valid_s
 *    giây (mặc định 15 phút) và chưa dùng thì được mở, ngược lại bị từ chối.
 *  - Lệnh Serial 115200: status | target <giây> | nopres <giây> | reset [ô] | the <ô> <uid> (giả lập quẹt thẻ)
 *    | cua <uid> (giả lập quẹt thẻ cửa khu sạch)
 *    | play start|pass|fail [ô]
 */
#include <HubClient.h>
#include <Preferences.h>
#include <SPI.h>
#include <MFRC522.h>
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
  // RFID
  MFRC522 *rfid = nullptr;
  bool hasReader = false;
  String uid;                       // thẻ đang gắn với ô ("" = chưa quẹt)
  String lastUid;
  uint32_t startMs = 0, lastTapMs = 0, lastCardNeedMs = 0;
};

// Bản ghi lượt tắm chờ gửi về Hub (server trả event_ack theo sid)
struct SessionRec {
  char sid[24];
  char uid[24];
  uint8_t stall;
  const char *result;
  float waterS, targetS;
  uint16_t fails;
  uint32_t durationS, endedMs, sentMs;
};
static const int QMAX = 20;
SessionRec recQ[QMAX];
int recCount = 0;
uint32_t sessSeq = 0;
char bootId[9];

HubClient hub;
bool hubOk = false;
Preferences prefs;
MiniOled oled;
Stall stalls[STALL_COUNT];
float targetS = DEFAULT_TARGET_S, noPresLimit = DEFAULT_NOPRES_S;
// Các mốc thời gian cài được từ trang Hub (giây)
float sessionEndS = SESSION_END_MS / 1000.0f, failRepeatS = FAIL_REPEAT_MS / 1000.0f,
      cardRepeatS = CARD_NEED_REPEAT_MS / 1000.0f, doorValidS = DEFAULT_DOOR_VALID_S;

// Lượt ĐẠT gần đây theo thẻ: dùng để mở cửa vào khu sạch (mỗi lượt đạt chỉ mở cửa một lần)
struct PassRec { char uid[24]; uint32_t ms; bool used; };
static const int PASS_MAX = 32;
PassRec passes[PASS_MAX];
int passCountAll = 0;
static inline uint32_t sec2ms(float v) { return (uint32_t)(v * 1000.0f + 0.5f); }
bool pushNow = false;
uint32_t lastPassMs = 0;

static void sendFailEvent(const Stall &s);

static void setState(Stall &s, StallState st) {
  if (s.state == st) return;
  Serial.printf("[O%u] %s -> %s\n", s.id, STATE_NAME[s.state], STATE_NAME[st]);
  s.state = st;
  pushNow = true;
}

static bool needCard(const Stall &s) { return s.hasReader && !s.uid.length(); }

static void queueSession(Stall &s, uint32_t now) {
  if (!s.uid.length() && s.totalS <= 0) return;          // không có gì để ghi
  if (recCount == QMAX) { memmove(recQ, recQ + 1, sizeof(SessionRec) * (QMAX - 1)); recCount--; }
  SessionRec &r = recQ[recCount++];
  snprintf(r.sid, sizeof(r.sid), "%s-%lu", bootId, (unsigned long)++sessSeq);
  snprintf(r.uid, sizeof(r.uid), "%s", s.uid.c_str());
  r.stall = s.id;
  r.result = s.state == ST_PASSED ? "dat" : s.failCount ? "khong_dat" : "chua_dat";
  r.waterS = s.validS;
  r.targetS = targetS;
  r.fails = s.failCount;
  r.durationS = s.startMs ? (now - s.startMs) / 1000 : 0;
  r.endedMs = now;
  r.sentMs = 0;
  Serial.printf("[O%u] Ghi luot tam: the=%s ket_qua=%s %.1f/%.1f s, vi pham %u\n", s.id,
                r.uid[0] ? r.uid : "(khong the)", r.result, r.waterS, r.targetS, r.fails);
}

static void resetSession(Stall &s);

// Kết thúc lượt: ghi bản ghi, bỏ gắn thẻ, về trạng thái chờ
static void finishSession(Stall &s, uint32_t now) {
  queueSession(s, now);
  s.uid = "";
  s.startMs = 0;
  s.lastCardNeedMs = 0;
  resetSession(s);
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

  if (s.state == ST_IDLE && s.flowing) { setState(s, ST_SHOWERING); if (!s.startMs) s.startMs = now; }

  if (s.state == ST_SHOWERING || s.state == ST_FAILED) {
    if (s.present) {
      if (s.flowing) {
        if (s.state == ST_FAILED) setState(s, ST_SHOWERING);
        if (needCard(s)) {
          // có người, nước chảy nhưng chưa quẹt thẻ: không tính, nhắc quẹt thẻ
          if (!s.lastCardNeedMs || now - s.lastCardNeedMs >= sec2ms(cardRepeatS)) {
            s.lastCardNeedMs = now;
            Serial.printf("[O%u] Chua quet the: nuoc khong duoc tinh\n", s.id);
            audioPlay(SND_CARD_NEED, s.id);
          }
        } else {
          if (!s.startAnnounced) { s.startAnnounced = true; if (ANNOUNCE_START) audioPlay(SND_START, s.id); }
          s.validS += sec;
        }
      }
      s.noPresS = 0;
    } else if (s.flowing) {
      s.noPresS += sec;
      bool firstFail = s.state != ST_FAILED && s.noPresS >= noPresLimit;
      bool repeat = s.state == ST_FAILED && now - s.lastFailMs >= sec2ms(failRepeatS);
      if (firstFail || repeat) {
        if (firstFail) {
          s.failCount++;
          Serial.printf("[O%u] KHONG DAT: giu nuoc %.1f s khi khong co nguoi\n", s.id, s.noPresS);
          if (RESET_ON_FAIL) s.validS = 0;
          s.startAnnounced = false;
          setState(s, ST_FAILED);
          sendFailEvent(s);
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
      if (s.uid.length()) {   // ghi nhận lượt đạt cho thẻ, để quẹt qua cửa khu sạch
        PassRec &pr = passes[passCountAll++ % PASS_MAX];
        strlcpy(pr.uid, s.uid.c_str(), sizeof(pr.uid));
        pr.ms = now ? now : 1;
        pr.used = false;
      }
    }
  }

  if ((s.state != ST_IDLE || s.uid.length()) && now - s.lastActivityMs >= sec2ms(sessionEndS)) {
    Serial.printf("[O%u] Ket thuc luot: %s, tinh %.1f s / tong %.1f s, %u lan vi pham\n", s.id,
                  s.state == ST_PASSED ? "DAT" : "KHONG DAT", s.validS, s.totalS, s.failCount);
    finishSession(s, now);
  }
}

// ---------------------------------------------------------------- RFID ----
static void sendCardEvent(const Stall &s, const String &uid) {
  if (!hubOk || !hub.connected()) return;
  JsonDocument d;
  d["type"] = "event";
  d["kind"] = "card";
  d["stall"] = s.id;
  d["uid"] = uid;
  hub.sendJson(d);
}

// Báo Hub: ô vừa chuyển KHÔNG ĐẠT (Hub gửi thông báo lên app cho người có quyền xem site)
static void sendFailEvent(const Stall &s) {
  if (!hubOk || !hub.connected()) return;
  JsonDocument d;
  d["type"] = "event";
  d["kind"] = "stall_fail";
  d["stall"] = s.id;
  d["uid"] = s.uid;
  d["nopres_s"] = roundf(s.noPresS * 10) / 10;
  hub.sendJson(d);
}

// Quẹt thẻ ở cửa vào khu sạch (bản demo: mô phỏng bằng lệnh). Trả true nếu được mở cửa.
static bool doorTap(const String &uid, String &reason) {
  uint32_t now = millis();
  PassRec *best = nullptr;
  bool usedOnly = false;
  for (int i = 0; i < PASS_MAX && i < passCountAll; i++) {
    PassRec &pr = passes[i];
    if (strcmp(pr.uid, uid.c_str()) || now - pr.ms > (uint32_t)(doorValidS * 1000)) continue;
    if (pr.used) { usedOnly = true; continue; }
    if (!best || pr.ms > best->ms) best = &pr;
  }
  bool ok = best != nullptr;
  if (ok) best->used = true;
  else reason = usedOnly ? "Lượt tắm đạt đã được dùng để qua cửa"
                         : "Chưa có lượt tắm đạt trong " + String((int)(doorValidS / 60)) + " phút gần nhất";
  Serial.printf("[cua sach] the %s: %s\n", uid.c_str(), ok ? "MO CUA" : "TU CHOI");
  audioPlay(ok ? SND_CARD_OK : SND_FAIL, 0);
  if (hubOk && hub.connected()) {
    JsonDocument d;
    d["type"] = "event";
    d["kind"] = "door";
    d["eid"] = String(bootId) + "-d" + String(++sessSeq);
    d["door"] = "sach";
    d["uid"] = uid;
    d["allowed"] = ok;
    if (!ok) d["reason"] = reason;
    hub.sendJson(d);
  }
  return ok;
}

static void onCard(Stall &s, const String &uid, uint32_t now) {
  Serial.printf("[O%u] Quet the %s\n", s.id, uid.c_str());
  sendCardEvent(s, uid);
  if (uid == s.uid) return;                               // cùng người quẹt lại: bỏ qua
  if (s.uid.length()) finishSession(s, now);   // người khác vào ô: chốt lượt của người trước
  s.uid = uid;
  s.startMs = now;
  s.lastActivityMs = now;
  s.lastCardNeedMs = 0;
  pushNow = true;
  audioPlay(SND_CARD_OK, s.id);
}

static void rfidBegin() {
  if (!RFID_ENABLED) return;
  for (uint8_t i = 0; i < STALL_COUNT; i++) { pinMode(RFID_CS_PINS[i], OUTPUT); digitalWrite(RFID_CS_PINS[i], HIGH); }
  SPI.begin(RFID_SCK_PIN, RFID_MISO_PIN, RFID_MOSI_PIN, -1);
  pinMode(RFID_MISO_PIN, INPUT_PULLUP);   // không có đầu đọc => đọc ra 0xFF
  for (uint8_t i = 0; i < STALL_COUNT; i++) {
    Stall &s = stalls[i];
    s.rfid = new MFRC522(RFID_CS_PINS[i], MFRC522::UNUSED_PIN);
    s.rfid->PCD_Init();
    byte v = s.rfid->PCD_ReadRegister(MFRC522::VersionReg);
    s.hasReader = v != 0x00 && v != 0xFF;
    Serial.printf("[O%u] RC522 CS GPIO%u: %s (version 0x%02X)\n", s.id, RFID_CS_PINS[i],
                  s.hasReader ? "OK" : "khong co => o nay khong can the", v);
  }
}

static void rfidPoll(uint32_t now) {
  static uint32_t last = 0;
  static uint8_t idx = 0;
  if (!RFID_ENABLED || now - last < RFID_POLL_MS) return;
  last = now;
  for (uint8_t k = 0; k < STALL_COUNT; k++) {             // tìm ô kế tiếp có đầu đọc
    idx = (idx + 1) % STALL_COUNT;
    if (stalls[idx].hasReader) break;
  }
  Stall &s = stalls[idx];
  if (!s.hasReader) return;
  if (!s.rfid->PICC_IsNewCardPresent() || !s.rfid->PICC_ReadCardSerial()) return;
  String uid;
  for (byte i = 0; i < s.rfid->uid.size; i++) {
    char h[3];
    snprintf(h, sizeof(h), "%02X", s.rfid->uid.uidByte[i]);
    uid += h;
  }
  s.rfid->PICC_HaltA();
  if (uid == s.lastUid && now - s.lastTapMs < 1500) return;   // chống đọc lặp
  s.lastUid = uid;
  s.lastTapMs = now;
  onCard(s, uid, now);
}

// Gửi bản ghi lượt tắm đang chờ (gửi lại sau 5 s nếu chưa có event_ack)
static void flushSessions(uint32_t now) {
  if (!hubOk || !hub.connected() || !recCount) return;
  SessionRec &r = recQ[0];
  if (r.sentMs && now - r.sentMs < 5000) return;
  JsonDocument d;
  d["type"] = "event";
  d["kind"] = "shower_session";
  d["sid"] = r.sid;
  d["stall"] = r.stall;
  d["uid"] = r.uid;
  d["result"] = r.result;
  d["water_s"] = roundf(r.waterS * 10) / 10;
  d["target_s"] = r.targetS;
  d["fails"] = r.fails;
  d["duration_s"] = r.durationS;
  d["ended_ago_s"] = (now - r.endedMs) / 1000;
  if (hub.sendJson(d)) r.sentMs = now ? now : 1;
}

static void onHubMessage(const String &type, JsonDocument &d) {
  if (type != "event_ack") return;
  const char *sid = d["sid"] | "";
  for (int i = 0; i < recCount; i++)
    if (!strcmp(recQ[i].sid, sid)) {
      memmove(recQ + i, recQ + i + 1, sizeof(SessionRec) * (recCount - i - 1));
      recCount--;
      break;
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
    else if (needCard(s) && s.present) strcpy(v, blink ? "THE?" : "");
    else snprintf(v, sizeof(v), "%4.1f", s.validS);
    snprintf(b, sizeof(b), "%u%c%c%c%s", s.id, s.present ? '*' : ' ', s.flowing ? '~' : ' ',
             s.uid.length() ? '#' : ' ', v);
    oled.text((i & 1) ? 66 : 0, 8 + (i / 2) * 8, b);
  }
  if (STALL_COUNT > 1) for (int y = 8; y < 32; y += 2) oled.pixel(62, y);
  oled.show();
}

static float r1(float v) { return roundf(v * 10) / 10; }

// Telemetry: o1_state, o1_present, o1_flowing, o1_water_s, o1_fails, o1_passes ... o6_*
static void addTelemetry(JsonObject t) {
  t["target_s"] = targetS;
  JsonObject c = t["cfg"].to<JsonObject>();   // trang Hub đọc để hiện giá trị đang dùng
  c["target_s"] = r1(targetS);
  c["nopres_s"] = r1(noPresLimit);
  c["session_end_s"] = r1(sessionEndS);
  c["fail_repeat_s"] = r1(failRepeatS);
  c["card_repeat_s"] = r1(cardRepeatS);
  c["door_valid_s"] = r1(doorValidS);
  for (auto &s : stalls) {
    String px = "o" + String(s.id) + "_";
    t[px + "state"] = STATE_NAME[s.state];
    t[px + "present"] = s.present;
    t[px + "flowing"] = s.flowing;
    t[px + "water_s"] = r1(s.validS);
    t[px + "fails"] = s.failCount;
    t[px + "passes"] = s.passCount;
    if (s.hasReader) t[px + "card"] = s.uid;
  }
  if (recCount) t["queued_sessions"] = recCount;
}

static void printStatus() {
  for (auto &s : stalls)
    Serial.printf("[O%u] %-9s nguoi=%d nuoc=%d tinh %.1f/%.1f s, khong nguoi %.1f s, dat %u, vi pham %u, the=%s%s\n",
                  s.id, STATE_NAME[s.state], s.present, s.flowing, s.validS, targetS, s.noPresS, s.passCount,
                  s.failCount, s.uid.length() ? s.uid.c_str() : "-", s.hasReader ? "" : " (khong dau doc)");
  Serial.printf("target=%.1f s, nopres=%.1f s, ket thuc luot=%.0f s, nhac lai=%.0f/%.0f s\n", targetS, noPresLimit,
                sessionEndS, failRepeatS, cardRepeatS);
  Serial.printf("hub=%s, luot cho gui=%d\n",
                !hubOk ? "chua cau hinh" : hub.connected() ? "online" : "offline", recCount);
}

static void setTarget(float v) { targetS = v; prefs.putFloat("target", v); pushNow = true; }

// Đặt một mốc thời gian, kiểm tra giới hạn, lưu flash. Trả false nếu ngoài giới hạn.
struct CfgItem { const char *key, *pref; float *var, lo, hi; };
static const CfgItem CFG_ITEMS[] = {
  {"target_s", "target", &targetS, 1, 500},
  {"nopres_s", "nopres", &noPresLimit, 0.5f, 60},
  {"session_end_s", "sessend", &sessionEndS, 5, 600},
  {"fail_repeat_s", "failrep", &failRepeatS, 3, 120},
  {"card_repeat_s", "cardrep", &cardRepeatS, 3, 120},
  {"door_valid_s", "doorvalid", &doorValidS, 60, 7200},
};
static bool applyConfig(JsonObject p, String &msg) {
  for (auto &it : CFG_ITEMS) {          // kiểm tra hết trước, sai một mục thì không đổi gì
    if (p[it.key].isNull()) continue;
    float v = p[it.key] | -1.0f;
    if (v < it.lo || v > it.hi) { msg = String(it.key) + ": " + String(it.lo, 1) + "-" + String(it.hi, 0) + " giay"; return false; }
  }
  for (auto &it : CFG_ITEMS) {
    if (p[it.key].isNull()) continue;
    *it.var = p[it.key].as<float>();
    prefs.putFloat(it.pref, *it.var);
  }
  pushNow = true;
  return true;
}
static void resetStalls(int n) { for (auto &s : stalls) if (!n || s.id == n) finishSession(s, millis()); }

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
    else if (cmd == "the") {   // giả lập quẹt thẻ: the <ô> <uid hex>
      int sp2 = arg.indexOf(' ');
      int n = sp2 > 0 ? arg.substring(0, sp2).toInt() : 0;
      String uid = sp2 > 0 ? arg.substring(sp2 + 1) : "";
      uid.trim();
      uid.toUpperCase();
      if (n >= 1 && n <= STALL_COUNT && uid.length() >= 4 && uid.length() <= 20) onCard(stalls[n - 1], uid, millis());
      else Serial.println("Dung: the <o 1-6> <uid hex>, vd: the 2 04A1B2C3");
    }
    else if (cmd == "cua") {   // giả lập quẹt thẻ cửa khu sạch: cua <uid hex>
      String uid = arg; uid.toUpperCase();
      String why;
      if (uid.length() >= 4 && uid.length() <= 20) doorTap(uid, why);
      else Serial.println("Dung: cua <uid hex>, vd: cua 04A1B2C3");
    }
    else if (cmd == "play") {
      int sp2 = arg.indexOf(' ');
      String what = sp2 > 0 ? arg.substring(0, sp2) : arg;
      uint8_t st = sp2 > 0 ? arg.substring(sp2 + 1).toInt() : 0;
      audioPlay(what == "start" ? SND_START : what == "pass" ? SND_PASS : SND_FAIL, st);
    }
    else if (cmd != "status") Serial.println("Lenh: status | target <giay> | nopres <giay> | reset [o] | the <o> <uid> | cua <uid> | play start|pass|fail [o]");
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
  sessionEndS = prefs.getFloat("sessend", sessionEndS);
  failRepeatS = prefs.getFloat("failrep", failRepeatS);
  cardRepeatS = prefs.getFloat("cardrep", cardRepeatS);
  doorValidS = prefs.getFloat("doorvalid", doorValidS);
  for (uint8_t i = 0; i < STALL_COUNT; i++) {
    Stall &s = stalls[i];
    s.id = i + 1;
    s.radar.begin(STALL_PINS[i].radarBtn);
    s.flow.begin(STALL_PINS[i].flowBtn);
    Serial.printf("[O%u] cong tac radar GPIO%u (%s), cong tac nuoc GPIO%u\n", s.id, STALL_PINS[i].radarBtn,
                  RADAR_BTN_TOGGLE ? "nhan doi trang thai" : "nhan giu = co nguoi", STALL_PINS[i].flowBtn);
  }
  snprintf(bootId, sizeof(bootId), "%08lx", (unsigned long)esp_random());
  rfidBegin();
  audioBegin();
  Serial.printf("[oled] %s\n", oled.begin(OLED_SDA_PIN, OLED_SCL_PIN, OLED_ADDR) ? "OK" : "khong tim thay (kiem tra SDA/SCL)");

  hubOk = hub.begin("shower-button", "3.2.0");
  if (!hubOk) {
    Serial.println("[hub] Chua co cau hinh WiFi/server: chay doc lap.");
  } else {
    hub.interval = 2000;
    hub.onTelemetry(addTelemetry);
    hub.onMessage(onHubMessage);
    hub.onCommand([](const String &cmd, JsonObject p, String &msg) {
      if (cmd == "shower_target") {
        float v = p["liters"] | 0.0f;   // bản công tắc: đơn vị là giây
        if (v < 1 || v > 500) { msg = "1-500 giay"; return false; }
        setTarget(v);
        return true;
      }
      if (cmd == "shower_config") return applyConfig(p, msg);
      if (cmd == "shower_door") {
        String uid = p["uid"] | "";
        uid.toUpperCase();
        if (uid.length() < 4 || uid.length() > 20) { msg = "uid khong hop le"; return false; }
        String why;
        bool ok = doorTap(uid, why);
        msg = ok ? "Mo cua" : "Tu choi";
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
  rfidPoll(now);
  updateLed(now);
  updateOled(now);
  if (hubOk) {
    hub.loop();
    if (pushNow && hub.connected()) { pushNow = false; hub.sendTelemetry(); }
    flushSessions(now);
  }
}
