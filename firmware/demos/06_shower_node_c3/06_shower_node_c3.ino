/*
 * Demo 6 - Node ESP32-C3 của hệ thống tắm có kiểm soát (ô tắm hoặc trạm phun xà phòng)
 *
 * Node KHÔNG nối WiFi/Hub: nó liên lạc với bộ trung tâm ESP32-S3 của phòng (demo 07) qua ESP-NOW,
 * mọi gói có mã xác thực HMAC theo khóa phòng. S3 đọc loa, giữ danh sách xà phòng/lượt đạt,
 * điều khiển cửa khu sạch và chuyển dữ liệu lên Hub.
 *
 * Vai trò "o" (ô tắm):
 *  - Người vào ô quẹt thẻ -> node hỏi S3: thẻ đã phun xà phòng trong thời hạn chưa?
 *    + Rồi (hoặc S3 đang miễn kiểm tra xà phòng) -> nhận thẻ, mở van, bắt đầu tính nước.
 *    + Chưa -> không nhận thẻ, van đóng, loa trung tâm đọc "quay lại trạm phun xà phòng".
 *    + Không liên lạc được S3 -> vẫn nhận thẻ (cài được), lượt tắm ghi "không rõ xà phòng".
 *  - Chỉ tính nước (YF-S201, Q = F/7,5 L/phút) khi radar báo có người và đã nhận thẻ.
 *    Xả nước khi không có người quá nopres_s giây => KHÔNG ĐẠT, loa đọc "tắm chưa đạt, yêu cầu tắm lại".
 *  - Đủ target_l lít => ĐẠT (S3 ghi nhận để mở cửa khu sạch). Hết lượt => gửi bản ghi lượt tắm.
 * Vai trò "xaphong" (trạm phun xà phòng):
 *  - Quẹt thẻ -> loa mời đứng vào vị trí -> có người thì bật bơm + van phun spray_s giây
 *    (rời vị trí thì tạm dừng). Phun đủ soap_min_s giây => S3 ghi nhận "đã phun" cho thẻ.
 *  - Phao báo mức bình: sắp hết => không phun (bảo vệ bơm), báo Hub/app.
 *
 * Cài đặt qua Serial 115200 (gõ "help"): vaitro o|xaphong, so <1-30>, phong <1-255>, nhom <1|2>,
 * khoa <chuỗi 8-63 ký tự>, radar 1|0, xung <xung/lít>, muc 1|0, khoidong.
 * Radar RD-03 nối đủ chân (OT1 + TX/RX): rd (xem), rdxa <0-15>, rdgan <0-15>, rdnhay <1-10>, rdgiu <giây>,
 * rdhieuchinh (tự tính ngưỡng khi ô trống, nên xả nước để radar học cả nhiễu tia nước), rdgoc (ngưỡng gốc).
 * Mọi mục radar cũng cài được trên Hub (khung "Cài node C3").
 *
 * Giả lập khi chưa có cảm biến: the <uid>, gia nguoi 1|0, gia nuoc <L/phút>, gia muc 1|0, gia tat.
 */
#include <Preferences.h>
#include <SPI.h>
#include <MFRC522.h>
#include <ShowerLink.h>
#include "node_config.h"
#include "rd03.h"

#define FW_VERSION "1.2.0"
using namespace sl;

// ------------------------------------------------------------------ cấu hình ----
Preferences prefs;
struct NodeSetup {
  uint8_t role = ROLE_STALL, id = 1, room = 1, group = 1;
  String key = "doi-khoa-phong-nay";
  bool radarHigh = true, levelLowWhenLow = true;
  float pulsesPerL = DEF_PULSES_PER_L;
  uint8_t channel = 1;
} su;
Cfg cfg = {0, DEF_VALVE_MODE, DEF_OFFLINE_ACCEPT, 0,
           (uint16_t)(DEF_TARGET_L * 10), (uint16_t)(DEF_NOPRES_S * 10), DEF_SESSION_END_S, DEF_FAIL_REPEAT_S,
           DEF_CARD_REPEAT_S, (uint16_t)(DEF_SPRAY_S * 10), (uint16_t)(DEF_SOAP_MIN_S * 10), DEF_SOAP_ARM_S};
uint8_t key[32];
bool defaultKey = false;

static bool isStall() { return su.role == ROLE_STALL; }
extern bool statusDirty;   // khai báo trước (định nghĩa ở dưới)

// ------------------------------------------------------------------ radar RD-03 qua UART ----
Rd03 rd;
struct RadarState {
  bool ok = false, calibrated = false, calErr = false, haveTh = false, haveFac = false;   // haveTh: đã đọc được ngưỡng gốc
  uint8_t wantMin = 0xFF, wantMax = 0xFF, wantDelay = 0xFF, sens = 5;   // 0xFF = giữ cài đặt của radar
  uint8_t curMin = 0, curMax = 0; uint16_t curDelay = 0;
  int8_t cal = -1;                       // -1: không hiệu chỉnh; 0-100: đang hiệu chỉnh
  uint32_t calT0 = 0, calPoll = 0;
  uint32_t base[32], fac[32];            // ngưỡng đang làm gốc (sau hiệu chỉnh) và ngưỡng xuất xưởng
} rds;

// Độ nhạy 1-10: mỗi nấc đổi ngưỡng 1,5 dB (5 = ngưỡng gốc, 10 = nhạy nhất, 1 = kém nhạy nhất)
static uint32_t rdScale(uint32_t v, uint8_t sens) {
  double f = pow(10.0, (5 - (int)sens) * 0.15);
  double x = v * f;
  return x > 4294967295.0 ? 0xFFFFFFFFu : x < 1 ? 1 : (uint32_t)x;
}

static bool rdReadBack() {
  uint32_t v;
  bool ok = rd.readParam(0x0000, v); if (ok) rds.curMin = v;
  ok = rd.readParam(0x0001, v) && ok; if (ok) rds.curMax = v;
  if (rd.readParam(0x0004, v)) rds.curDelay = v;
  return ok;
}

static bool rdReadThresholds(uint32_t *out) {
  for (uint8_t i = 0; i < 32; i++) if (!rd.readParam((i < 16 ? 0x0010 : 0x0020) + (i % 16), out[i])) return false;
  return true;
}

// Ghi tham số xuống radar (đang ở chế độ cấu hình). force: luôn ghi ngưỡng (vd vừa trả về ngưỡng gốc)
static bool rdApplyLocked(bool force) {
  bool ok = true;
  if (rds.wantMin != 0xFF) ok &= rd.writeParam(0x0000, rds.wantMin);
  if (rds.wantMax != 0xFF) ok &= rd.writeParam(0x0001, rds.wantMax);
  if (rds.wantDelay != 0xFF) ok &= rd.writeParam(0x0004, rds.wantDelay);
  if (rds.haveTh && (force || rds.sens != 5 || rds.calibrated))
    for (uint8_t i = 0; i < 32 && ok; i++) ok &= rd.writeParam((i < 16 ? 0x0010 : 0x0020) + (i % 16), rdScale(rds.base[i], rds.sens));
  rdReadBack();
  return ok;
}

static void rdSavePrefs() {
  prefs.putUChar("rdmin", rds.wantMin); prefs.putUChar("rdmax", rds.wantMax);
  prefs.putUChar("rddelay", rds.wantDelay); prefs.putUChar("rdsens", rds.sens);
  prefs.putBool("rdcal", rds.calibrated);
  prefs.putBytes("rdbase", rds.base, sizeof(rds.base));
}

static bool rdApply(bool force = false) {
  if (!rds.ok || rds.cal >= 0) return false;
  bool ok = rd.enterCfg() && rdApplyLocked(force);
  rd.exitCfg();
  Serial.printf("[radar] cai dat %s: cong %u-%u (%.1f-%.1f m), do nhay %u, giu %u s\n", ok ? "OK" : "LOI", rds.curMin, rds.curMax,
                rds.curMin * Rd03::GATE_M, (rds.curMax + 1) * Rd03::GATE_M, rds.sens, rds.curDelay);
  statusDirty = true;
  return ok;
}

static void rdBegin() {
  rds.wantMin = prefs.getUChar("rdmin", 0xFF); rds.wantMax = prefs.getUChar("rdmax", 0xFF);
  rds.wantDelay = prefs.getUChar("rddelay", 0xFF); rds.sens = prefs.getUChar("rdsens", 5);
  rds.calibrated = prefs.getBool("rdcal", false);
  rd.begin(Serial1, PIN_RD_RX, isStall() ? PIN_RD_TX_O : PIN_RD_TX_XP);
  delay(200);
  rds.ok = rd.enterCfg() || rd.enterCfg();
  if (!rds.ok) { Serial.println("[radar] RD-03 khong tra loi qua UART (chi dung chan OT1). Kiem tra TX/RX."); return; }
  bool haveFac = prefs.getBytesLength("rdfac") == sizeof(rds.fac);
  if (haveFac) prefs.getBytes("rdfac", rds.fac, sizeof(rds.fac));
  else if (rdReadThresholds(rds.fac)) { prefs.putBytes("rdfac", rds.fac, sizeof(rds.fac)); haveFac = true; }
  if (prefs.getBytesLength("rdbase") == sizeof(rds.base)) prefs.getBytes("rdbase", rds.base, sizeof(rds.base));
  else memcpy(rds.base, rds.fac, sizeof(rds.base));
  rds.haveTh = rds.haveFac = haveFac;
  if (!haveFac) { rds.calibrated = false; rds.sens = 5; Serial.println("[radar] khong doc duoc nguong, bo qua do nhay"); }
  bool ok = rdApplyLocked(false);
  rd.exitCfg();
  Serial.printf("[radar] RD-03 UART OK%s: cong %u-%u (%.1f-%.1f m), do nhay %u%s, giu %u s\n", ok ? "" : " (ghi loi)", rds.curMin, rds.curMax,
                rds.curMin * Rd03::GATE_M, (rds.curMax + 1) * Rd03::GATE_M, rds.sens, rds.calibrated ? " (da hieu chinh)" : "", rds.curDelay);
}

static void rdStartCalib() {
  if (!rds.ok || rds.cal >= 0) return;
  rds.calErr = false;
  if (rd.enterCfg() && rd.autoThreshold(RD_CAL_TRIG_X10, RD_CAL_HOLD_X10)) {
    rds.cal = 0; rds.calT0 = rds.calPoll = millis();
    Serial.println("[radar] bat dau hieu chinh: de o TRONG, nen xa nuoc nhu khi tam de radar hoc nhieu tia nuoc");
  } else { rd.exitCfg(); rds.calErr = true; Serial.println("[radar] khong bat dau duoc hieu chinh"); }
  statusDirty = true;
}

static void rdLoop(uint32_t now) {
  if (!rds.ok) return;
  if (rds.cal < 0) { rd.poll(now); return; }
  if (now - rds.calPoll < 1000) return;
  rds.calPoll = now;
  int p = rd.autoProgress();
  if (p >= 0) rds.cal = min(p, 100);
  if (p >= 100) {
    uint32_t t[32];
    if (rdReadThresholds(t)) {
      memcpy(rds.base, t, sizeof(t)); rds.calibrated = true; rds.sens = 5; rds.haveTh = true;
      rdReadBack(); rdSavePrefs();
      Serial.println("[radar] hieu chinh xong, nguong moi lam goc (do nhay 5)");
    } else { rds.calErr = true; Serial.println("[radar] hieu chinh xong nhung doc nguong loi"); }
    rd.exitCfg(); rds.cal = -1;
  } else if ((p < 0 && now - rds.calT0 > 5000) || now - rds.calT0 > RD_CAL_TIMEOUT_MS) {
    rd.exitCfg(); rds.cal = -1; rds.calErr = true;
    Serial.println("[radar] hieu chinh LOI / qua thoi gian");
  }
  statusDirty = true;
}

static void rdFactory() {
  if (!rds.haveFac) { Serial.println("[radar] chua co nguong xuat xuong da luu, khong tra ve duoc"); return; }
  memcpy(rds.base, rds.fac, sizeof(rds.base)); rds.haveTh = true;
  rds.calibrated = false; rds.sens = 5;
  rdApply(true); rdSavePrefs();
}

// ------------------------------------------------------------------ liên kết ----
struct Link {
  bool linked = false;
  uint8_t gwMac[6] = {0};
  uint32_t nonce = 0, txSeq = 0, lastGwSeq = 0, helloRnd = 0, lastRxMs = 0, lastHelloMs = 0, heardGwMs = 0;
  uint8_t scanCh = 1, tries = 0;
  uint8_t gwFlags = 0;
} lk;

uint8_t pkt[MAX_PKT];

static size_t build(uint8_t type, const void *pl, uint16_t len) {
  Hdr *h = (Hdr *)pkt;
  h->magic = MAGIC; h->ver = VER; h->type = type; h->role = su.role; h->room = su.room; h->node = su.id;
  h->len = len;
  h->nonce = type == M_HELLO ? 0 : lk.nonce;
  h->seq = ++lk.txSeq;
  memcpy(pkt + sizeof(Hdr), pl, len);
  return seal(pkt, key);
}

static void sendHello() {
  Hello h = {};
  lk.helloRnd = esp_random();
  h.rnd = lk.helloRnd;
  h.group = su.group;
  strlcpy(h.fw, FW_VERSION, sizeof(h.fw));
  size_t n = build(M_HELLO, &h, sizeof(h));
  send(BCAST, pkt, n);
}

static bool sendToGw(uint8_t type, const void *pl, uint16_t len) {
  if (!lk.linked) return false;
  size_t n = build(type, pl, len);
  return send(lk.gwMac, pkt, n);
}

// ------------------------------------------------------------ hàng đợi sự kiện ----
struct QEvt { Evt e; uint32_t createdMs, lastTxMs, ttlMs; uint8_t tries; };
static const int QCAP = 24;
QEvt q[QCAP];
int qn = 0;
uint16_t eidSeq = 0;

static Evt newEvt(uint8_t kind) {
  Evt e = {};
  e.eid = ++eidSeq ? eidSeq : ++eidSeq;   // eid 0 dành cho trả lời trạng thái
  e.kind = kind;
  return e;
}

// ttlMs = 0: giữ tới khi S3 xác nhận (bản ghi quan trọng). front = true: gửi trước (quẹt thẻ cần trả lời ngay)
static void enqueue(const Evt &e, uint32_t ttlMs, bool front = false) {
  if (qn == QCAP) {   // đầy: bỏ mục cũ nhất có hạn, nếu không có thì bỏ mục cũ nhất
    int drop = 0;
    for (int i = 0; i < qn; i++) if (q[i].ttlMs) { drop = i; break; }
    memmove(q + drop, q + drop + 1, sizeof(QEvt) * (qn - drop - 1));
    qn--;
  }
  QEvt x = {e, millis(), 0, ttlMs, 0};
  if (front) { memmove(q + 1, q, sizeof(QEvt) * qn); q[0] = x; }
  else q[qn] = x;
  qn++;
}

static void dropAt(int i) { memmove(q + i, q + i + 1, sizeof(QEvt) * (qn - i - 1)); qn--; }

static void onCardResult(uint16_t eid, bool answered, uint8_t result);

static void pumpQueue(uint32_t now) {
  for (int i = 0; i < qn;) {   // bỏ mục quá hạn
    if (q[i].ttlMs && now - q[i].createdMs > q[i].ttlMs) {
      if (q[i].e.kind == EV_CARD) { uint16_t eid = q[i].e.eid; dropAt(i); onCardResult(eid, false, 0); continue; }
      dropAt(i);
      continue;
    }
    i++;
  }
  if (!qn || !lk.linked) return;
  QEvt &h = q[0];
  uint32_t gap = h.e.kind == EV_CARD ? 200 : h.tries < 3 ? 400 : h.tries < 8 ? 1500 : 5000;   // quẹt thẻ: thử dồn dập trong 2 s
  if (h.tries && now - h.lastTxMs < gap) return;
  h.e.age_s = (now - h.createdMs) / 1000;
  if (sendToGw(M_EVT, &h.e, sizeof(Evt))) { h.lastTxMs = now; if (h.tries < 255) h.tries++; }
}

// --------------------------------------------------------------- cảm biến ----
MFRC522 rfid(PIN_RC_SS, PIN_RC_RST);
bool hasReader = false;
volatile uint32_t flowPulses = 0;
void IRAM_ATTR onFlowPulse() { flowPulses = flowPulses + 1; }
int simPresent = -1, simLevel = -1;
float simLpm = -1;
float simPulseAcc = 0;
uint32_t lastPresentRawMs = 0;

static bool readPresence(uint32_t now) {
  bool raw = simPresent >= 0 ? simPresent : (digitalRead(PIN_RADAR) == (su.radarHigh ? HIGH : LOW));
  if (raw) lastPresentRawMs = now;
  return raw || (lastPresentRawMs && now - lastPresentRawMs < PRESENCE_HOLD_MS);
}

static void ledSet(bool on) { digitalWrite(PIN_LED, (on ^ LED_ACTIVE_LOW) ? HIGH : LOW); }

// ------------------------------------------------------------------ Ô TẮM ----
enum StallState : uint8_t { ST_IDLE, ST_SHOWERING, ST_PASSED, ST_FAILED };
static const char *STATE_NAME[] = {"cho", "dang_tam", "dat", "khong_dat"};
struct Stall {
  StallState state = ST_IDLE;
  bool present = false, flowing = false, valve = false;
  float validL = 0, totalL = 0, noPresS = 0, lpm = 0;
  uint16_t fails = 0, passes = 0;
  String uid;                    // thẻ đã nhận
  uint8_t soap = SOAP_NA;
  uint32_t startMs = 0, lastActivityMs = 0, lastFailMs = 0, lastCardNeedMs = 0;
  // thẻ đang chờ S3 trả lời
  String checkUid;
  uint16_t checkEid = 0;
  String rejUid;
  uint32_t rejMs = 0;
} st;
uint32_t pulseWin[10] = {0};     // xung trong 10 tick gần nhất (1 s) để tính lưu lượng
uint8_t pulseWinIdx = 0;
bool statusDirty = false;

static void setStallState(StallState s) {
  if (st.state == s) return;
  Serial.printf("[o] %s -> %s\n", STATE_NAME[st.state], STATE_NAME[s]);
  st.state = s;
  statusDirty = true;
}

static void setValve(bool open) {
  bool on = cfg.valveMode == 0 ? true : open;
  if (on != st.valve) Serial.printf("[o] van %s\n", on ? "MO" : "DONG");
  st.valve = on;
  digitalWrite(PIN_VALVE, on ? HIGH : LOW);
}

static bool needCard() { return hasReader && !st.uid.length(); }

static void say(uint8_t what) {
  Evt e = newEvt(EV_SAY);
  e.arg = what;
  enqueue(e, 3000);
}

static void finishSession(uint32_t now) {
  if (st.uid.length() || st.totalL > 0.05f) {
    Evt e = newEvt(EV_SESSION);
    strlcpy(e.uid, st.uid.c_str(), sizeof(e.uid));
    e.result = st.state == ST_PASSED ? 1 : st.fails ? 2 : 3;   // 1 đạt, 2 không đạt, 3 chưa đủ nước
    e.soap = st.soap;
    e.water_dl = (uint16_t)min(st.validL * 10 + 0.5f, 65535.0f);
    e.target_dl = cfg.target_dl;
    e.fails = st.fails;
    e.duration_s = st.startMs ? (now - st.startMs) / 1000 : 0;
    enqueue(e, 0);
    Serial.printf("[o] Ket thuc luot: the=%s %s, %.1f/%.1f L, vi pham %u, xa phong %u\n",
                  st.uid.length() ? st.uid.c_str() : "-", e.result == 1 ? "DAT" : "KHONG DAT", st.validL,
                  cfg.target_dl / 10.0f, st.fails, st.soap);
  }
  st.uid = "";
  st.soap = SOAP_NA;
  st.validL = st.totalL = st.noPresS = 0;
  st.fails = 0;
  st.startMs = st.lastFailMs = st.lastCardNeedMs = 0;
  setStallState(ST_IDLE);
  setValve(!hasReader);   // không có đầu đọc thẻ thì để van mở
  statusDirty = true;
}

static void acceptCard(const String &uid, uint8_t soap, uint32_t now) {
  if (st.uid.length()) finishSession(now);   // người khác vào ô: chốt lượt người trước
  st.uid = uid;
  st.soap = soap;
  st.startMs = st.lastActivityMs = now;
  st.lastCardNeedMs = 0;
  setValve(true);
  statusDirty = true;
  Serial.printf("[o] Nhan the %s (xa phong: %s)\n", uid.c_str(),
                soap == SOAP_OK ? "da phun" : soap == SOAP_WAIVED ? "mien" : soap == SOAP_UNKNOWN ? "khong ro" : "-");
}

static void onCardResult(uint16_t eid, bool answered, uint8_t result) {
  if (!isStall() || eid != st.checkEid || !st.checkUid.length()) return;
  String uid = st.checkUid;
  st.checkUid = "";
  st.checkEid = 0;
  uint32_t now = millis();
  if (!answered) {
    Serial.println("[o] S3 khong tra loi");
    if (cfg.offlineAccept) acceptCard(uid, SOAP_UNKNOWN, now);
    return;
  }
  if (result & R_ACCEPT) acceptCard(uid, (result & R_SOAP_OK) ? SOAP_OK : (result & R_SOAP_WAIVED) ? SOAP_WAIVED : SOAP_NA, now);
  else { Serial.printf("[o] The %s: chua phun xa phong => khong nhan\n", uid.c_str()); st.rejUid = uid; st.rejMs = now; }
}

static void stallCard(const String &uid, uint32_t now) {
  if (uid == st.uid || uid == st.checkUid) return;                          // quẹt lại: bỏ qua
  if (uid == st.rejUid && now - st.rejMs < 3000) return;
  st.lastActivityMs = now;
  if (!lk.linked) {   // biết chắc mất liên lạc: khỏi chờ
    if (cfg.offlineAccept) acceptCard(uid, SOAP_UNKNOWN, now);
    return;
  }
  Evt e = newEvt(EV_CARD);
  strlcpy(e.uid, uid.c_str(), sizeof(e.uid));
  st.checkUid = uid;
  st.checkEid = e.eid;
  enqueue(e, CARD_WAIT_MS, true);
}

static void stallTick(uint32_t now, float dt) {
  // lưu lượng
  noInterrupts();
  uint32_t p = flowPulses; flowPulses = 0;
  interrupts();
  if (simLpm >= 0) { simPulseAcc += simLpm * su.pulsesPerL / 60.0f * dt; p += (uint32_t)simPulseAcc; simPulseAcc -= (uint32_t)simPulseAcc; }
  pulseWin[pulseWinIdx] = p;
  pulseWinIdx = (pulseWinIdx + 1) % 10;
  uint32_t win = 0;
  for (uint32_t v : pulseWin) win += v;
  st.lpm = win / su.pulsesPerL * 60.0f;
  float dL = p / su.pulsesPerL;
  bool flowing = st.lpm >= MIN_FLOW_LPM;
  bool present = readPresence(now);
  if (present != st.present) { st.present = present; statusDirty = true; Serial.printf("[o] radar: %s\n", present ? "CO NGUOI" : "KHONG"); }
  if (flowing != st.flowing) { st.flowing = flowing; statusDirty = true; Serial.printf("[o] nuoc: %s\n", flowing ? "CHAY" : "DUNG"); }
  st.totalL += dL;
  if (present || (flowing && cfg.valveMode == 0)) st.lastActivityMs = now;

  if (st.state == ST_IDLE && (flowing || (present && st.uid.length()))) {
    setStallState(ST_SHOWERING);
    if (!st.startMs) st.startMs = now;
  }
  if (st.state == ST_SHOWERING || st.state == ST_FAILED) {
    if (present) {
      if (needCard()) {
        if (!st.checkUid.length() && (!st.lastCardNeedMs || now - st.lastCardNeedMs >= cfg.cardRepeat_s * 1000UL)) {
          st.lastCardNeedMs = now;
          say(SAY_CARD_NEED);
        }
      } else if (flowing || dL > 0) {
        if (st.state == ST_FAILED) setStallState(ST_SHOWERING);
        st.validL += dL;
      }
      st.noPresS = 0;
    } else if (flowing) {
      st.noPresS += dt;
      bool first = st.state != ST_FAILED && st.noPresS * 10 >= cfg.nopres_ds;
      bool repeat = st.state == ST_FAILED && now - st.lastFailMs >= cfg.failRepeat_s * 1000UL;
      if (first) {
        st.fails++;
        st.validL = 0;   // không đạt: tắm lại từ đầu
        setStallState(ST_FAILED);
        Evt e = newEvt(EV_FAIL);
        strlcpy(e.uid, st.uid.c_str(), sizeof(e.uid));
        e.value_ds = (uint16_t)(st.noPresS * 10);
        enqueue(e, 0);
        Serial.printf("[o] KHONG DAT: xa nuoc %.1f s khi khong co nguoi\n", st.noPresS);
      } else if (repeat) say(SAY_FAIL_REPEAT);
      if (first || repeat) st.lastFailMs = now;
    }
    if (st.state == ST_SHOWERING && st.validL * 10 >= cfg.target_dl) {
      st.passes++;
      setStallState(ST_PASSED);
      Evt e = newEvt(EV_PASS);
      strlcpy(e.uid, st.uid.c_str(), sizeof(e.uid));
      e.water_dl = (uint16_t)(st.validL * 10);
      e.soap = st.soap;
      enqueue(e, 0);
      Serial.printf("[o] DAT: %.1f L\n", st.validL);
    }
  }
  if ((st.state != ST_IDLE || st.uid.length()) && now - st.lastActivityMs >= cfg.sessionEnd_s * 1000UL) finishSession(now);
}

// ---------------------------------------------------------- TRẠM XÀ PHÒNG ----
enum SoapState : uint8_t { SP_IDLE, SP_ARMED, SP_SPRAYING };
static const char *SOAP_STATE_NAME[] = {"cho", "cho_nguoi", "dang_phun"};
struct SoapSt {
  SoapState state = SP_IDLE;
  bool present = false, pumping = false, levelLow = false;
  String uid, lastOkUid;
  float sprayedS = 0;
  uint32_t armedMs = 0, lastPresentMs = 0, lastOkMs = 0, levelChangedMs = 0, primeUntil = 0;
  uint16_t sprays = 0;
  bool levelRaw = false;
} sp;

static void setPump(bool on) {
  if (on != sp.pumping) { Serial.printf("[xp] bom %s\n", on ? "BAT" : "TAT"); statusDirty = true; }
  sp.pumping = on;
  digitalWrite(PIN_SOAP_PUMP, on ? HIGH : LOW);
  digitalWrite(PIN_SOAP_VALVE, on ? HIGH : LOW);
}

static void soapFinish(bool ok) {
  setPump(false);
  Evt e = newEvt(EV_SOAP_DONE);
  strlcpy(e.uid, sp.uid.c_str(), sizeof(e.uid));
  e.result = ok;
  e.value_ds = (uint16_t)(sp.sprayedS * 10);
  enqueue(e, 0);
  Serial.printf("[xp] Phun xong the %s: %.1f s => %s\n", sp.uid.c_str(), sp.sprayedS, ok ? "DU" : "CHUA DU");
  if (ok) { sp.lastOkUid = sp.uid; sp.lastOkMs = millis(); sp.sprays++; }
  sp.state = SP_IDLE;
  sp.uid = "";
  statusDirty = true;
}

static void soapCard(const String &uid, uint32_t now) {
  if (sp.state == SP_SPRAYING) return;                    // đang phun cho người khác
  if (sp.state == SP_ARMED && uid == sp.uid) return;
  if (sp.levelLow) { Serial.println("[xp] Binh sap het: khong phun"); say(SAY_SOAP_LOW); return; }
  if (uid == sp.lastOkUid && now - sp.lastOkMs < SOAP_REPEAT_OK_MS) {   // vừa phun đủ: báo lại, không phun thêm
    Evt e = newEvt(EV_SOAP_DONE);
    strlcpy(e.uid, uid.c_str(), sizeof(e.uid));
    e.result = 1;
    e.arg = 1;   // 1 = báo lại, không phun
    enqueue(e, 5000);
    return;
  }
  sp.state = SP_ARMED;
  sp.uid = uid;
  sp.armedMs = now;
  sp.sprayedS = 0;
  statusDirty = true;
  Evt e = newEvt(EV_SOAP_CARD);
  strlcpy(e.uid, uid.c_str(), sizeof(e.uid));
  enqueue(e, 3000, true);
  Serial.printf("[xp] The %s: moi dung vao vi tri phun\n", uid.c_str());
}

static void soapTick(uint32_t now, float dt) {
  // phao mức bình (lọc 3 s)
  bool raw = simLevel >= 0 ? simLevel : (digitalRead(PIN_SOAP_LEVEL) == (su.levelLowWhenLow ? LOW : HIGH));
  if (raw != sp.levelRaw) { sp.levelRaw = raw; sp.levelChangedMs = now; }
  if (raw != sp.levelLow && now - sp.levelChangedMs >= LEVEL_DEBOUNCE_MS) {
    sp.levelLow = raw;
    statusDirty = true;
    Evt e = newEvt(EV_SOAP_LEVEL);
    e.arg = raw;
    enqueue(e, 0);
    Serial.printf("[xp] Muc binh: %s\n", raw ? "SAP HET" : "binh thuong");
  }
  bool present = readPresence(now);
  if (present != sp.present) { sp.present = present; statusDirty = true; }
  if (present) sp.lastPresentMs = now;
  float sprayS = cfg.spray_ds / 10.0f, minS = cfg.soapMin_ds / 10.0f;
  switch (sp.state) {
    case SP_IDLE:
      setPump(sp.primeUntil && (int32_t)(sp.primeUntil - now) > 0);   // lệnh mồi bơm từ Hub
      if (sp.primeUntil && (int32_t)(sp.primeUntil - now) <= 0) sp.primeUntil = 0;
      break;
    case SP_ARMED:
      if (present) { sp.state = SP_SPRAYING; statusDirty = true; }
      else if (now - sp.armedMs > cfg.soapArm_s * 1000UL) { Serial.println("[xp] Het thoi gian cho"); soapFinish(false); }
      break;
    case SP_SPRAYING:
      setPump(present);
      if (present) sp.sprayedS += dt;
      if (sp.sprayedS >= sprayS) soapFinish(true);
      else if (now - sp.lastPresentMs > SOAP_LEAVE_MS) soapFinish(sp.sprayedS >= minS);
      else if (now - sp.armedMs > (cfg.soapArm_s + sprayS * 3) * 1000UL) soapFinish(sp.sprayedS >= minS);
      break;
  }
}

// ------------------------------------------------------------------ RFID ----
static void rfidPoll(uint32_t now) {
  static uint32_t last = 0, lastTapMs = 0;
  static String lastUid;
  if (!hasReader || now - last < 80) return;
  last = now;
  if (!rfid.PICC_IsNewCardPresent() || !rfid.PICC_ReadCardSerial()) return;
  String uid;
  for (byte i = 0; i < rfid.uid.size; i++) { char h[3]; snprintf(h, sizeof(h), "%02X", rfid.uid.uidByte[i]); uid += h; }
  rfid.PICC_HaltA();
  if (uid == lastUid && now - lastTapMs < 1500) return;
  lastUid = uid;
  lastTapMs = now;
  Serial.printf("Quet the %s\n", uid.c_str());
  if (isStall()) stallCard(uid, now); else soapCard(uid, now);
}

// -------------------------------------------------------------- nhận từ S3 ----
static void sendStatus() {
  Status s = {};
  s.cfgVer = cfg.ver;
  if (isStall()) {
    s.state = st.state;
    s.flags = (st.present ? F_PRESENT : 0) | (st.flowing ? F_FLOWING : 0) | (st.valve ? F_VALVE : 0) |
              (st.soap == SOAP_OK ? F_SOAP_OK : 0) | (st.checkUid.length() ? F_CHECKING : 0);
    s.fails = min<uint16_t>(st.fails, 255);
    s.count = st.passes;
    s.water_dl = (uint16_t)min(st.validL * 10 + 0.5f, 65535.0f);
    s.target_dl = cfg.target_dl;
    s.flow_clpm = (uint16_t)min(st.lpm * 100, 65535.0f);
    s.nopres_ds = (uint16_t)min(st.noPresS * 10, 65535.0f);
    strlcpy(s.uid, st.uid.c_str(), sizeof(s.uid));
  } else {
    s.state = sp.state;
    s.flags = (sp.present ? F_PRESENT : 0) | (sp.levelLow ? F_LEVEL_LOW : 0) | (sp.pumping ? F_PUMPING : 0);
    s.count = sp.sprays;
    s.water_dl = (uint16_t)(sp.sprayedS * 10);   // trạm: số 1/10 giây đang phun
    strlcpy(s.uid, sp.uid.c_str(), sizeof(s.uid));
  }
  s.setupFlags = (su.radarHigh ? SF_RADAR_HIGH : 0) | (su.levelLowWhenLow ? SF_LEVEL_GND_LOW : 0);
  s.group = su.group;
  s.ppl_x10 = (uint16_t)(su.pulsesPerL * 10 + 0.5f);
  s.rdFlags = (rds.ok ? RDF_UART : 0) | (rds.cal >= 0 ? RDF_CALIBRATING : 0) | (rds.calErr ? RDF_CAL_ERR : 0) | (rds.calibrated ? RDF_CALIBRATED : 0);
  s.rdMin = rds.curMin; s.rdMax = rds.curMax; s.rdSens = rds.sens;
  s.rdDelay = min<uint16_t>(rds.curDelay, 255); s.rdCal = rds.cal < 0 ? 0 : rds.cal;
  s.rdDist_cm = rd.distCm;
  sendToGw(M_STATUS, &s, sizeof(s));
}

static void saveCfg() { prefs.putBytes("cfg", &cfg, sizeof(cfg)); }

static void handleRx(const Rx &r, uint32_t now) {
  const Hdr *h = verify(r.data, r.len, key, su.room);
  if (!h || h->role != ROLE_GW) return;
  lk.heardGwMs = now;                                      // nghe thấy S3 của phòng ở kênh này
  if (h->node && h->node != su.id) return;                 // gói cho node khác
  if (h->type == M_WELCOME) {
    const Welcome *w = payload<Welcome>(h);
    if (!w || w->rnd != lk.helloRnd || h->node != su.id) return;
    lk.linked = true;
    lk.nonce = w->nonce;
    lk.txSeq = 0;
    lk.lastGwSeq = h->seq;
    lk.lastRxMs = now;
    lk.tries = 0;
    memcpy(lk.gwMac, r.mac, 6);
    if (w->channel != su.channel) { su.channel = w->channel; prefs.putUChar("ch", su.channel); }
    Serial.printf("[link] Da ket noi S3 %s kenh %u\n", macStr(r.mac).c_str(), w->channel);
    statusDirty = true;
    return;
  }
  if (h->type == M_NACK) {   // S3 không còn phiên của node: chỉ tin nếu nhắc đúng gói node vừa gửi
    const Nack *n = payload<Nack>(h);
    if (lk.linked && n && n->nonce == lk.nonce && n->echoSeq <= lk.txSeq && n->echoSeq + 50 >= lk.txSeq) {
      Serial.println("[link] S3 yeu cau ket noi lai");
      lk.linked = false;
      lk.tries = 0;
    }
    return;
  }
  if (!lk.linked || h->nonce != lk.nonce || h->seq <= lk.lastGwSeq) return;   // phiên cũ / gói phát lại
  lk.lastGwSeq = h->seq;
  lk.lastRxMs = now;
  if (h->type == M_ACK) {
    const Ack *a = payload<Ack>(h);
    if (!a) return;
    lk.gwFlags = a->gwFlags;
    if (!a->eid) return;
    for (int i = 0; i < qn; i++)
      if (q[i].e.eid == a->eid) {
        uint8_t kind = q[i].e.kind;
        dropAt(i);
        if (kind == EV_CARD) onCardResult(a->eid, true, a->result);
        break;
      }
    return;
  }
  if (h->type == M_CFG) {
    const Cfg *c = payload<Cfg>(h);
    if (!c) return;
    cfg = *c;
    saveCfg();
    Serial.printf("[cfg] v%u: muc %.1f L, khong nguoi %.1f s, ket thuc %u s, van %u, phun %.1f s (toi thieu %.1f)\n", cfg.ver,
                  cfg.target_dl / 10.0f, cfg.nopres_ds / 10.0f, cfg.sessionEnd_s, cfg.valveMode, cfg.spray_ds / 10.0f,
                  cfg.soapMin_ds / 10.0f);
    if (isStall() && !st.uid.length()) setValve(!hasReader);
    statusDirty = true;
    return;
  }
  if (h->type == M_SETUP) {   // cài đặt phần cứng từ Hub
    const SetupMsg *m = payload<SetupMsg>(h);
    static uint8_t lastSetupId = 0;
    if (!m || m->id == lastSetupId) return;
    lastSetupId = m->id;
    bool restart = false;
    if (m->radarHigh <= 1) { su.radarHigh = m->radarHigh; prefs.putBool("radarHigh", su.radarHigh); }
    if (m->levelGndLow <= 1) { su.levelLowWhenLow = m->levelGndLow; prefs.putBool("lvlLow", su.levelLowWhenLow); }
    if (m->ppl_x10 >= 500 && m->ppl_x10 <= 50000) { su.pulsesPerL = m->ppl_x10 / 10.0f; prefs.putFloat("ppl", su.pulsesPerL); }
    bool rdChange = false;
    if (m->rdMin <= 15) { rds.wantMin = m->rdMin; rdChange = true; }
    if (m->rdMax <= 15) { rds.wantMax = m->rdMax; rdChange = true; }
    bool sensChg = false;
    if (m->rdSens >= 1 && m->rdSens <= 10) { sensChg = m->rdSens != rds.sens; rds.sens = m->rdSens; rdChange = true; }
    if (m->rdDelay != 0xFF) { rds.wantDelay = m->rdDelay; rdChange = true; }
    if (rds.wantMin != 0xFF && rds.wantMax != 0xFF && rds.wantMin > rds.wantMax) rds.wantMin = rds.wantMax;
    if (rdChange) { rdSavePrefs(); rdApply(sensChg); }
    if (m->rdAction == RDA_CALIBRATE) rdStartCalib();
    else if (m->rdAction == RDA_FACTORY) rdFactory();
    if ((m->group == 1 || m->group == 2) && m->group != su.group) { prefs.putUChar("group", m->group); restart = true; }
    if (m->newNode >= 1 && m->newNode <= MAX_NODES && m->newNode != su.id) { prefs.putUChar("id", m->newNode); restart = true; }
    Serial.printf("[setup] tu Hub: radar %s, phao %s, %.1f xung/L%s\n", su.radarHigh ? "cao" : "thap",
                  su.levelLowWhenLow ? "GND=het" : "GND=du", su.pulsesPerL, restart ? ", doi so/nhom => khoi dong lai" : "");
    statusDirty = true;
    if (restart) { delay(300); ESP.restart(); }
    return;
  }
  if (h->type == M_CMD) {
    const CmdMsg *c = payload<CmdMsg>(h);
    static uint8_t lastCmdId = 0;
    if (!c || c->id == lastCmdId) return;
    lastCmdId = c->id;
    if (c->cmd == CMD_RESET && isStall()) { Serial.println("[cmd] reset o"); finishSession(now); }
    if (c->cmd == CMD_PRIME && !isStall() && sp.state == SP_IDLE) {
      uint16_t s = constrain(c->arg, 1, 30);
      Serial.printf("[cmd] moi bom %u s\n", s);
      sp.primeUntil = now + s * 1000UL;
    }
  }
}

static void linkLoop(uint32_t now) {
  Rx r;
  while (recv(r)) handleRx(r, now);
  if (lk.linked && now - lk.lastRxMs > LINK_LOST_MS) {
    Serial.println("[link] Mat lien lac S3, do lai kenh");
    lk.linked = false;
    lk.scanCh = sl::channel();
    lk.tries = 0;
  }
  if (!lk.linked && now - lk.lastHelloMs >= 300) {
    lk.lastHelloMs = now;
    bool gwHere = lk.heardGwMs && now - lk.heardGwMs < 3000;   // kênh này có S3: thử tiếp, không đổi kênh
    if (++lk.tries > 3 && !gwHere) {   // 3 lần không trả lời: sang kênh kế tiếp
      lk.tries = 1;
      lk.scanCh = lk.scanCh % 13 + 1;
      setChannel(lk.scanCh);
    }
    sendHello();
  }
}

// ------------------------------------------------------------------ Serial ----
static void printStatus() {
  Serial.printf("Node %s so %u, phong %u, nhom %u, fw %s | khoa %s | radar muc %s | %s\n",
                isStall() ? "O TAM" : "TRAM XA PHONG", su.id, su.room, su.group, FW_VERSION,
                defaultKey ? "MAC DINH (hay doi!)" : "da dat", su.radarHigh ? "cao" : "thap",
                lk.linked ? ("S3 " + macStr(lk.gwMac) + " kenh " + String(sl::channel())).c_str() : "chua ket noi S3");
  if (isStall())
    Serial.printf("  %s nguoi=%d nuoc=%d (%.2f L/p) van=%d tinh %.2f/%.1f L, khong nguoi %.1f s, the=%s, xa phong=%u, dat %u, vi pham %u\n",
                  STATE_NAME[st.state], st.present, st.flowing, st.lpm, st.valve, st.validL, cfg.target_dl / 10.0f,
                  st.noPresS, st.uid.length() ? st.uid.c_str() : "-", st.soap, st.passes, st.fails);
  else
    Serial.printf("  %s nguoi=%d bom=%d binh=%s, the=%s, da phun %.1f/%.1f s, so lan %u\n", SOAP_STATE_NAME[sp.state],
                  sp.present, sp.pumping, sp.levelLow ? "SAP HET" : "ok", sp.uid.length() ? sp.uid.c_str() : "-",
                  sp.sprayedS, cfg.spray_ds / 10.0f, sp.sprays);
  Serial.printf("  hang doi gui S3: %d, dau doc the: %s\n", qn, hasReader ? "OK" : "khong co");
  if (rds.ok)
    Serial.printf("  radar UART: cong %u-%u (%.1f-%.1f m), do nhay %u%s, giu %u s, khoang cach %u cm%s\n", rds.curMin, rds.curMax,
                  rds.curMin * Rd03::GATE_M, (rds.curMax + 1) * Rd03::GATE_M, rds.sens, rds.calibrated ? " (da hieu chinh)" : "",
                  rds.curDelay, rd.distCm, rds.cal >= 0 ? (" | dang hieu chinh " + String((int)rds.cal) + "%").c_str() : "");
  else Serial.println("  radar UART: khong ket noi (chi dung OT1)");
}

static void handleSerial() {
  static String line;
  while (Serial.available()) {
    char c = Serial.read();
    if (c != '\n' && c != '\r') { if (line.length() < 80) line += c; continue; }
    line.trim();
    if (!line.length()) continue;
    String cmd = line, arg;
    int sp1 = line.indexOf(' ');
    if (sp1 > 0) { cmd = line.substring(0, sp1); arg = line.substring(sp1 + 1); arg.trim(); }
    cmd.toLowerCase();
    bool restart = false;
    if (cmd == "vaitro") {
      arg.toLowerCase();
      if (arg == "o" || arg == "xaphong") { prefs.putUChar("role", arg == "o" ? ROLE_STALL : ROLE_SOAP); restart = true; }
      else Serial.println("Dung: vaitro o | vaitro xaphong");
    } else if (cmd == "so" && arg.toInt() >= 1 && arg.toInt() <= MAX_NODES) { prefs.putUChar("id", arg.toInt()); restart = true; }
    else if (cmd == "phong" && arg.toInt() >= 1 && arg.toInt() <= 255) { prefs.putUChar("room", arg.toInt()); restart = true; }
    else if (cmd == "nhom" && (arg == "1" || arg == "2")) { prefs.putUChar("group", arg.toInt()); restart = true; }
    else if (cmd == "khoa") {
      if (arg.length() >= 8 && arg.length() <= 63) { prefs.putString("key", arg); restart = true; }
      else Serial.println("Khoa phong 8-63 ky tu, giong het khoa tren S3");
    } else if (cmd == "radar" && (arg == "1" || arg == "0")) { su.radarHigh = arg == "1"; prefs.putBool("radarHigh", su.radarHigh); }
    else if (cmd == "muc" && (arg == "1" || arg == "0")) { su.levelLowWhenLow = arg == "1"; prefs.putBool("lvlLow", su.levelLowWhenLow); }
    else if (cmd == "xung" && arg.toFloat() >= 50 && arg.toFloat() <= 5000) { su.pulsesPerL = arg.toFloat(); prefs.putFloat("ppl", su.pulsesPerL); }
    else if (cmd == "khoidong") restart = true;
    else if (cmd == "rd") {}
    else if (cmd == "rdxa" && arg.length() && arg.toInt() >= 0 && arg.toInt() <= 15) { rds.wantMax = arg.toInt(); if (rds.wantMin != 0xFF && rds.wantMin > rds.wantMax) rds.wantMin = rds.wantMax; rdSavePrefs(); rdApply(); }
    else if (cmd == "rdgan" && arg.length() && arg.toInt() >= 0 && arg.toInt() <= 15) { rds.wantMin = arg.toInt(); if (rds.wantMax != 0xFF && rds.wantMin > rds.wantMax) rds.wantMax = rds.wantMin; rdSavePrefs(); rdApply(); }
    else if (cmd == "rdnhay" && arg.toInt() >= 1 && arg.toInt() <= 10) { rds.sens = arg.toInt(); rdSavePrefs(); rdApply(true); }
    else if (cmd == "rdgiu" && arg.length() && arg.toInt() >= 0 && arg.toInt() <= 254) { rds.wantDelay = arg.toInt(); rdSavePrefs(); rdApply(); }
    else if (cmd == "rdhieuchinh") rdStartCalib();
    else if (cmd == "rdgoc") rdFactory();
    else if (cmd == "the") {
      arg.toUpperCase();
      if (arg.length() >= 4 && arg.length() <= 20) { if (isStall()) stallCard(arg, millis()); else soapCard(arg, millis()); }
    } else if (cmd == "gia") {
      int s2 = arg.indexOf(' ');
      String what = s2 > 0 ? arg.substring(0, s2) : arg, val = s2 > 0 ? arg.substring(s2 + 1) : "";
      if (what == "nguoi") simPresent = val.toInt() ? 1 : 0;
      else if (what == "nuoc") simLpm = max(0.0f, val.toFloat());
      else if (what == "muc") simLevel = val.toInt() ? 1 : 0;
      else if (what == "tat") { simPresent = simLevel = -1; simLpm = -1; }
    } else if (cmd != "status") {
      Serial.println("Lenh: status | vaitro o|xaphong | so <1-30> | phong <1-255> | nhom 1|2 | khoa <chuoi> | radar 1|0 | muc 1|0"
                     " | xung <xung/lit> | khoidong | the <uid> | gia nguoi 1|0 | gia nuoc <L/phut> | gia muc 1|0 | gia tat"
                     " | rd | rdxa <0-15> | rdgan <0-15> | rdnhay <1-10> | rdgiu <giay> | rdhieuchinh | rdgoc");
    }
    if (restart) { Serial.println("Da luu, khoi dong lai..."); delay(300); ESP.restart(); }
    printStatus();
    line = "";
  }
}

// ------------------------------------------------------------------- main ----
void setup() {
  Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(0);
#endif
  delay(300);
  prefs.begin("shnode", false);
  su.role = prefs.getUChar("role", ROLE_STALL);
  su.id = prefs.getUChar("id", 1);
  su.room = prefs.getUChar("room", 1);
  su.group = prefs.getUChar("group", 1);
  su.key = prefs.getString("key", su.key);
  defaultKey = !prefs.isKey("key");
  su.radarHigh = prefs.getBool("radarHigh", true);
  su.levelLowWhenLow = prefs.getBool("lvlLow", true);
  su.pulsesPerL = prefs.getFloat("ppl", DEF_PULSES_PER_L);
  su.channel = prefs.getUChar("ch", 1);
  if (prefs.getBytesLength("cfg") == sizeof(Cfg)) prefs.getBytes("cfg", &cfg, sizeof(cfg));
  deriveKey(su.key.c_str(), key);
  Serial.printf("\n=== He thong tam - node C3 (%s so %u, phong %u) ===\n", isStall() ? "o tam" : "tram xa phong", su.id, su.room);

  pinMode(PIN_LED, OUTPUT);
  ledSet(false);
  if (isStall()) {
    pinMode(PIN_RADAR, INPUT);
    pinMode(PIN_FLOW, INPUT);   // đã có cầu chia áp 10k/20k làm điện trở kéo
    attachInterrupt(digitalPinToInterrupt(PIN_FLOW), onFlowPulse, RISING);
    pinMode(PIN_VALVE, OUTPUT);
  } else {
    pinMode(PIN_SOAP_PRESENCE, INPUT);
    pinMode(PIN_SOAP_LEVEL, INPUT_PULLUP);
    pinMode(PIN_SOAP_PUMP, OUTPUT);
    pinMode(PIN_SOAP_VALVE, OUTPUT);
    setPump(false);
  }
  rdBegin();
  SPI.begin(PIN_RC_SCK, PIN_RC_MISO, PIN_RC_MOSI, PIN_RC_SS);
  rfid.PCD_Init();
  byte v = rfid.PCD_ReadRegister(MFRC522::VersionReg);
  hasReader = v != 0x00 && v != 0xFF;
  Serial.printf("[rfid] RC522: %s (0x%02X)\n", hasReader ? "OK" : "KHONG THAY", v);
  if (isStall()) setValve(!hasReader);

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  lk.scanCh = su.channel;
  setChannel(lk.scanCh);
  Serial.printf("[link] ESP-NOW %s, MAC %s, bat dau do tu kenh %u\n", begin() ? "OK" : "LOI", WiFi.macAddress().c_str(), lk.scanCh);
  if (defaultKey) Serial.println("!!! Dang dung KHOA PHONG MAC DINH. Go: khoa <chuoi giong tren S3>");
  printStatus();
}

void loop() {
  static uint32_t lastTick = millis(), lastStatus = 0, lastDirtySend = 0;
  uint32_t now = millis();
  handleSerial();
  linkLoop(now);
  rfidPoll(now);
  rdLoop(now);
  if (now - lastTick >= TICK_MS) {
    float dt = (now - lastTick) / 1000.0f;
    lastTick = now;
    if (isStall()) stallTick(now, dt); else soapTick(now, dt);
  }
  pumpQueue(now);
  if (lk.linked && (now - lastStatus >= STATUS_MS || (statusDirty && now - lastDirtySend >= 300))) {
    lastStatus = lastDirtySend = now;
    statusDirty = false;
    sendStatus();
  }
  // LED: nháy nhanh = chưa nối S3; sáng = đang tắm/phun; chớp ngắn mỗi 2 s = bình thường
  bool busy = isStall() ? st.state != ST_IDLE : sp.state != SP_IDLE;
  ledSet(!lk.linked ? (now / 150) & 1 : busy ? true : (now % 2000) < 60);
}
