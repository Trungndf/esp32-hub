/*
 * Demo 7 - Bộ trung tâm ESP32-S3 N16R8 của một phòng tắm (hệ thống tắm có kiểm soát), KHÔNG dùng thẻ RFID
 *
 *  - Các node ESP32-C3 (demo 06: ô tắm, trạm phun xà phòng) gửi dữ liệu về đây qua ESP-NOW,
 *    mỗi gói có mã HMAC theo khóa phòng, chống phát lại bằng nonce phiên + số thứ tự.
 *  - Loa trung tâm (MAX98357A) đọc thông báo cho mọi ô: "Ô tắm số N. Bạn tắm chưa đạt...".
 *  - CHU KỲ NHÓM cho từng cửa từ T1 vào khu sạch (1 hoặc 2 cửa, lệnh "socua 2": cửa k theo node nhóm k):
 *    + Người đầu tiên qua C1 (trạm phun xà phòng) => bắt đầu chu kỳ, T1 khóa, đếm ngược grp_countdown_s.
 *      Mỗi người sau qua C1: đếm thêm 1, đếm ngược lại từ đầu. Cách người trước quá grp_gap_s => báo "vào muộn".
 *    + Hết đếm ngược, T1 chỉ mở khi: không còn ô nào lỗi (KHÔNG ĐẠT / bỏ dở chưa đủ nước), không còn ô đang
 *      tắm dở, và (grp_need_pass = 1) số lượt ĐẠT >= số người C1 đã đếm. Thiếu => còi + đèn đỏ + loa + báo app.
 *      Ô lỗi bắt đầu tắm lại => đếm ngược tính lại từ lúc đó. Ô đó đạt => xóa lỗi.
 *    + T1 mở: đếm người ra (cảm biến ở T1). Ra đủ = số vào (hoặc hết grp_release_s) => khóa T1, loa
 *      "mời nhóm tiếp theo", ghi bản ghi chu kỳ lên Hub. Người qua C1 khi T1 đang mở => chu kỳ mới.
 *    + C2 (ở trạm xà phòng): người đi ngược ra => C1 không đếm. Tắt C2 trong 2 khung giờ vào ca (cài trên Hub).
 *    + Nút mở bên trong luôn mở được cửa (thoát hiểm). Trên Hub có lệnh mở cưỡng bức / xóa lỗi ô / hủy chu kỳ.
 *  - Mọi sự kiện (lượt tắm, không đạt, chu kỳ nhóm, cửa...) ghi vào flash (LittleFS) trước rồi
 *    gửi Hub, chỉ xóa khi Hub trả event_ack => mất mạng vẫn không mất dữ liệu (tối đa 2000 sự kiện).
 *  - Các mốc thời gian cài trên trang Hub (lệnh shower_config), S3 lưu và gửi xuống các node.
 *
 * Lệnh Serial 115200 (gõ "help"): status | khoa <chuỗi> | phong <n> | kenh <1-13> | socua 1|2 | rele 1|0
 *  | c1 [1|2] (giả lập 1 người qua C1) | ra [1|2] (giả lập 1 người ra T1) | moc [1|2] (mở cưỡng bức)
 *  | play <0-8> [ô] | khoidong
 */
#include <HubClient.h>
#include <Preferences.h>
#include <LittleFS.h>
#include <vector>
#include <algorithm>
#include <time.h>
#include <ShowerLink.h>
#include "gateway_config.h"
#include "gateway_audio.h"
#include "oled.h"

#define FW_NAME "shower-gateway"
#define FW_VERSION "2.0.0"
using namespace sl;

HubClient hub;
bool hubOk = false;
Preferences prefs;
MiniOled oled;
char bootId[9];
bool pushNow = false;

// ---------------------------------------------------------------- cấu hình ----
struct Setup {
  uint8_t room = 1, channel = 1, doors = 1;
  String key = "doi-khoa-phong-nay";
  bool relayHigh = RELAY_ACTIVE_HIGH_DEFAULT;
} su;
bool defaultKey = false;
uint8_t key[32];

float targetL = DEF_TARGET_L, nopresS = DEF_NOPRES_S, sessionEndS = DEF_SESSION_END_S, failRepeatS = DEF_FAIL_REPEAT_S,
      doorOpenS = DEF_DOOR_OPEN_S, doorAlarmS = DEF_DOOR_ALARM_S, sprayS = DEF_SPRAY_S, soapMinS = DEF_SOAP_MIN_S,
      volumePct = DEF_VOLUME, grpCountdownS = DEF_GRP_COUNTDOWN_S, grpGapS = DEF_GRP_GAP_S, grpNeedPass = DEF_GRP_NEED_PASS,
      grpOutCount = DEF_GRP_OUT_COUNT, grpReleaseS = DEF_GRP_RELEASE_S, c2Enabled = DEF_C2_ENABLED, c2HoldS = DEF_C2_HOLD_S,
      c2Off1From = DEF_C2_OFF1_FROM, c2Off1To = DEF_C2_OFF1_TO, c2Off2From = DEF_C2_OFF2_FROM, c2Off2To = DEF_C2_OFF2_TO,
      utcOffsetH = DEF_UTC_OFFSET_H;
uint8_t cfgVer = 1;
bool c2OnNow = true;

struct CfgItem { const char *key, *pref; float *var, lo, hi; bool node; bool hhmm; };
static const CfgItem CFG_ITEMS[] = {
  {"target_l", "targetL", &targetL, 1, 200, true, false},
  {"nopres_s", "nopres", &nopresS, 0.5f, 60, true, false},
  {"session_end_s", "sessend", &sessionEndS, 5, 600, true, false},
  {"fail_repeat_s", "failrep", &failRepeatS, 3, 120, true, false},
  {"door_open_s", "dooropen", &doorOpenS, 1, 30, false, false},
  {"door_alarm_s", "dooralarm", &doorAlarmS, 0, 600, false, false},
  {"spray_s", "spray", &sprayS, 3, 60, true, false},
  {"soap_min_s", "soapmin", &soapMinS, 1, 60, true, false},
  {"volume", "volume", &volumePct, 10, 100, false, false},
  {"grp_countdown_s", "grpcd", &grpCountdownS, 10, 3600, false, false},
  {"grp_gap_s", "grpgap", &grpGapS, 10, 1800, false, false},
  {"grp_need_pass", "grpneed", &grpNeedPass, 0, 1, false, false},
  {"grp_out_count", "grpout", &grpOutCount, 0, 1, false, false},
  {"grp_release_s", "grprel", &grpReleaseS, 10, 3600, false, false},
  {"c2_enabled", "c2en", &c2Enabled, 0, 1, true, false},
  {"c2_hold_s", "c2hold", &c2HoldS, 1, 60, true, false},
  {"c2_off1_from", "c2o1f", &c2Off1From, 0, 2359, false, true},
  {"c2_off1_to", "c2o1t", &c2Off1To, 0, 2359, false, true},
  {"c2_off2_from", "c2o2f", &c2Off2From, 0, 2359, false, true},
  {"c2_off2_to", "c2o2t", &c2Off2To, 0, 2359, false, true},
  {"utc_offset_h", "utcoff", &utcOffsetH, -12, 14, false, false},
};
static inline uint32_t sec2ms(float v) { return (uint32_t)(v * 1000.0f + 0.5f); }
static float r1(float v) { return roundf(v * 10) / 10; }

static Cfg nodeCfg() {
  Cfg c = {};
  c.ver = cfgVer;
  c.c2On = c2OnNow;
  c.c2Hold_s = (uint8_t)c2HoldS;
  c.target_dl = (uint16_t)(targetL * 10 + 0.5f);
  c.nopres_ds = (uint16_t)(nopresS * 10 + 0.5f);
  c.sessionEnd_s = (uint16_t)sessionEndS;
  c.failRepeat_s = (uint16_t)failRepeatS;
  c.spray_ds = (uint16_t)(sprayS * 10 + 0.5f);
  c.soapMin_ds = (uint16_t)(min(soapMinS, sprayS) * 10 + 0.5f);
  return c;
}

// ------------------------------------------------- hàng đợi sự kiện lên Hub (flash) ----
bool fsOk = false;
std::vector<uint32_t> fsq;          // số thứ tự các file /q/<n> chờ gửi (cũ trước)
std::vector<String> ramq;           // dùng khi flash lỗi
uint32_t fsqNext = 1, evSeq = 0;
String inflightKey;
uint32_t inflightMs = 0;

static String qPath(uint32_t n) { return "/q/" + String(n); }

static bool timeSynced() { return time(nullptr) > 1700000000; }

// Ghi sự kiện chờ gửi Hub. "key" là sid (lượt tắm) hoặc eid (sự kiện khác) để khớp event_ack.
static void hubQueue(JsonDocument &d) {
  String id = String(bootId) + "-" + String(++evSeq);
  if (d["kind"] == "shower_session") d["sid"] = id; else d["eid"] = id;
  uint32_t ago = d["ago_s"] | 0;
  if (timeSynced()) d["_ep"] = (uint32_t)time(nullptr) - ago;
  d["_bt"] = bootId;
  d["_ms"] = millis() - ago * 1000UL;
  d.remove("ago_s");
  String s;
  serializeJson(d, s);
  if (fsOk) {
    while (fsq.size() >= FSQ_MAX) { LittleFS.remove(qPath(fsq.front())); fsq.erase(fsq.begin()); }
    File f = LittleFS.open(qPath(fsqNext), "w");
    if (f && f.print(s) == s.length()) { f.close(); fsq.push_back(fsqNext++); pushNow = true; return; }
    if (f) f.close();
    Serial.println("[fsq] ghi flash loi, giu trong RAM");
  }
  if (ramq.size() >= 100) ramq.erase(ramq.begin());
  ramq.push_back(s);
}

static size_t hubQueued() { return fsq.size() + ramq.size(); }

static void fsqBegin() {
  fsOk = LittleFS.begin(true);   // phân vùng "spiffs" (~10 MB) của bảng 16MB
  if (!fsOk) { Serial.println("[fsq] LittleFS LOI: su kien chi giu trong RAM"); return; }
  LittleFS.mkdir("/q");
  File dir = LittleFS.open("/q");
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
    String n = f.name();
    n = n.substring(n.lastIndexOf('/') + 1);
    uint32_t v = n.toInt();
    if (v) fsq.push_back(v);
    f.close();
  }
  std::sort(fsq.begin(), fsq.end());
  if (!fsq.empty()) fsqNext = fsq.back() + 1;
  Serial.printf("[fsq] LittleFS OK, %u su kien cho gui Hub (dung %u/%u KB)\n", (unsigned)fsq.size(),
                (unsigned)(LittleFS.usedBytes() / 1024), (unsigned)(LittleFS.totalBytes() / 1024));
}

static void hubFlush(uint32_t now) {
  if (!hubOk || !hub.connected() || !hubQueued()) return;
  if (inflightKey.length() && now - inflightMs < HUB_RESEND_MS) return;
  String s;
  bool fromFs = !ramq.size() && !fsq.empty();
  if (fromFs) {
    File f = LittleFS.open(qPath(fsq.front()), "r");
    if (!f) { fsq.erase(fsq.begin()); return; }
    s = f.readString();
    f.close();
  } else s = ramq.front();
  JsonDocument d;
  if (deserializeJson(d, s)) {   // hỏng: bỏ
    if (fromFs) { LittleFS.remove(qPath(fsq.front())); fsq.erase(fsq.begin()); } else ramq.erase(ramq.begin());
    return;
  }
  uint32_t ago = 0;
  if (!d["_ep"].isNull() && timeSynced()) ago = (uint32_t)time(nullptr) - d["_ep"].as<uint32_t>();
  else if (d["_bt"] == bootId) ago = (now - d["_ms"].as<uint32_t>()) / 1000;
  if (ago > 30 * 86400) ago = 0;
  d.remove("_ep"); d.remove("_bt"); d.remove("_ms");
  d["ago_s"] = ago;
  if (d["kind"] == "shower_session") d["ended_ago_s"] = ago;
  d["type"] = "event";
  if (hub.sendJson(d)) {
    inflightKey = d["sid"].isNull() ? d["eid"].as<String>() : d["sid"].as<String>();
    inflightMs = now;
  }
}

static void hubAck(const String &k) {
  if (!k.length() || k != inflightKey) return;
  inflightKey = "";
  if (ramq.size()) ramq.erase(ramq.begin());
  else if (!fsq.empty()) { LittleFS.remove(qPath(fsq.front())); fsq.erase(fsq.begin()); }
  inflightMs = 0;   // gửi tiếp ngay
}

// ------------------------------------------------------------------ node ----
struct Node {
  bool used = false, hasStatus = false, offlineNotified = false;
  uint8_t id = 0, role = 0, group = 1;
  uint8_t mac[6] = {0};
  uint32_t nonce = 0, lastSeq = 0, lastSeenMs = 0, lastHelloMs = 0, lastNackMs = 0, lastCfgMs = 0;
  uint16_t seenEid[16] = {0};
  uint8_t seenRes[16] = {0}, seenIdx = 0;
  Status st = {};
  char fw[12] = "";
  bool online(uint32_t now) const { return used && now - lastSeenMs < NODE_ONLINE_MS; }
};
Node nodes[MAX_NODES + 1];
uint32_t gwSeq = 0;
uint8_t cmdId = 0, setupId = 0;
uint8_t pkt[MAX_PKT];

static size_t buildFor(const Node &n, uint8_t type, const void *pl, uint16_t len, uint32_t nonceOverride = 0) {
  Hdr *h = (Hdr *)pkt;
  h->magic = MAGIC; h->ver = VER; h->type = type; h->role = ROLE_GW; h->room = su.room; h->node = n.id;
  h->len = len;
  h->nonce = nonceOverride ? nonceOverride : n.nonce;
  h->seq = ++gwSeq;
  memcpy(pkt + sizeof(Hdr), pl, len);
  return seal(pkt, key);
}
static void sendTo(const Node &n, uint8_t type, const void *pl, uint16_t len) {
  size_t k = buildFor(n, type, pl, len);
  send(BCAST, pkt, k);
}

static uint8_t gwFlags(uint32_t) { return hubOk && hub.connected() ? GW_HUB_ONLINE : 0; }

// ------------------------------------------------------- chu kỳ nhóm (cửa T1) ----
enum CycState : uint8_t { CY_IDLE, CY_ACTIVE, CY_RELEASED };
enum : uint8_t { BLK_NONE, BLK_WAIT, BLK_BUSY, BLK_FAIL, BLK_SHORT };
static const char *CY_NAME[] = {"cho", "dang_tam", "mo_cua"};
static const char *BLK_NAME[] = {"", "cho_het_gio", "o_dang_tam", "o_loi", "thieu_luot"};
struct Cycle {
  CycState state = CY_IDLE;
  uint16_t in = 0, out = 0, passes = 0, fails = 0, late = 0, noC1 = 0;
  uint32_t pending = 0;          // bit n = ô n đang lỗi / bỏ dở (phải tắm lại tới khi đạt)
  uint32_t startMs = 0, lastC1Ms = 0, timerMs = 0, releaseMs = 0, lastHoldMs = 0, outDoneMs = 0;
  bool forced = false, nextSaid = false;
  uint8_t alarmFor = BLK_NONE;   // lý do đã báo Hub (báo lại khi lý do đổi)
  uint8_t block = BLK_NONE;
} cyc[2];
uint32_t redUntil = 0, beepUntil = 0, beepPattern = 0;
static void beep(uint32_t ms) { beepUntil = millis() + ms; }
static uint8_t cycOf(uint8_t group) { return su.doors > 1 && group == 2 ? 1 : 0; }

static String stallList(uint32_t mask) {
  String s;
  for (uint8_t i = 1; i <= MAX_NODES; i++) if (mask & (1UL << i)) { if (s.length()) s += ","; s += String(i); }
  return s;
}

static void cycStart(Cycle &c, uint32_t now) {
  c = Cycle();
  c.state = CY_ACTIVE;
  c.startMs = c.timerMs = now;
  c.block = BLK_WAIT;
}

// Kết thúc chu kỳ: ghi bản ghi lên Hub, khóa T1
static void cycFinish(uint8_t k, uint32_t now, const char *why) {
  Cycle &c = cyc[k];
  if (c.state == CY_IDLE) return;
  JsonDocument d;
  d["kind"] = "group_cycle";
  d["door"] = k + 1;
  d["in"] = c.in;
  d["out"] = c.out;
  d["passes"] = c.passes;
  d["fails"] = c.fails;
  d["late"] = c.late;
  if (c.noC1) d["no_c1"] = c.noC1;
  d["forced"] = c.forced;
  d["released"] = c.releaseMs != 0;
  d["wait_s"] = ((c.releaseMs ? c.releaseMs : now) - c.startMs) / 1000;
  d["duration_s"] = (now - c.startMs) / 1000;
  if (c.pending) d["stalls_fail"] = stallList(c.pending);
  d["end"] = why;
  hubQueue(d);
  Serial.printf("[nhom %u] KET THUC chu ky (%s): vao %u, ra %u, dat %u, loi %u%s\n", k + 1, why, c.in, c.out, c.passes, c.fails,
                c.forced ? ", MO CUONG BUC" : "");
  c = Cycle();
  pushNow = true;
}

static void cycRelease(uint8_t k, uint32_t now, bool forced) {
  Cycle &c = cyc[k];
  c.state = CY_RELEASED;
  c.releaseMs = now;
  c.forced = forced;
  c.block = BLK_NONE;
  Serial.printf("[nhom %u] MO CUA T1%s: vao %u, dat %u\n", k + 1, forced ? " (cuong buc)" : "", c.in, c.passes);
  beep(300);
  audioSay(GS_GROUP_OPEN);
  pushNow = true;
}

// Một người qua C1 (trạm xà phòng) của nhóm k
static void cycC1(uint8_t k, uint32_t now) {
  Cycle &c = cyc[k];
  if (c.state == CY_RELEASED) cycFinish(k, now, c.out >= c.in ? "ra_du" : "nhom_moi");
  if (c.state == CY_IDLE) cycStart(c, now);
  else if (c.in && now - c.lastC1Ms > sec2ms(grpGapS)) {
    c.late++;
    Serial.printf("[nhom %u] nguoi vao muon (cach nguoi truoc %lu s)\n", k + 1, (unsigned long)((now - c.lastC1Ms) / 1000));
  }
  c.in++;
  c.lastC1Ms = c.timerMs = now;
  c.block = BLK_WAIT;
  c.alarmFor = BLK_NONE;
  Serial.printf("[nhom %u] C1: %u nguoi, T1 khoa, dem nguoc %.0f s\n", k + 1, c.in, grpCountdownS);
  pushNow = true;
}

// Ô tắm của nhóm đang tắm dở (đang tắm hoặc đang KHÔNG ĐẠT)
static bool groupBusy(uint8_t k, uint32_t now);

static void cycLoop(uint32_t now) {
  for (uint8_t k = 0; k < su.doors; k++) {
    Cycle &c = cyc[k];
    if (c.state == CY_ACTIVE) {
      bool timeUp = now - c.timerMs >= sec2ms(grpCountdownS);
      uint8_t b = !timeUp ? BLK_WAIT : c.pending ? BLK_FAIL : groupBusy(k, now) ? BLK_BUSY
                : (grpNeedPass >= 0.5f && c.passes < c.in) ? BLK_SHORT : BLK_NONE;
      if (b != c.block) { c.block = b; pushNow = true; }
      if (b == BLK_NONE) { cycRelease(k, now, false); continue; }
      if (b == BLK_FAIL || b == BLK_SHORT) {   // hết giờ mà còn ô lỗi / thiếu lượt đạt (ô đang tắm dở thì chỉ chờ)
        redUntil = now + 1000;
        bool fresh = c.alarmFor != b;
        if (fresh) {
          c.alarmFor = b;
          JsonDocument d;
          d["kind"] = "group_alarm";
          d["door"] = k + 1;
          d["reason"] = BLK_NAME[b];
          d["in"] = c.in;
          d["passes"] = c.passes;
          if (c.pending) d["stalls"] = stallList(c.pending);
          hubQueue(d);
          Serial.printf("[nhom %u] HET GIO nhung chua mo: %s (vao %u, dat %u, o loi %s)\n", k + 1, BLK_NAME[b], c.in, c.passes,
                        stallList(c.pending).c_str());
        }
        if (fresh || now - c.lastHoldMs > 30000) {
          c.lastHoldMs = now;
          beepPattern = now;
          audioSay(b == BLK_SHORT ? GS_GROUP_SHORT : GS_GROUP_HOLD);
        }
      }
    } else if (c.state == CY_RELEASED) {
      bool outDone = grpOutCount >= 0.5f && c.out >= c.in && c.in;
      bool timeout = now - c.releaseMs >= sec2ms(grpReleaseS);
      if ((outDone || timeout) && !c.nextSaid) {
        c.nextSaid = true;
        c.outDoneMs = now;
        audioSay(GS_GROUP_NEXT);
        beepPattern = now;
      }
      if (c.outDoneMs && now - c.outDoneMs > 3000) cycFinish(k, now, outDone ? "ra_du" : "het_gio");
    }
  }
}

// ------------------------------------------------------------- sự kiện từ node ----
static bool groupBusy(uint8_t k, uint32_t now) {
  for (auto &n : nodes)
    if (n.used && n.role == ROLE_STALL && cycOf(n.group) == k && n.online(now) && n.hasStatus && (n.st.state == 1 || n.st.state == 3))
      return true;
  return false;
}

static uint8_t onStallEvent(Node &n, const Evt &e, uint32_t now) {
  bool fresh = e.age_s <= STALE_ANNOUNCE_S;
  Cycle &c = cyc[cycOf(n.group)];
  uint32_t bit = 1UL << n.id;
  switch (e.kind) {
    case EV_FAIL: {
      Serial.printf("[o%u] KHONG DAT\n", n.id);
      if (fresh) audioSay(GS_FAIL, n.id);
      if (c.state == CY_ACTIVE) { c.fails++; c.pending |= bit; pushNow = true; }
      JsonDocument d;
      d["kind"] = "stall_fail";
      d["stall"] = n.id;
      d["nopres_s"] = e.value_ds / 10.0f;
      d["ago_s"] = e.age_s;
      hubQueue(d);
      return 1;
    }
    case EV_PASS:
      Serial.printf("[o%u] DAT (%.1f L)\n", n.id, e.water_dl / 10.0f);
      if (fresh) audioSay(GS_PASS, n.id);
      if (c.state == CY_ACTIVE) c.passes++;
      if (c.pending & bit) Serial.printf("[o%u] da tam lai DAT => xoa loi\n", n.id);
      c.pending &= ~bit;
      pushNow = true;
      return 1;
    case EV_SESSION: {
      static const char *RES[] = {"chua_dat", "dat", "khong_dat", "chua_dat"};
      if (e.result != 1 && c.state == CY_ACTIVE) { c.pending |= bit; pushNow = true; }
      JsonDocument d;
      d["kind"] = "shower_session";
      d["stall"] = n.id;
      d["result"] = RES[e.result <= 3 ? e.result : 0];
      d["water_l"] = e.water_dl / 10.0f;
      d["target_l"] = e.target_dl / 10.0f;
      d["fails"] = e.fails;
      d["duration_s"] = e.duration_s;
      if (n.group > 1 || su.doors > 1) d["group"] = n.group;
      d["ago_s"] = e.age_s;
      hubQueue(d);
      return 1;
    }
    case EV_SAY:
      if (!fresh) return 1;
      if (e.arg == SAY_FAIL_REPEAT) audioSay(GS_FAIL, n.id);
      else if (e.arg == SAY_SOAP_LOW) audioSay(GS_SOAP_LOW);
      return 1;
    case EV_C1:
      Serial.printf("[xp%u] C1: 1 nguoi vao\n", n.id);
      if (e.age_s <= 600) cycC1(cycOf(n.group), now);   // sự kiện quá cũ (mất liên lạc lâu) thì bỏ
      return 1;
    case EV_C2:
      Serial.printf("[xp%u] C2: nguoi di ra\n", n.id);
      return 1;
    case EV_SOAP_DONE:
      Serial.printf("[xp%u] phun %.1f s => %s\n", n.id, e.value_ds / 10.0f, e.result ? "DU" : "CHUA DU");
      if (fresh && e.result) audioSay(GS_SOAP_OK);
      return 1;
    case EV_SOAP_LEVEL: {
      Serial.printf("[xp%u] muc binh: %s\n", n.id, e.arg ? "SAP HET" : "binh thuong");
      if (e.arg) n.st.flags |= F_LEVEL_LOW; else n.st.flags &= ~F_LEVEL_LOW;
      JsonDocument d;
      d["kind"] = "soap_low";
      d["station"] = n.id;
      d["low"] = e.arg != 0;
      d["ago_s"] = e.age_s;
      hubQueue(d);
      pushNow = true;
      return 1;
    }
  }
  return 1;
}

static void nodeLinkEvent(Node &n, bool online) {
  JsonDocument d;
  d["kind"] = "node_link";
  d["node"] = n.id;
  d["role"] = n.role == ROLE_SOAP ? "xaphong" : "o";
  d["online"] = online;
  hubQueue(d);
}

static void handleRx(const Rx &r, uint32_t now) {
  const Hdr *h = verify(r.data, r.len, key, su.room);
  if (!h || h->role == ROLE_GW || h->node < 1 || h->node > MAX_NODES) return;
  Node &n = nodes[h->node];
  if (h->type == M_HELLO) {
    const Hello *hl = payload<Hello>(h);
    if (!hl || (n.used && now - n.lastHelloMs < 500)) return;
    bool isNew = !n.used || n.role != h->role;
    if (n.used && n.role != h->role) Serial.printf("[node] CANH BAO: so %u doi vai tro\n", h->node);
    n.used = true;
    n.id = h->node;
    n.role = h->role;
    n.group = hl->group == 2 ? 2 : 1;
    memcpy(n.mac, r.mac, 6);
    strlcpy(n.fw, hl->fw, sizeof(n.fw));
    n.nonce = esp_random() | 1;
    n.lastSeq = 0;
    n.lastHelloMs = n.lastSeenMs = now;
    memset(n.seenEid, 0, sizeof(n.seenEid));
    n.hasStatus = false;
    Welcome w = {hl->rnd, n.nonce, sl::channel()};
    sendTo(n, M_WELCOME, &w, sizeof(w));
    Serial.printf("[node] %s so %u (nhom %u, fw %s) %s ket noi\n", n.role == ROLE_SOAP ? "tram xa phong" : "o tam", n.id,
                  n.group, n.fw, macStr(r.mac).c_str());
    if (n.offlineNotified) { n.offlineNotified = false; nodeLinkEvent(n, true); }
    if (isNew) pushNow = true;
    return;
  }
  if (!n.used || h->nonce != n.nonce || h->role != n.role) {   // không nhận ra phiên: bảo node chào lại
    if (now - n.lastNackMs > 500) {
      n.lastNackMs = now;
      Nack k = {h->nonce, h->seq};
      Node tmp;
      tmp.id = h->node;
      size_t len = buildFor(tmp, M_NACK, &k, sizeof(k), h->nonce ? h->nonce : 1);
      send(BCAST, pkt, len);
    }
    return;
  }
  if (h->seq <= n.lastSeq) return;   // phát lại
  n.lastSeq = h->seq;
  n.lastSeenMs = now;
  if (h->type == M_STATUS) {
    const Status *s = payload<Status>(h);
    if (!s) return;
    bool changed = !n.hasStatus || s->state != n.st.state || s->flags != n.st.flags || s->count != n.st.count;
    if (n.role == ROLE_STALL && n.hasStatus && s->state == 1 && n.st.state != 1) {   // ô bắt đầu tắm (hoặc tắm lại)
      uint8_t k = cycOf(n.group);
      Cycle &c = cyc[k];
      if (c.state == CY_IDLE) {   // có người tắm mà C1 không đếm: mở chu kỳ (số vào = 0) để vẫn giữ cửa tới khi đạt
        cycStart(c, now);
        c.noC1++;
        Serial.printf("[nhom %u] o %u bat dau tam khi chua co ai qua C1 => mo chu ky\n", k + 1, n.id);
      } else if (c.state == CY_ACTIVE && (c.pending & (1UL << n.id))) {
        c.timerMs = now;   // ô lỗi tắm lại: đếm ngược tính lại từ lúc này
        Serial.printf("[nhom %u] o %u tam lai => dem nguoc tinh lai\n", k + 1, n.id);
      }
    }
    n.st = *s;
    n.hasStatus = true;
    if (changed) pushNow = true;
    Ack a = {0, 0, gwFlags(now)};
    sendTo(n, M_ACK, &a, sizeof(a));
    if (s->cfgVer != cfgVer && now - n.lastCfgMs > 1000) {
      n.lastCfgMs = now;
      Cfg c = nodeCfg();
      sendTo(n, M_CFG, &c, sizeof(c));
    }
    return;
  }
  if (h->type == M_EVT) {
    const Evt *e = payload<Evt>(h);
    if (!e || !e->eid) return;
    uint8_t res = 0;
    bool dup = false;
    for (int i = 0; i < 16; i++) if (n.seenEid[i] == e->eid) { dup = true; res = n.seenRes[i]; break; }
    if (!dup) {
      res = onStallEvent(n, *e, now);
      n.seenEid[n.seenIdx] = e->eid;
      n.seenRes[n.seenIdx] = res;
      n.seenIdx = (n.seenIdx + 1) % 16;
    }
    Ack a = {e->eid, res, gwFlags(now)};
    sendTo(n, M_ACK, &a, sizeof(a));
  }
}

static void sendCmd(uint8_t role, uint8_t id, uint8_t cmd, uint16_t arg) {
  CmdMsg c = {++cmdId, cmd, arg};
  uint32_t now = millis();
  for (auto &n : nodes)
    if (n.online(now) && n.role == role && (!id || n.id == id))
      for (int k = 0; k < 2; k++) sendTo(n, M_CMD, &c, sizeof(c));
}

// Radar RD-03 của node (chỉ khi node nối được UART radar)
static void addRadarTele(JsonObject t, const String &px, const Status &st) {
  bool uart = st.rdFlags & RDF_UART;
  t[px + "rd_uart"] = uart;
  if (!uart) return;
  t[px + "rd_min"] = st.rdMin;
  t[px + "rd_max"] = st.rdMax;
  t[px + "rd_sens"] = st.rdSens;
  t[px + "rd_delay"] = st.rdDelay;
  t[px + "rd_dist_cm"] = st.rdDist_cm;
  t[px + "rd_cal"] = (st.rdFlags & RDF_CALIBRATING) ? (int)st.rdCal : -1;
  t[px + "rd_cal_err"] = (st.rdFlags & RDF_CAL_ERR) != 0;
  t[px + "rd_calibrated"] = (st.rdFlags & RDF_CALIBRATED) != 0;
}

// Cài đặt phần cứng của một node từ Hub: lệnh node_setup {node, new_node, group, radar_high, level_gnd_low, pulses_per_l}
static bool nodeSetup(JsonObject p, String &msg) {
  uint32_t now = millis();
  int id = p["node"] | 0;
  if (id < 1 || id > MAX_NODES || !nodes[id].online(now)) { msg = "node " + String(id) + " khong ket noi"; return false; }
  Node &n = nodes[id];
  if (!++setupId) ++setupId;
  SetupMsg m = {setupId, 0xFF, 0xFF, 0xFF, 0xFF, 0, 0xFF, 0xFF, 0xFF, 0xFF, RDA_NONE};
  int nn = p["new_node"] | 0;
  if (nn && nn != id) {
    if (nn < 1 || nn > MAX_NODES) { msg = "so moi 1-30"; return false; }
    if (nodes[nn].online(now)) { msg = "so " + String(nn) + " dang duoc node khac dung"; return false; }
    m.newNode = nn;
  }
  if (!p["group"].isNull()) { int g = p["group"]; if (g != 1 && g != 2) { msg = "nhom 1|2"; return false; } m.group = g; }
  if (!p["radar_high"].isNull()) m.radarHigh = p["radar_high"].as<bool>();
  if (!p["level_gnd_low"].isNull()) m.levelGndLow = p["level_gnd_low"].as<bool>();
  if (!p["pulses_per_l"].isNull()) {
    float v = p["pulses_per_l"] | 0.0f;
    if (v < 50 || v > 5000) { msg = "xung/lit 50-5000"; return false; }
    m.ppl_x10 = (uint16_t)(v * 10 + 0.5f);
  }
  // Radar RD-03 (node nối UART): cổng gần/xa 0-15, độ nhạy 1-10, giữ 0-254 s, hiệu chỉnh / trả ngưỡng gốc
  if (!p["radar_min_gate"].isNull()) { int v = p["radar_min_gate"]; if (v < 0 || v > 15) { msg = "cong gan 0-15"; return false; } m.rdMin = v; }
  if (!p["radar_max_gate"].isNull()) { int v = p["radar_max_gate"]; if (v < 0 || v > 15) { msg = "cong xa 0-15"; return false; } m.rdMax = v; }
  if (!p["radar_sens"].isNull()) { int v = p["radar_sens"]; if (v < 1 || v > 10) { msg = "do nhay 1-10"; return false; } m.rdSens = v; }
  if (!p["radar_delay_s"].isNull()) { int v = p["radar_delay_s"]; if (v < 0 || v > 254) { msg = "giu 0-254 s"; return false; } m.rdDelay = v; }
  String act = p["radar_action"] | "";
  if (act == "calib") m.rdAction = RDA_CALIBRATE; else if (act == "factory") m.rdAction = RDA_FACTORY;
  else if (act.length()) { msg = "radar_action calib|factory"; return false; }
  for (int k = 0; k < 3; k++) sendTo(n, M_SETUP, &m, sizeof(m));
  if (m.newNode != 0xFF || (m.group != 0xFF && m.group != n.group)) {   // node sẽ khởi động lại và chào bằng số mới
    Serial.printf("[node] so %u -> so %u, nhom %u (khoi dong lai)\n", id, m.newNode != 0xFF ? m.newNode : id, m.group != 0xFF ? m.group : n.group);
    if (m.newNode != 0xFF) n = Node();
  }
  pushNow = true;
  return true;
}

static void nodesLoop(uint32_t now) {
  Rx r;
  while (recv(r)) handleRx(r, now);
  for (auto &n : nodes) {
    if (!n.used) continue;
    bool off = now - n.lastSeenMs > NODE_OFFLINE_NOTIFY_MS;
    if (off && !n.offlineNotified) {
      n.offlineNotified = true;
      Serial.printf("[node] so %u MAT KET NOI\n", n.id);
      nodeLinkEvent(n, false);
      pushNow = true;
    }
  }
}

// ------------------------------------------------------------- cửa từ T1 ----
struct Door {
  uint8_t no = 1;
  bool reedOpen = false, reedSeenClosed = false, alarmSent = false, btnPrev = false;
  uint8_t mode = 0;                  // 0 tự động (theo chu kỳ nhóm), 1 luôn mở, 2 khóa (chỉ nút bên trong mở được)
  uint32_t openUntil = 0, openSinceMs = 0, lastAjarSayMs = 0, reedChangedMs = 0;
  bool reedRaw = false;
  bool outRaw = false, outState = false;
  uint32_t outChangedMs = 0, outLastMs = 0;
} doors[2];
static const char *DOOR_MODE[] = {"auto", "open", "locked"};

static void doorUnlock(Door &d, float sec) {
  d.openUntil = millis() + sec2ms(sec);
  if (!d.openUntil) d.openUntil = 1;
  pushNow = true;
}

static bool doorUnlocked(const Door &d, uint32_t now) {
  return d.mode == 1 || (d.openUntil && (int32_t)(d.openUntil - now) > 0) || (d.mode == 0 && cyc[d.no - 1].state == CY_RELEASED);
}

// Một người đi ra qua T1 (cảm biến đếm hoặc giả lập)
static void doorOut(uint8_t k) {
  Cycle &c = cyc[k];
  if (c.state != CY_RELEASED) { Serial.printf("[cua %u] cam bien ra: bo qua (chua mo cua)\n", k + 1); return; }
  c.out++;
  Serial.printf("[cua %u] 1 nguoi ra (%u/%u)\n", k + 1, c.out, c.in);
  pushNow = true;
}

static void doorsBegin() {
  pinMode(PIN_BUZZER, OUTPUT);
  pinMode(PIN_LED_GREEN, OUTPUT);
  pinMode(PIN_LED_RED, OUTPUT);
  for (uint8_t i = 0; i < su.doors; i++) {
    Door &d = doors[i];
    d.no = i + 1;
    d.mode = prefs.getUChar(i ? "door2mode" : "door1mode", 0);
    if (d.mode > 2) d.mode = 0;
    const DoorPins &p = DOOR_PINS[i];
    pinMode(p.relay, OUTPUT);
    digitalWrite(p.relay, su.relayHigh ? LOW : HIGH);
    pinMode(p.reed, INPUT_PULLUP);
    pinMode(p.button, INPUT_PULLUP);
    pinMode(p.out, INPUT_PULLUP);
    Serial.printf("[cua %u] relay GPIO%u, reed GPIO%u, nut GPIO%u, dem ra GPIO%u, che do %s\n", d.no, p.relay, p.reed, p.button,
                  p.out, DOOR_MODE[d.mode]);
  }
}

static void doorsLoop(uint32_t now) {
  bool anyOpen = false;
  for (uint8_t i = 0; i < su.doors; i++) {
    Door &d = doors[i];
    const DoorPins &p = DOOR_PINS[i];
    // nút mở bên trong (thoát ra): luôn mở được
    bool btn = digitalRead(p.button) == LOW;
    if (btn && !d.btnPrev) { Serial.printf("[cua %u] nut ben trong\n", d.no); doorUnlock(d, doorOpenS); }
    d.btnPrev = btn;
    if (d.openUntil && (int32_t)(d.openUntil - now) <= 0) { d.openUntil = 0; pushNow = true; }
    bool unlocked = doorUnlocked(d, now);
    digitalWrite(p.relay, unlocked == su.relayHigh ? HIGH : LOW);
    anyOpen |= unlocked;
    // cảm biến đếm người ra
    bool o = digitalRead(p.out) == LOW;
    if (o != d.outRaw) { d.outRaw = o; d.outChangedMs = now; }
    if (o != d.outState && now - d.outChangedMs >= OUT_DEBOUNCE_MS) {
      d.outState = o;
      if (o && grpOutCount >= 0.5f && now - d.outLastMs >= OUT_MIN_GAP_MS) { d.outLastMs = now; doorOut(i); }
    }
    // công tắc cửa (reed): chạm GND = cửa đóng. Chỉ báo động khi đã từng thấy cửa đóng (có lắp reed).
    bool raw = digitalRead(p.reed) == HIGH;
    if (raw != d.reedRaw) { d.reedRaw = raw; d.reedChangedMs = now; }
    if (raw != d.reedOpen && now - d.reedChangedMs > 80) {
      d.reedOpen = raw;
      pushNow = true;
      if (!raw) { d.reedSeenClosed = true; d.alarmSent = false; }
      else d.openSinceMs = now;
    }
    bool groupLeaving = cyc[i].state == CY_RELEASED;
    if (d.reedOpen && d.reedSeenClosed && doorAlarmS > 0 && d.mode != 1 && !groupLeaving && now - d.openSinceMs > sec2ms(doorAlarmS)) {
      if ((now / 500) % 4 == 0) beep(150);
      if (now - d.lastAjarSayMs > 20000) { d.lastAjarSayMs = now; audioSay(GS_DOOR_AJAR); }
      if (!d.alarmSent) {
        d.alarmSent = true;
        JsonDocument j;
        j["kind"] = "door_alarm";
        j["door"] = d.no == 1 ? "sach" : "sach2";
        j["open_s"] = (now - d.openSinceMs) / 1000;
        hubQueue(j);
        Serial.printf("[cua %u] CANH BAO cua mo qua lau\n", d.no);
      }
    }
  }
  // LED + còi: xanh = T1 mở; đỏ = chu kỳ đang giữ cửa vì ô lỗi / thiếu lượt đạt
  digitalWrite(PIN_LED_GREEN, anyOpen);
  bool red = redUntil && (int32_t)(redUntil - now) > 0;
  digitalWrite(PIN_LED_RED, red);
  bool patBeep = beepPattern && now - beepPattern < 900 && ((now - beepPattern) / 150) % 2 == 0;
  digitalWrite(PIN_BUZZER, patBeep || (beepUntil && (int32_t)(beepUntil - now) > 0));
}

// C2 bật/tắt theo khung giờ (giờ địa phương = UTC + utc_offset_h)
static bool inWindow(int nowMin, float from, float to) {
  int f = (int)from / 100 * 60 + (int)from % 100, t = (int)to / 100 * 60 + (int)to % 100;
  if (f == t) return false;
  return f < t ? (nowMin >= f && nowMin < t) : (nowMin >= f || nowMin < t);
}
static void c2Loop(uint32_t now) {
  static uint32_t last = 0;
  if (last && now - last < 5000) return;
  last = now;
  bool on = c2Enabled >= 0.5f;
  if (on && timeSynced()) {
    long t = (long)time(nullptr) + (long)(utcOffsetH * 3600);
    int m = (int)((t % 86400 + 86400) % 86400 / 60);
    if (inWindow(m, c2Off1From, c2Off1To) || inWindow(m, c2Off2From, c2Off2To)) on = false;
  }
  if (on != c2OnNow) {
    c2OnNow = on;
    cfgVer = cfgVer == 255 ? 1 : cfgVer + 1;   // node nhận Cfg mới ở lần gửi trạng thái kế tiếp
    Serial.printf("[c2] %s\n", on ? "BAT" : "TAT (khung gio vao ca)");
    pushNow = true;
  }
}

// --------------------------------------------------------- OLED + telemetry ----
static const char STALL_CH[] = {'-', '~', 'D', 'X'};
static void updateOled(uint32_t now) {
  static uint32_t last = 0;
  if (!oled.ok() || now - last < 300) return;
  last = now;
  oled.clear();
  char b[48];
  int on = 0, all = 0;
  for (auto &n : nodes) if (n.used) { all++; if (n.online(now)) on++; }
  snprintf(b, sizeof(b), "P%u %s N%d/%d Q%u", su.room, !hubOk ? "--" : hub.connected() ? "HUB" : "...", on, all,
           (unsigned)min<size_t>(hubQueued(), 999));
  oled.text(0, 0, b);
  // 2 dòng trạng thái ô: 1 ký tự mỗi ô (- chờ, ~ đang tắm, D đạt, X không đạt, ? mất kết nối, . chưa có)
  for (int row = 0; row < 2; row++) {
    char line[22];
    int k = snprintf(line, sizeof(line), "%02d ", row * 15 + 1);
    for (int i = row * 15 + 1; i <= row * 15 + 15 && k < 21; i++) {
      Node &n = nodes[i];
      line[k++] = !n.used || n.role != ROLE_STALL ? '.' : !n.online(now) ? '?' : n.st.state < 4 ? STALL_CH[n.st.state] : '-';
    }
    line[k] = 0;
    oled.text(0, 8 + row * 8, line);
  }
  // dòng cuối: chu kỳ nhóm từng cửa: vào/đạt, thời gian còn lại hoặc lý do giữ cửa
  String s;
  for (uint8_t i = 0; i < su.doors; i++) {
    Cycle &c = cyc[i];
    if (i) s += " ";
    s += "T" + String(i + 1) + ":";
    if (c.state == CY_IDLE) s += doors[i].mode == 1 ? "MO" : "cho";
    else if (c.state == CY_RELEASED) s += "MO " + String(c.out) + "/" + String(c.in);
    else {
      s += String(c.passes) + "/" + String(c.in);
      if (c.block == BLK_WAIT) { uint32_t left = (sec2ms(grpCountdownS) - (now - c.timerMs)) / 1000; s += " " + String(left / 60) + ":" + (left % 60 < 10 ? "0" : "") + String(left % 60); }
      else s += c.block == BLK_FAIL ? " LOI" : c.block == BLK_SHORT ? " THIEU" : " ~";
    }
  }
  oled.text(0, 24, s.c_str());
  oled.show();
}

static void addTelemetry(JsonObject t) {
  uint32_t now = millis();
  t["room"] = su.room;
  t["target_l"] = r1(targetL);
  t["queued_events"] = hubQueued();
  t["c2_on"] = c2OnNow;
  JsonObject c = t["cfg"].to<JsonObject>();
  for (auto &it : CFG_ITEMS) c[it.key] = r1(*it.var);
  c["doors"] = su.doors;
  static const char *ST[] = {"cho", "dang_tam", "dat", "khong_dat"};
  static const char *SP[] = {"cho", "dang_phun", "da_phun"};
  for (auto &n : nodes) {
    if (!n.used) continue;
    bool on = n.online(now);
    if (n.role == ROLE_STALL) {
      String px = "o" + String(n.id) + "_";
      t[px + "online"] = on;
      t[px + "state"] = on && n.hasStatus && n.st.state < 4 ? ST[n.st.state] : "mat_ket_noi";
      t[px + "present"] = (n.st.flags & F_PRESENT) != 0;
      t[px + "flowing"] = (n.st.flags & F_FLOWING) != 0;
      t[px + "water_l"] = n.st.water_dl / 10.0f;
      t[px + "flow_lpm"] = n.st.flow_clpm / 100.0f;
      t[px + "fails"] = n.st.fails;
      t[px + "passes"] = n.st.count;
      t[px + "group"] = n.group;
      t[px + "pending"] = (cyc[cycOf(n.group)].pending & (1UL << n.id)) != 0;
      t[px + "radar_high"] = (n.st.setupFlags & SF_RADAR_HIGH) != 0;
      t[px + "ppl"] = n.st.ppl_x10 / 10.0f;
      addRadarTele(t, px, n.st);
    } else {
      String px = "xp" + String(n.id) + "_";
      t[px + "online"] = on;
      t[px + "state"] = on && n.hasStatus && n.st.state < 3 ? SP[n.st.state] : "mat_ket_noi";
      t[px + "level_low"] = (n.st.flags & F_LEVEL_LOW) != 0;
      t[px + "people"] = n.st.count;
      t[px + "c2"] = (n.st.flags & F_C2) != 0;
      t[px + "c2_count"] = n.st.fails;
      t[px + "group"] = n.group;
      t[px + "radar_high"] = (n.st.setupFlags & SF_RADAR_HIGH) != 0;
      t[px + "level_gnd_low"] = (n.st.setupFlags & SF_LEVEL_GND_LOW) != 0;
      addRadarTele(t, px, n.st);
    }
  }
  for (uint8_t i = 0; i < su.doors; i++) {
    Door &d = doors[i];
    String px = "d" + String(d.no) + "_";
    t[px + "mode"] = DOOR_MODE[d.mode];
    t[px + "unlocked"] = doorUnlocked(d, now);
    t[px + "open"] = d.reedOpen;
    Cycle &c = cyc[i];
    t[px + "grp_state"] = CY_NAME[c.state];
    t[px + "grp_in"] = c.in;
    t[px + "grp_out"] = c.out;
    t[px + "grp_pass"] = c.passes;
    t[px + "grp_fail"] = c.fails;
    t[px + "grp_late"] = c.late;
    uint32_t cd = sec2ms(grpCountdownS), el = now - c.timerMs;
    t[px + "grp_left_s"] = c.state == CY_ACTIVE && el < cd ? (cd - el + 999) / 1000 : 0;
    t[px + "grp_block"] = c.state == CY_ACTIVE ? BLK_NAME[c.block] : "";
    t[px + "grp_pending"] = stallList(c.pending);
  }
}

// ------------------------------------------------------------------ lệnh ----
static bool applyConfig(JsonObject p, String &msg) {
  for (auto &it : CFG_ITEMS) {   // kiểm tra hết trước, sai một mục thì không đổi gì
    if (p[it.key].isNull()) continue;
    float v = p[it.key] | -1.0f;
    if (v < it.lo || v > it.hi) { msg = String(it.key) + ": " + String(it.lo, 1) + "-" + String(it.hi, 0); return false; }
    if (it.hhmm && ((int)v % 100 > 59 || v != (int)v)) { msg = String(it.key) + ": gio phut dang HHMM"; return false; }
  }
  bool nodeChanged = false;
  for (auto &it : CFG_ITEMS) {
    if (p[it.key].isNull()) continue;
    float v = p[it.key].as<float>();
    if (v != *it.var && it.node) nodeChanged = true;
    *it.var = v;
    prefs.putFloat(it.pref, v);
  }
  if (nodeChanged) { cfgVer = cfgVer == 255 ? 1 : cfgVer + 1; prefs.putUChar("cfgver", cfgVer); }
  c2Loop(0);   // khung giờ C2 có thể vừa đổi
  audioSetVolume((uint8_t)volumePct);
  pushNow = true;
  return true;
}

static bool onCommand(const String &cmd, JsonObject p, String &msg) {
  if (cmd == "shower_config") return applyConfig(p, msg);
  if (cmd == "shower_target") {
    JsonDocument d;
    d["target_l"] = p["liters"] | 0.0f;
    return applyConfig(d.as<JsonObject>(), msg);
  }
  if (cmd == "shower_reset") { sendCmd(ROLE_STALL, p["stall"] | 0, CMD_RESET, 0); return true; }
  if (cmd == "node_setup") return nodeSetup(p, msg);
  if (cmd == "soap_prime") { sendCmd(ROLE_SOAP, p["station"] | 0, CMD_PRIME, p["s"] | 5); return true; }
  int dn = p["door"] | 1;
  if (dn < 1 || dn > su.doors) { if (cmd.startsWith("door") || cmd.startsWith("group")) { msg = "khong co cua " + String(dn); return false; } }
  Door &d = doors[constrain(dn, 1, 2) - 1];
  uint8_t k = constrain(dn, 1, 2) - 1;
  uint32_t now = millis();
  if (cmd == "door_open") { doorUnlock(d, doorOpenS); return true; }
  if (cmd == "door_mode") {
    String m = p["mode"] | "";
    int v = m == "auto" ? 0 : m == "open" ? 1 : m == "locked" ? 2 : -1;
    if (v < 0) { msg = "mode: auto|open|locked"; return false; }
    d.mode = v;
    prefs.putUChar(dn == 1 ? "door1mode" : "door2mode", v);
    pushNow = true;
    return true;
  }
  if (cmd == "group_release") {   // người quản lý mở cưỡng bức (Hub ghi nhật ký người bấm)
    if (cyc[k].state == CY_ACTIVE) cycRelease(k, now, true);
    else if (cyc[k].state == CY_IDLE) { doorUnlock(d, doorOpenS); msg = "khong co chu ky, mo cua " + String((int)doorOpenS) + " s"; }
    return true;
  }
  if (cmd == "group_clear") {     // xóa lỗi ô (vd cảm biến ô hỏng); stall 0 = mọi ô
    int st = p["stall"] | 0;
    if (st < 0 || st > MAX_NODES) { msg = "o 0-30"; return false; }
    cyc[k].pending &= st ? ~(1UL << st) : 0;
    pushNow = true;
    return true;
  }
  if (cmd == "group_reset") { cycFinish(k, now, "huy"); return true; }
  if (cmd == "group_sim") {       // giả lập cảm biến khi thử: c1 = 1 người qua C1, out = 1 người ra T1
    String w = p["sensor"] | "";
    if (w == "c1") cycC1(k, now); else if (w == "out") doorOut(k); else { msg = "sensor: c1|out"; return false; }
    return true;
  }
  if (cmd == "rgb") { hubLed(hub.cfg, p["r"] | 0, p["g"] | 0, p["b"] | 0); return true; }
  msg = "lenh khong ho tro";
  return false;
}

static void onHubMessage(const String &type, JsonDocument &d) {
  if (type != "event_ack") return;
  hubAck(d["sid"].isNull() ? d["eid"].as<String>() : d["sid"].as<String>());
}

static void printStatus() {
  uint32_t now = millis();
  Serial.printf("S3 phong %u, kenh %u, %u cua, khoa %s, fw %s | hub %s | cho gui %u\n", su.room, sl::channel(), su.doors,
                defaultKey ? "MAC DINH (hay doi!)" : "da dat", FW_VERSION,
                !hubOk ? "chua cau hinh" : hub.connected() ? "online" : "offline", (unsigned)hubQueued());
  Serial.printf("  muc %.1f L, khong nguoi %.1f s, ket thuc %.0f s | phun %.0f/%.0f s | dem nguoc %.0f s, cach %.0f s, can du luot %d, dem ra %d, mo toi da %.0f s | C2 %s\n",
                targetL, nopresS, sessionEndS, soapMinS, sprayS, grpCountdownS, grpGapS, grpNeedPass >= 0.5f, grpOutCount >= 0.5f,
                grpReleaseS, c2OnNow ? "BAT" : "TAT");
  for (uint8_t i = 0; i < su.doors; i++) {
    Cycle &c = cyc[i];
    Serial.printf("  nhom/cua %u: %s, vao %u, ra %u, dat %u, loi %u, o loi [%s]%s%s\n", i + 1, CY_NAME[c.state], c.in, c.out, c.passes,
                  c.fails, stallList(c.pending).c_str(), c.state == CY_ACTIVE ? ", " : "", c.state == CY_ACTIVE ? BLK_NAME[c.block] : "");
  }
  for (auto &n : nodes) {
    if (!n.used) continue;
    Serial.printf("  %s%-2u %s nhom %u %-6s nuoc %.1f L, fw %s, %s\n", n.role == ROLE_SOAP ? "xp" : "o ", n.id,
                  macStr(n.mac).c_str(), n.group, n.online(now) ? "online" : "OFF",
                  n.st.water_dl / 10.0f, n.fw, n.role == ROLE_SOAP ? ((n.st.flags & F_LEVEL_LOW) ? "BINH SAP HET" : "binh ok") : "");
  }
}

static void handleSerial() {
  static String line;
  while (Serial.available()) {
    char c = Serial.read();
    if (c != '\n' && c != '\r') { if (line.length() < 80) line += c; continue; }
    line.trim();
    if (!line.length()) continue;
    String cmd = line, arg;
    int s1 = line.indexOf(' ');
    if (s1 > 0) { cmd = line.substring(0, s1); arg = line.substring(s1 + 1); arg.trim(); }
    cmd.toLowerCase();
    bool restart = false;
    if (cmd == "khoa") {
      if (arg.length() >= 8 && arg.length() <= 63) { prefs.putString("key", arg); restart = true; }
      else Serial.println("Khoa phong 8-63 ky tu, nap GIONG HET vao moi node C3 cua phong");
    } else if (cmd == "phong" && arg.toInt() >= 1 && arg.toInt() <= 255) { prefs.putUChar("room", arg.toInt()); restart = true; }
    else if (cmd == "kenh" && arg.toInt() >= 1 && arg.toInt() <= 13) { prefs.putUChar("ch", arg.toInt()); restart = true; }
    else if (cmd == "socua" && (arg == "1" || arg == "2")) { prefs.putUChar("doors", arg.toInt()); restart = true; }
    else if (cmd == "rele" && (arg == "1" || arg == "0")) { prefs.putBool("relayHigh", arg == "1"); restart = true; }
    else if (cmd == "khoidong") restart = true;
    else if (cmd == "c1" || cmd == "ra" || cmd == "moc") {
      int dn = arg.length() ? arg.toInt() : 1;
      if (dn < 1 || dn > su.doors) Serial.println("Cua 1|2");
      else if (cmd == "c1") cycC1(dn - 1, millis());
      else if (cmd == "ra") doorOut(dn - 1);
      else if (cyc[dn - 1].state == CY_ACTIVE) cycRelease(dn - 1, millis(), true);
    } else if (cmd == "play") {
      int s2 = arg.indexOf(' ');
      int snd = (s2 > 0 ? arg.substring(0, s2) : arg).toInt();
      int stall = s2 > 0 ? arg.substring(s2 + 1).toInt() : 0;
      if (snd >= 0 && snd < GS_COUNT) audioSay((GwSound)snd, stall);
    } else if (cmd != "status" && cmd != "nodes") {
      Serial.println("Lenh: status | khoa <chuoi> | phong <n> | kenh <1-13> | socua 1|2 | rele 1|0"
                     " | c1 [1|2] | ra [1|2] | moc [1|2] | play <0-8> [o] | khoidong");
    }
    if (restart) { Serial.println("Da luu, khoi dong lai..."); delay(300); ESP.restart(); }
    printStatus();
    line = "";
  }
}

static void updateLed(uint32_t now) {
  static uint32_t keyv = 0xFFFFFFFF;
  if (!hubOk) return;
  bool anyFail = false, anyShower = false, anyOff = false;
  for (auto &n : nodes) {
    if (!n.used) continue;
    if (!n.online(now)) anyOff = true;
    else if (n.role == ROLE_STALL) { anyFail |= n.st.state == 3; anyShower |= n.st.state == 1; }
  }
  uint8_t r = 4, g = 4, b = 4;
  if (anyFail) { r = 40; g = 0; b = 0; }
  else if (anyOff) { r = 30; g = 15; b = 0; }
  else if (anyShower) { r = 0; g = 10; b = 40; }
  uint32_t k = (r << 16) | (g << 8) | b;
  if (k != keyv) { keyv = k; hubLed(hub.cfg, r, g, b); }
}

void setup() {
  Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(0);
#endif
  delay(200);
  Serial.println("\n=== He thong tam - bo trung tam S3 (ESP32 Hub) ===");
  cmdId = esp_random(); setupId = esp_random();   // sau khi khởi động lại, mã lệnh không trùng mã node vừa nhận
  snprintf(bootId, sizeof(bootId), "%08lx", (unsigned long)esp_random());
  prefs.begin("showergw", false);
  su.room = prefs.getUChar("room", 1);
  su.channel = prefs.getUChar("ch", 1);
  su.doors = prefs.getUChar("doors", 1) == 2 ? 2 : 1;
  su.key = prefs.getString("key", su.key);
  defaultKey = !prefs.isKey("key");
  su.relayHigh = prefs.getBool("relayHigh", RELAY_ACTIVE_HIGH_DEFAULT);
  for (auto &it : CFG_ITEMS) *it.var = prefs.getFloat(it.pref, *it.var);
  cfgVer = prefs.getUChar("cfgver", 1);
  deriveKey(su.key.c_str(), key);

  audioBegin();
  audioSetVolume((uint8_t)volumePct);
  Serial.printf("[oled] %s\n", oled.begin(OLED_SDA_PIN, OLED_SCL_PIN, OLED_ADDR) ? "OK" : "khong tim thay");
  fsqBegin();
  doorsBegin();

  hubOk = hub.begin(FW_NAME, FW_VERSION);   // đặt WiFi ở chế độ STA, nối router
  if (!hubOk) {
    Serial.printf("[hub] Chua co cau hinh WiFi/server: chay doc lap o kenh %u\n", su.channel);
    WiFi.mode(WIFI_STA);
    WiFi.disconnect();
    setChannel(su.channel);
  } else {
    hub.interval = 3000;
    hub.onTelemetry(addTelemetry);
    hub.onMessage(onHubMessage);
    hub.onCommand(onCommand);
    configTime(0, 0, "pool.ntp.org", "time.google.com");
  }
  Serial.printf("[link] ESP-NOW %s, MAC %s\n", begin() ? "OK" : "LOI", WiFi.macAddress().c_str());
  if (defaultKey) Serial.println("!!! Dang dung KHOA PHONG MAC DINH. Go: khoa <chuoi>, roi nap cung khoa cho moi node C3");
  printStatus();
}

void loop() {
  static uint32_t lastPush = 0;
  uint32_t now = millis();
  handleSerial();
  nodesLoop(now);
  doorsLoop(now);
  cycLoop(now);
  c2Loop(now);
  updateOled(now);
  updateLed(now);
  if (hubOk) {
    hub.loop();
    if (pushNow && hub.connected() && now - lastPush > 1000) { pushNow = false; lastPush = now; hub.sendTelemetry(); }
    hubFlush(now);
  }
}
