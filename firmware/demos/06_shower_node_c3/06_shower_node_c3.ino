/*
 * Demo 6 - Node ESP32-C3 của hệ thống tắm có kiểm soát (ô tắm hoặc lối vào zíc zắc), KHÔNG dùng thẻ
 *
 * Node KHÔNG nối WiFi/Hub: nó liên lạc với bộ trung tâm ESP32-S3 của phòng (demo 07) qua ESP-NOW,
 * mọi gói có mã xác thực HMAC theo khóa phòng. S3 đọc loa, tính chu kỳ nhóm, thông báo ở cửa qua
 * khu sạch và chuyển dữ liệu lên Hub.
 *
 * Vai trò "o" (ô tắm): chỉ dùng radar RD-03 và cảm biến lưu lượng (không van). Chỉ tính nước (YF-S201,
 * Q = F/7,5 L/phút) khi radar báo có người.
 *  - Xả nước khi không có người quá nopres_s giây => KHÔNG ĐẠT, loa đọc "tắm chưa đạt, yêu cầu tắm lại",
 *    tắm lại từ đầu. Đủ target_l lít => ĐẠT. Hết lượt => gửi bản ghi lượt tắm.
 *  - S3 chỉ đọc loa mời nhóm qua khu sạch khi mọi ô của nhóm đều đạt (xem demo 07).
 *  - Đèn XANH (GPIO6) sáng liên tục khi lượt tắm đạt. Đèn ĐỎ (GPIO7) chớp mã lỗi:
 *      3 nhanh + 1 chậm = mất kết nối với S3; 4 nhanh + 2 chậm = lỗi cảm biến lưu lượng; 2 nhanh + 3 chậm = lỗi radar.
 *    Lỗi lưu lượng: có người liên tục flow_err_s giây (cài trên Hub, mặc định 120) mà không có xung nào,
 *    hoặc đọc được trên 40 L/phút. Lỗi radar: RD-03 không trả lời qua UART 2 lần hỏi liên tiếp.
 * Vai trò "loivao" (lối vào zíc zắc, thay trạm xà phòng):
 *  - Mỗi điểm chỉ MỘT cảm biến Omron E3JK-DR11, vừa đếm vừa điều khiển bơm phun sát trùng:
 *    C1 đầu zíc zắc (GPIO3): bị che => bật bơm; đi qua => đếm 1 người vào, báo S3.
 *    C2 cuối zíc zắc (GPIO4): đếm người ra khỏi zíc zắc. Bơm chạy khi còn người trong zíc zắc; người cuối ra
 *    thì chạy thêm spray_s giây rồi tắt. C2 thấy người mà zíc zắc đang trống => người đi NGƯỢC từ khu trong ra:
 *    ngắt bơm, C1 không đếm/không bật bơm trong c2_hold_s giây. S3 tắt C2 trong khung giờ vào ca.
 *  - Phao báo mức bình (tùy chọn): sắp hết => không bật bơm (bảo vệ bơm) nhưng vẫn đếm người, báo Hub/app.
 *
 * Cài đặt qua Serial 115200 (gõ "help"): vaitro o|loivao, so <1-30>, phong <1-255>, nhom <1|2>,
 * khoa <chuỗi 8-63 ký tự>, radar 1|0 (ô tắm), c1muc 1|0 (lối vào), xung <xung/lít>, muc 1|0, khoidong.
 * Radar RD-03 của ô tắm nối đủ chân (OT1 + TX/RX): rd (xem), rdxa <0-15>, rdgan <0-15>, rdnhay <1-10>, rdgiu <giây>,
 * rdhieuchinh (tự tính ngưỡng khi ô trống, nên xả nước để radar học cả nhiễu tia nước), rdgoc (ngưỡng gốc).
 * Mọi mục radar cũng cài được trên Hub (khung "Cài node C3").
 *
 * Giả lập khi chưa có cảm biến: gia nguoi 1|0, gia nuoc <L/phút>, gia muc 1|0, gia c1 1|0, gia c2 1|0,
 * gia rd 0|1 (0 = radar hỏng), gia tat.
 */
#include <Preferences.h>
#include <ShowerLink.h>
#include "node_config.h"
#include "rd03.h"

#define FW_VERSION "2.3.0"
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
Cfg cfg = {0, 1, DEF_C2_HOLD_S, DEF_FLOW_ERR_S,
           (uint16_t)(DEF_TARGET_L * 10), (uint16_t)(DEF_NOPRES_S * 10), DEF_SESSION_END_S, DEF_FAIL_REPEAT_S,
           (uint16_t)(DEF_SPRAY_S * 10), (uint16_t)(DEF_WALK_S * 10)};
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
  bool err = false;                      // lỗi radar (không trả lời qua UART)
  uint8_t probeFails = 0;
  uint32_t probeMs = 0;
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

int simRdDead = 0;   // giả lập radar hỏng (lệnh "gia rd 0")

static void setRadarErr(bool on) {
  if (on == rds.err) return;
  rds.err = on;
  statusDirty = true;
  Serial.printf("[radar] %s\n", on ? "LOI RADAR: RD-03 khong tra loi" : "radar binh thuong tro lai");
}

static void rdBegin() {
  rds.probeMs = millis();
  rds.wantMin = prefs.getUChar("rdmin", 0xFF); rds.wantMax = prefs.getUChar("rdmax", 0xFF);
  rds.wantDelay = prefs.getUChar("rddelay", 0xFF); rds.sens = prefs.getUChar("rdsens", 5);
  rds.calibrated = prefs.getBool("rdcal", false);
  rd.begin(Serial1, PIN_RD_RX, PIN_RD_TX);
  delay(200);
  rds.ok = rd.enterCfg() || rd.enterCfg();
  if (!rds.ok) {
    Serial.println("[radar] RD-03 khong tra loi qua UART. Kiem tra nguon, TX/RX => bao LOI RADAR");
    rds.probeFails = RD_PROBE_FAILS; setRadarErr(true);
    return;
  }
  rd.rxAt = millis();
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

// Kiểm tra radar còn sống: còn gửi dữ liệu qua UART là tốt; im lặng quá RD_SILENT_MS thì hỏi thử
// (vào rồi ra chế độ cài đặt) mỗi RD_PROBE_MS, chỉ khi ô trống để không ảnh hưởng người đang tắm.
static bool stallIdleNoOne();
static void rdHealth(uint32_t now) {
  if (rds.cal >= 0) return;                                   // đang hiệu chỉnh: radar đang trả lời
  if (!simRdDead && rd.rxAt && now - rd.rxAt < RD_SILENT_MS) { rds.probeFails = 0; setRadarErr(false); return; }
  if (rds.probeMs && now - rds.probeMs < RD_PROBE_MS) return;
  if (!stallIdleNoOne() && !rds.err) return;
  rds.probeMs = now;
  bool alive = !simRdDead && rd.enterCfg();
  if (alive) rd.exitCfg();
  if (alive) {
    rd.rxAt = now; rds.probeFails = 0;
    if (!rds.ok) { Serial.println("[radar] RD-03 da tra loi, cai dat lai"); rdBegin(); }
    setRadarErr(false);
  } else if (++rds.probeFails >= RD_PROBE_FAILS) setRadarErr(true);
}

static void rdLoop(uint32_t now) {
  if (rds.cal < 0) { rd.poll(now); rdHealth(now); return; }
  if (!rds.ok) return;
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

// ttlMs = 0: giữ tới khi S3 xác nhận (bản ghi quan trọng). front = true: gửi trước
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

static void pumpQueue(uint32_t now) {
  for (int i = 0; i < qn;) {   // bỏ mục quá hạn
    if (q[i].ttlMs && now - q[i].createdMs > q[i].ttlMs) {
      dropAt(i);
      continue;
    }
    i++;
  }
  if (!qn || !lk.linked) return;
  QEvt &h = q[0];
  uint32_t gap = h.tries < 3 ? 400 : h.tries < 8 ? 1500 : 5000;
  if (h.tries && now - h.lastTxMs < gap) return;
  h.e.age_s = (now - h.createdMs) / 1000;
  if (sendToGw(M_EVT, &h.e, sizeof(Evt))) { h.lastTxMs = now; if (h.tries < 255) h.tries++; }
}

// --------------------------------------------------------------- cảm biến ----
volatile uint32_t flowPulses = 0;
void IRAM_ATTR onFlowPulse() { flowPulses = flowPulses + 1; }
int simPresent = -1, simLevel = -1, simC2 = -1;
float simLpm = -1;
float simPulseAcc = 0;
uint32_t lastPresentRawMs = 0;

static bool readPresence(uint32_t now) {
  bool raw = simPresent >= 0 ? simPresent : (digitalRead(PIN_RADAR) == (su.radarHigh ? HIGH : LOW));
  if (raw) lastPresentRawMs = now;
  return raw || (lastPresentRawMs && now - lastPresentRawMs < PRESENCE_HOLD_MS);
}

static void ledSet(bool on) { digitalWrite(PIN_LED, (on ^ LED_ACTIVE_LOW) ? HIGH : LOW); }

// ---------------------------------------------- đèn báo: XANH = đạt, ĐỎ = chớp mã lỗi ----
// Mã lỗi = số lần chớp nhanh rồi số lần chớp chậm, nghỉ BLINK_GAP_MS rồi lặp. Nhiều lỗi: chớp lần lượt từng mã.
enum ErrCode : uint8_t { ERR_LINK, ERR_FLOW, ERR_RADAR, ERR_N };
static const uint8_t ERR_FAST[ERR_N] = {3, 4, 2}, ERR_SLOW[ERR_N] = {1, 2, 3};
static const char *ERR_NAME[ERR_N] = {"mat ket noi S3", "loi cam bien luu luong", "loi radar"};
struct Blinker {
  uint8_t mask = 0, cur = 0xFF, step = 0;   // step: chỉ số nhịp trong mã hiện tại (mỗi lần chớp = sáng + tắt)
  uint32_t stepAt = 0;
  bool on = false, green = false;
} bl;

static void ledErrWrite(bool on) { if (on != bl.on) { bl.on = on; digitalWrite(PIN_LED_ERR, on ? HIGH : LOW); } }
static void ledOkSet(bool on) {
  if (on == bl.green) return;
  bl.green = on;
  digitalWrite(PIN_LED_OK, on ? HIGH : LOW);
  Serial.printf("[den] xanh %s\n", on ? "SANG (dat)" : "TAT");
}

static uint8_t nextErr(uint8_t from) {
  for (uint8_t i = 1; i <= ERR_N; i++) { uint8_t c = (from + i) % ERR_N; if (bl.mask & (1 << c)) return c; }
  return 0xFF;
}

static void blinkTick(uint8_t mask, uint32_t now) {
  if (mask != bl.mask) {
    String s;
    for (uint8_t i = 0; i < ERR_N; i++) if (mask & (1 << i)) { if (s.length()) s += ", "; s += ERR_NAME[i]; }
    Serial.printf("[den] do: %s\n", mask ? s.c_str() : "TAT (khong loi)");
    bl.mask = mask;
    if (!mask) { bl.cur = 0xFF; ledErrWrite(false); return; }
    if (bl.cur == 0xFF || !(mask & (1 << bl.cur))) { bl.cur = nextErr(ERR_N - 1); bl.step = 0; bl.stepAt = now; ledErrWrite(false); }
  }
  if (bl.cur == 0xFF) return;
  // nhịp: 0..2*(nhanh+chậm)-1 sáng/tắt xen kẽ, rồi 1 nhịp nghỉ
  uint8_t f = ERR_FAST[bl.cur], sl = ERR_SLOW[bl.cur], n = 2 * (f + sl);
  uint32_t dur;
  if (bl.step >= n) dur = BLINK_GAP_MS;
  else { bool fast = bl.step / 2 < f, lit = !(bl.step & 1);
         dur = fast ? (lit ? BLINK_FAST_ON_MS : BLINK_FAST_OFF_MS) : (lit ? BLINK_SLOW_ON_MS : BLINK_SLOW_OFF_MS); }
  ledErrWrite(bl.step < n && !(bl.step & 1));
  if (now - bl.stepAt < dur) return;
  bl.stepAt = now;
  if (++bl.step > n) {   // hết mã + nghỉ: sang mã lỗi kế tiếp (hoặc lặp lại nếu chỉ 1 lỗi)
    bl.step = 0;
    uint8_t nx = nextErr(bl.cur);
    if (nx != bl.cur) Serial.printf("[den] do chop ma: %s\n", ERR_NAME[nx]);
    bl.cur = nx;
  }
  ledErrWrite(bl.step < n && !(bl.step & 1));
}

// ------------------------------------------------------------------ Ô TẮM ----
enum StallState : uint8_t { ST_IDLE, ST_SHOWERING, ST_PASSED, ST_FAILED };
static const char *STATE_NAME[] = {"cho", "dang_tam", "dat", "khong_dat"};
struct Stall {
  StallState state = ST_IDLE;
  bool present = false, flowing = false, flowErr = false;
  float noPulseS = 0;          // có người mà không có xung lưu lượng nào liên tục (giây)
  uint32_t overMaxMs = 0;      // lưu lượng vô lý (> FLOW_MAX_LPM) từ lúc này
  float validL = 0, totalL = 0, noPresS = 0, lpm = 0;
  uint16_t fails = 0, passes = 0;
  uint32_t startMs = 0, lastActivityMs = 0, lastFailMs = 0;
} st;
static bool stallIdleNoOne() { return st.state == ST_IDLE && !st.present; }
uint32_t pulseWin[10] = {0};     // xung trong 10 tick gần nhất (1 s) để tính lưu lượng
uint8_t pulseWinIdx = 0;
bool statusDirty = false;

static void setStallState(StallState s) {
  if (st.state == s) return;
  Serial.printf("[o] %s -> %s\n", STATE_NAME[st.state], STATE_NAME[s]);
  st.state = s;
  statusDirty = true;
}

static void setFlowErr(bool on, const char *why) {
  if (on == st.flowErr) return;
  st.flowErr = on;
  statusDirty = true;
  Serial.printf("[o] cam bien luu luong: %s%s\n", on ? "LOI - " : "binh thuong", on ? why : "");
}

static void say(uint8_t what) {
  Evt e = newEvt(EV_SAY);
  e.arg = what;
  enqueue(e, 3000);
}

static void finishSession(uint32_t now) {
  if (st.totalL > 0.05f || st.state != ST_IDLE) {
    Evt e = newEvt(EV_SESSION);
    e.result = st.state == ST_PASSED ? 1 : st.fails ? 2 : 3;   // 1 đạt, 2 không đạt, 3 chưa đủ nước
    e.water_dl = (uint16_t)min(st.validL * 10 + 0.5f, 65535.0f);
    e.target_dl = cfg.target_dl;
    e.fails = st.fails;
    e.duration_s = st.startMs ? (now - st.startMs) / 1000 : 0;
    enqueue(e, 0);
    Serial.printf("[o] Ket thuc luot: %s, %.1f/%.1f L, vi pham %u\n", e.result == 1 ? "DAT" : "KHONG DAT", st.validL,
                  cfg.target_dl / 10.0f, st.fails);
  }
  st.validL = st.totalL = st.noPresS = 0;
  st.fails = 0;
  st.startMs = st.lastFailMs = 0;
  setStallState(ST_IDLE);
  statusDirty = true;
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
  if (present || flowing) st.lastActivityMs = now;

  // lỗi cảm biến lưu lượng: có người liên tục mà không có xung nào / lưu lượng vô lý. Có xung bình thường => hết lỗi.
  if (st.lpm > FLOW_MAX_LPM) { if (!st.overMaxMs) st.overMaxMs = now; } else st.overMaxMs = 0;
  if (p) st.noPulseS = 0; else if (present) st.noPulseS += dt;
  if (st.overMaxMs && now - st.overMaxMs >= FLOW_MAX_HOLD_MS) setFlowErr(true, "luu luong vo ly");
  else if (cfg.flowErr_s && st.noPulseS >= cfg.flowErr_s) setFlowErr(true, "co nguoi ma khong co xung");
  else if (st.flowErr && ((p && !st.overMaxMs) || !cfg.flowErr_s)) setFlowErr(false, "");

  if (st.state == ST_IDLE && flowing) {
    setStallState(ST_SHOWERING);
    if (!st.startMs) st.startMs = now;
  }
  if (st.state == ST_SHOWERING || st.state == ST_FAILED) {
    if (present) {
      if (flowing || dL > 0) {
        if (st.state == ST_FAILED) setStallState(ST_SHOWERING);   // tắm lại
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
      e.water_dl = (uint16_t)(st.validL * 10);
      enqueue(e, 0);
      Serial.printf("[o] DAT: %.1f L\n", st.validL);
    }
  }
  if (st.state != ST_IDLE && now - st.lastActivityMs >= cfg.sessionEnd_s * 1000UL) finishSession(now);
}

// ------------------------------------------- LỐI VÀO ZÍC ZẮC (C1 + C2 + bơm phun) ----
// Mỗi điểm chỉ MỘT cảm biến Omron E3JK-DR11, vừa đếm vừa điều khiển bơm (từ 2.3):
// C1 (đầu zíc zắc): bị che => bật bơm ngay; người đi qua (hết che) => đếm 1 người VÀO zíc zắc, báo S3.
// C2 (cuối zíc zắc): người đi xuôi (đã qua C1 trong walk_s giây, ít nhất 1,5 s) => đếm 1 người RA khỏi zíc zắc.
// Bơm chạy suốt khi còn người trong zíc zắc (vào C1 mà chưa ra C2), người cuối ra C2 thì bơm chạy thêm spray_s
// rồi tắt. Ai vào C1 mà quá walk_s không thấy ra ở C2 (quay lại, hoặc C2 tắt) thì thôi tính.
// C2 bị che mà không có ai trong zíc zắc => người đi NGƯỢC từ khu trong ra: ngắt bơm, C1 không đếm c2_hold_s giây.
// S3 tắt C2 trong khung giờ vào ca (cài trên Hub): lúc đó bơm chạy theo C1, tắt sau walk_s giây.
enum SoapState : uint8_t { SP_IDLE, SP_SPRAYING };
static const char *SOAP_STATE_NAME[] = {"cho", "dang_phun"};
struct InSensor {
  bool raw = false, on = false;
  uint32_t changedMs = 0;
  // trả về +1 khi vừa có người, -1 khi vừa hết người, 0 không đổi (lọc dội SENSOR_DEBOUNCE_MS)
  int update(bool r, uint32_t now) {
    if (r != raw) { raw = r; changedMs = now; }
    if (r != on && now - changedMs >= SENSOR_DEBOUNCE_MS) { on = r; return r ? 1 : -1; }
    return 0;
  }
};
#define WALK_Q 16
struct EntrySt {
  SoapState state = SP_IDLE;
  InSensor c1, c2;
  bool pumping = false, levelLow = false, levelRaw = false;
  uint32_t pumpUntil = 0, levelChangedMs = 0, primeUntil = 0, c2Ms = 0, c1LastMs = 0, c1OnMs = 0;
  uint16_t people = 0, c2Count = 0, outCount = 0;
  uint32_t walk[WALK_Q]; uint8_t wn = 0;   // thời điểm các người đã qua C1, chưa tới C2 (cũ trước)
} sp;
int simC1 = -1;

static void setPump(bool on) {
  if (on != sp.pumping) { Serial.printf("[lv] bom %s\n", on ? "BAT" : "TAT"); statusDirty = true; }
  sp.pumping = on;
  digitalWrite(PIN_PUMP, on ? HIGH : LOW);
}

static bool c2Blocking(uint32_t now) { return cfg.c2On && sp.c2Ms && now - sp.c2Ms < cfg.c2Hold_s * 1000UL; }

static void walkPrune(uint32_t now) {
  uint32_t maxMs = cfg.walk_ds * 100UL;
  uint8_t k = 0;
  while (k < sp.wn && now - sp.walk[k] > maxMs) k++;
  if (k) { memmove(sp.walk, sp.walk + k, (sp.wn - k) * sizeof(uint32_t)); sp.wn -= k; }
}

static void entryC1(uint32_t now) {
  if (c2Blocking(now)) { Serial.println("[lv] C1: nguoi di nguoc ra (C2 vua bao) => khong dem, khong bat bom"); return; }
  if (sp.c1LastMs && now - sp.c1LastMs < C1_MIN_GAP_MS) return;
  sp.c1LastMs = now;
  sp.people++;
  if (sp.wn == WALK_Q) { memmove(sp.walk, sp.walk + 1, (WALK_Q - 1) * sizeof(uint32_t)); sp.wn--; }
  sp.walk[sp.wn++] = now;
  Evt e = newEvt(EV_C1);
  e.arg = sp.levelLow;
  e.value_ds = sp.people;
  enqueue(e, 0);
  Serial.printf("[lv] C1: them 1 nguoi vao (tong %u)%s\n", sp.people, sp.levelLow ? ", binh SAP HET: khong bat bom" : "");
  if (sp.levelLow) { say(SAY_SOAP_LOW); return; }
  sp.pumpUntil = 0;              // bơm chạy tới khi người cuối ra khỏi zíc zắc ở C2
  sp.state = SP_SPRAYING;
  statusDirty = true;
}

// C1 vừa bị che: bật bơm ngay để phun cả lúc người đang đi qua
static void entryC1Cover(uint32_t now) {
  sp.c1OnMs = now;
  if (c2Blocking(now) || sp.levelLow) return;
  sp.state = SP_SPRAYING;
  statusDirty = true;
}

static void entryC2(uint32_t now) {
  if (!cfg.c2On) return;
  walkPrune(now);
  if (sp.wn && now - sp.walk[0] >= C2_FWD_MIN_MS) {   // người đi xuôi vừa ra khỏi zíc zắc
    memmove(sp.walk, sp.walk + 1, (sp.wn - 1) * sizeof(uint32_t));
    sp.wn--;
    sp.outCount++;
    Serial.printf("[lv] C2: 1 nguoi ra khoi zic zac (ra %u, con %u nguoi tren duong)\n", sp.outCount, sp.wn);
    if (!sp.wn && sp.state == SP_SPRAYING) {   // người cuối đã ra: bơm chạy thêm spray_s rồi tắt
      sp.pumpUntil = now + cfg.spray_ds * 100UL;
      if (!sp.pumpUntil) sp.pumpUntil = 1;
    }
    statusDirty = true;
    return;
  }
  Serial.printf("[lv] C2: nguoi di NGUOC ra => ngat bom, C1 tam khong dem %u s\n", cfg.c2Hold_s);
  sp.c2Ms = now;
  sp.c2Count++;
  sp.pumpUntil = 0;
  sp.primeUntil = 0;
  sp.state = SP_IDLE;
  setPump(false);
  Evt e = newEvt(EV_C2);
  enqueue(e, 10000);
  statusDirty = true;
}

static void entryTick(uint32_t now) {
  // phao mức bình (lọc 3 s)
  bool raw = simLevel >= 0 ? simLevel : (digitalRead(PIN_LEVEL) == (su.levelLowWhenLow ? LOW : HIGH));
  if (raw != sp.levelRaw) { sp.levelRaw = raw; sp.levelChangedMs = now; }
  if (raw != sp.levelLow && now - sp.levelChangedMs >= LEVEL_DEBOUNCE_MS) {
    sp.levelLow = raw;
    statusDirty = true;
    Evt e = newEvt(EV_SOAP_LEVEL);
    e.arg = raw;
    enqueue(e, 0);
    Serial.printf("[lv] Muc binh: %s\n", raw ? "SAP HET" : "binh thuong");
  }
  // C1: đếm khi người đã đi QUA cảm biến (tia hết bị che)
  bool c1raw = simC1 >= 0 ? simC1 : digitalRead(PIN_C1) == (su.radarHigh ? HIGH : LOW);
  int e1 = sp.c1.update(c1raw, now);
  if (e1) statusDirty = true;
  if (e1 > 0) entryC1Cover(now);
  if (e1 < 0) entryC1(now);
  // C2: chạm GND = có người
  bool c2raw = simC2 >= 0 ? simC2 : digitalRead(PIN_C2) == LOW;
  int e2 = sp.c2.update(c2raw, now);
  if (e2) statusDirty = true;
  if (e2 > 0) entryC2(now);
  uint8_t wn = sp.wn;
  walkPrune(now);   // người qua C1 quá walk_s mà chưa thấy ở C2 thì thôi theo dõi
  if (wn != sp.wn) statusDirty = true;
  // bơm
  // bơm chạy khi: C1 đang bị che (tối đa C1_STUCK_MS), còn người trong zíc zắc, hoặc đang chạy thêm sau người cuối
  bool c1Held = sp.c1.on && now - sp.c1OnMs < C1_STUCK_MS && !c2Blocking(now);
  bool tail = sp.pumpUntil && (int32_t)(sp.pumpUntil - now) > 0;
  if (sp.state == SP_SPRAYING && !c1Held && !sp.wn && !tail) { sp.state = SP_IDLE; sp.pumpUntil = 0; statusDirty = true; }
  if (sp.primeUntil && (int32_t)(sp.primeUntil - now) <= 0) sp.primeUntil = 0;
  setPump((sp.state == SP_SPRAYING && !sp.levelLow) || sp.primeUntil != 0);
}

// -------------------------------------------------------------- nhận từ S3 ----
static void sendStatus() {
  Status s = {};
  s.cfgVer = cfg.ver;
  if (isStall()) {
    s.state = st.state;
    s.flags = (st.present ? F_PRESENT : 0) | (st.flowing ? F_FLOWING : 0) | (st.flowErr ? F_FLOW_ERR : 0) | (rds.err ? F_RADAR_ERR : 0);
    s.fails = min<uint16_t>(st.fails, 255);
    s.count = st.passes;
    s.water_dl = (uint16_t)min(st.validL * 10 + 0.5f, 65535.0f);
    s.target_dl = cfg.target_dl;
    s.flow_clpm = (uint16_t)min(st.lpm * 100, 65535.0f);
    s.nopres_ds = (uint16_t)min(st.noPresS * 10, 65535.0f);
  } else {
    s.state = sp.state;
    s.flags = (sp.c1.on ? F_PRESENT : 0) | (sp.levelLow ? F_LEVEL_LOW : 0) | (sp.pumping ? F_PUMPING : 0) |
              (sp.c2.on ? F_C2 : 0) | (cfg.c2On ? F_C2_ON : 0);
    s.count = sp.people;
    s.fails = min<uint16_t>(sp.c2Count, 255);     // lối vào: số lần C2 báo người đi ngược ra
    s.water_dl = sp.state == SP_SPRAYING && sp.pumpUntil && (int32_t)(sp.pumpUntil - millis()) > 0 ? (uint16_t)min<uint32_t>((sp.pumpUntil - millis()) / 100, 65535) : 0;   // 1/10 giây bơm còn chạy thêm
    s.nopres_ds = sp.outCount;                     // lối vào: số người C2 đếm ra khỏi zíc zắc
    s.flow_clpm = sp.wn;                          // lối vào: số người đang trên đường zíc zắc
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
      if (q[i].e.eid == a->eid) { dropAt(i); break; }
    return;
  }
  if (h->type == M_CFG) {
    const Cfg *c = payload<Cfg>(h);
    if (!c) return;
    cfg = *c;
    saveCfg();
    Serial.printf("[cfg] v%u: muc %.1f L, khong nguoi %.1f s, ket thuc %u s, bom %.1f s, zic zac %.1f s, C2 %s (%u s), loi luu luong %u s\n", cfg.ver,
                  cfg.target_dl / 10.0f, cfg.nopres_ds / 10.0f, cfg.sessionEnd_s, cfg.spray_ds / 10.0f,
                  cfg.walk_ds / 10.0f, cfg.c2On ? "BAT" : "TAT", cfg.c2Hold_s, cfg.flowErr_s);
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
    if (c->cmd == CMD_PRIME && !isStall()) {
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
  Serial.printf("Node %s so %u, phong %u, nhom %u, fw %s | khoa %s | %s | %s\n",
                isStall() ? "O TAM" : "LOI VAO", su.id, su.room, su.group, FW_VERSION,
                defaultKey ? "MAC DINH (hay doi!)" : "da dat", isStall() ? (su.radarHigh ? "radar muc cao" : "radar muc thap") : (su.radarHigh ? "C1 muc cao" : "C1 cham GND"),
                lk.linked ? ("S3 " + macStr(lk.gwMac) + " kenh " + String(sl::channel())).c_str() : "chua ket noi S3");
  if (isStall())
    Serial.printf("  %s nguoi=%d nuoc=%d (%.2f L/p) tinh %.2f/%.1f L, khong nguoi %.1f s, dat %u, vi pham %u | loi luu luong=%d radar=%d\n",
                  STATE_NAME[st.state], st.present, st.flowing, st.lpm, st.validL, cfg.target_dl / 10.0f,
                  st.noPresS, st.passes, st.fails, st.flowErr, rds.err);
  else
    Serial.printf("  %s C1=%d bom=%d binh=%s, C1 dem vao %u, C2 dem ra %u, dang tren zic zac %u | C2 %s (%s), bao nguoc %u lan\n", SOAP_STATE_NAME[sp.state],
                  sp.c1.on, sp.pumping, sp.levelLow ? "SAP HET" : "ok", sp.people, sp.outCount, sp.wn,
                  cfg.c2On ? "BAT" : "TAT", sp.c2.on ? "CO NGUOI" : "trong", sp.c2Count);
  Serial.printf("  hang doi gui S3: %d\n", qn);
  if (!isStall()) {}
  else if (rds.ok)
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
      if (arg == "o" || arg == "loivao" || arg == "xaphong") { prefs.putUChar("role", arg == "o" ? ROLE_STALL : ROLE_SOAP); restart = true; }
      else Serial.println("Dung: vaitro o | vaitro loivao");
    } else if (cmd == "so" && arg.toInt() >= 1 && arg.toInt() <= MAX_NODES) { prefs.putUChar("id", arg.toInt()); restart = true; }
    else if (cmd == "phong" && arg.toInt() >= 1 && arg.toInt() <= 255) { prefs.putUChar("room", arg.toInt()); restart = true; }
    else if (cmd == "nhom" && (arg == "1" || arg == "2")) { prefs.putUChar("group", arg.toInt()); restart = true; }
    else if (cmd == "khoa") {
      if (arg.length() >= 8 && arg.length() <= 63) { prefs.putString("key", arg); restart = true; }
      else Serial.println("Khoa phong 8-63 ky tu, giong het khoa tren S3");
    } else if ((cmd == "radar" || cmd == "c1muc") && (arg == "1" || arg == "0")) { su.radarHigh = arg == "1"; prefs.putBool("radarHigh", su.radarHigh); }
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
    else if (cmd == "gia") {
      int s2 = arg.indexOf(' ');
      String what = s2 > 0 ? arg.substring(0, s2) : arg, val = s2 > 0 ? arg.substring(s2 + 1) : "";
      if (what == "nguoi") simPresent = val.toInt() ? 1 : 0;
      else if (what == "nuoc") simLpm = max(0.0f, val.toFloat());
      else if (what == "muc") simLevel = val.toInt() ? 1 : 0;
      else if (what == "c1") simC1 = val.toInt() ? 1 : 0;
      else if (what == "c2") simC2 = val.toInt() ? 1 : 0;
      else if (what == "rd") simRdDead = val.toInt() ? 0 : 1;
      else if (what == "tat") { simPresent = simLevel = simC2 = simC1 = -1; simLpm = -1; simRdDead = 0; }
    } else if (cmd != "status") {
      Serial.println("Lenh: status | vaitro o|loivao | so <1-30> | phong <1-255> | nhom 1|2 | khoa <chuoi> | radar 1|0 | c1muc 1|0 | muc 1|0"
                     " | xung <xung/lit> | khoidong | gia nguoi 1|0 | gia nuoc <L/phut> | gia muc 1|0 | gia c1 1|0 | gia c2 1|0 | gia rd 0|1 | gia tat"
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
  su.radarHigh = prefs.getBool("radarHigh", su.role == ROLE_STALL);   // lối vào: E3JK tiếp điểm relay chạm GND = có người
  su.levelLowWhenLow = prefs.getBool("lvlLow", true);
  su.pulsesPerL = prefs.getFloat("ppl", DEF_PULSES_PER_L);
  su.channel = prefs.getUChar("ch", 1);
  if (prefs.getBytesLength("cfg") == sizeof(Cfg)) prefs.getBytes("cfg", &cfg, sizeof(cfg));
  deriveKey(su.key.c_str(), key);
  Serial.printf("\n=== He thong tam - node C3 (%s so %u, phong %u) ===\n", isStall() ? "o tam" : "loi vao zic zac", su.id, su.room);

  pinMode(PIN_LED, OUTPUT);
  ledSet(false);
  pinMode(PIN_LED_ERR, OUTPUT); digitalWrite(PIN_LED_ERR, LOW);   // đèn đỏ: cả ô tắm và lối vào (lối vào chỉ báo mất kết nối)
  if (isStall()) {
    pinMode(PIN_RADAR, INPUT);
    pinMode(PIN_FLOW, INPUT);   // đã có cầu chia áp 10k/20k làm điện trở kéo
    attachInterrupt(digitalPinToInterrupt(PIN_FLOW), onFlowPulse, RISING);
    pinMode(PIN_LED_OK, OUTPUT); digitalWrite(PIN_LED_OK, LOW);
  } else {
    pinMode(PIN_C1, INPUT_PULLUP);
    pinMode(PIN_C2, INPUT_PULLUP);
    pinMode(PIN_LEVEL, INPUT_PULLUP);
    pinMode(PIN_PUMP, OUTPUT);
    setPump(false);
  }
  if (isStall()) rdBegin();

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
  if (isStall()) rdLoop(now); else entryTick(now);   // cảm biến lối vào đọc liên tục để lọc dội 40 ms
  if (now - lastTick >= TICK_MS) {
    float dt = (now - lastTick) / 1000.0f;
    lastTick = now;
    if (isStall()) stallTick(now, dt);
  }
  pumpQueue(now);
  if (lk.linked && (now - lastStatus >= STATUS_MS || (statusDirty && now - lastDirtySend >= 300))) {
    lastStatus = lastDirtySend = now;
    statusDirty = false;
    sendStatus();
  }
  // LED: nháy nhanh = chưa nối S3; sáng = đang tắm / bơm đang phun; chớp ngắn mỗi 2 s = bình thường
  bool busy = isStall() ? st.state != ST_IDLE : sp.state != SP_IDLE;
  ledSet(!lk.linked ? (now / 150) & 1 : busy ? true : (now % 2000) < 60);
  // đèn ngoài: xanh = lượt tắm đạt; đỏ = chớp mã lỗi
  if (isStall()) ledOkSet(st.state == ST_PASSED);
  blinkTick((!lk.linked ? 1 << ERR_LINK : 0) | (isStall() && st.flowErr ? 1 << ERR_FLOW : 0) | (isStall() && rds.err ? 1 << ERR_RADAR : 0), now);
}
